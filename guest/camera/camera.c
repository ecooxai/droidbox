/* droidbox-camera: Android's camera provider (AIDL, internal/0), with pictures from droidbox-camera on the host.
 *
 * The host writes straight into the memory of Android's buffers; nothing is copied here. Only on an Android phone the
 * buffers are of a kind that others cannot write to, so there the picture is copied into them once. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <hardware/gralloc.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "camera.h"
#include "droidbox_buffer.h"
#include "droidbox_phone.h"
#include "parcel.h"

#define SLOTS (DBX_CAMERA_MAX + 1)
#define MAX_STREAMS 4
#define MAX_REQUESTS 64
#define NAME "device@1.1/internal/"
#define DATASPACE_VIDEO 0x10C20000 /* BT.601, 16 to 235: what the GPU driver assumes of YV12 */
#define USAGE_CAMERA_OUTPUT 0x20000
#define USAGE_CPU_WRITE 0x30
#define JPEG_FOOTER 8

enum { ILLEGAL_ARGUMENT = 1, NOT_SUPPORTED = 4, DISCONNECTED = 5, INTERNAL_ERROR = 6 };
enum { ERROR_DEVICE = 1, ERROR_REQUEST = 2 };

struct slot {
    int present, front;
    struct dbx_camera_info info;
};

struct buffer {
    struct buffer *next;
    int refs, stream;
    int64_t id;
    native_handle_t *handle;
    AHardwareBuffer *phone; /* the same, on an Android phone */
};

struct output {
    int stream, fence;
    int64_t id;
    struct buffer *buffer; /* NULL: unknown, the request fails */
};

struct request {
    struct request *next;
    int number, outputs;
    camera_metadata_t *settings; /* own copy */
    struct output output[MAX_STREAMS];
};

struct stream {
    int id, type, width, height, format, dataspace, rotation, bytes;
};

struct session {
    struct dbx_camera_info info;
    AIBinder *callback;
    pthread_t worker;
    pthread_mutex_t call; /* one call at a time, except flush */
    camera_metadata_t *last;
    struct stream stream[MAX_STREAMS];
    int streams;
    uint32_t width, height;

    pthread_mutex_t lock; /* everything below */
    pthread_cond_t change;
    struct request *head, **tail;
    struct buffer *buffers;
    int queued, busy, flushing, stop, closed;
    int fd, lost;
    struct { int fd; uint32_t size; uint8_t *at; } picture[MAX_STREAMS]; /* only for a phone's buffers */
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* the slots and the callback */
static struct slot g_slot[SLOTS];
static AIBinder *g_device[SLOTS], *g_callback;
static AIBinder_Class *g_device_class, *g_session_class, *g_provider_callback_class, *g_device_callback_class;
static gralloc_module_t *g_gralloc;

/* ---- Host ---- */

static int connect_host(const struct dbx_camera_hello *hello, int seconds) {
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = SOCKET_PATH};
    struct timeval t = {.tv_sec = seconds};
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) || send(s, hello, sizeof(*hello), MSG_NOSIGNAL) != sizeof(*hello)) {
        close(s);
        return -1;
    }
    return s;
}

/* The host frees its camera before it closes its end; the next user must not come earlier. */
static void disconnect(int s) {
    char c;
    if (s < 0) return;
    shutdown(s, SHUT_WR);
    while (recv(s, &c, 1, 0) > 0) {}
    close(s);
}

/* ---- Results for cameraserver ---- */

static void call(AIBinder *b, int code, AParcel *in) {
    AParcel *out = NULL;
    AStatus *status = NULL;
    binder_status_t r = AIBinder_transact(b, CALL(code), &in, &out, 0);
    if (r || AParcel_readStatusHeader(out, &status) || !AStatus_isOk(status)) ALOGE("callback %d failed: %d", code, r);
    AStatus_delete(status);
    AParcel_delete(out);
}

static void put_no_handle(AParcel *p) {
    int32_t at = put_begin(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 0);
    put_end(p, at);
}

static void put_buffer(AParcel *p, int stream, int64_t id, int failed) {
    int32_t at = put_begin(p);
    AParcel_writeInt32(p, stream);
    AParcel_writeInt64(p, id);
    put_no_handle(p);
    AParcel_writeInt32(p, failed);
    put_no_handle(p);
    put_no_handle(p);
    put_end(p, at);
}

static void put_metadata(AParcel *p, const camera_metadata_t *m) {
    int32_t at = put_begin(p);
    AParcel_writeByteArray(p, m ? (const int8_t *)m : (const int8_t *)"", m ? get_camera_metadata_size(m) : 0);
    put_end(p, at);
}

static void notify(struct session *s, int number, int error, int64_t time_ns) {
    AParcel *p;
    if (AIBinder_prepareTransaction(s->callback, &p)) return;
    AParcel_writeInt32(p, 1);
    AParcel_writeInt32(p, 1);
    AParcel_writeInt32(p, !error); /* which member of the union */
    int32_t at = put_begin(p);
    AParcel_writeInt32(p, number);
    if (error) {
        AParcel_writeInt32(p, -1);
        AParcel_writeInt32(p, error);
    } else {
        AParcel_writeInt64(p, time_ns);
        AParcel_writeInt64(p, time_ns);
    }
    put_end(p, at);
    call(s->callback, 0, p);
}

static void send_result(struct session *s, const struct request *r, const camera_metadata_t *m) {
    AParcel *p;
    if (AIBinder_prepareTransaction(s->callback, &p)) return;
    AParcel_writeInt32(p, 1);
    int32_t at = put_begin(p);
    AParcel_writeInt32(p, r->number);
    AParcel_writeInt64(p, 0);
    put_metadata(p, m);
    AParcel_writeInt32(p, r->outputs);
    for (int i = 0; i < r->outputs; i++) put_buffer(p, r->output[i].stream, r->output[i].id, !m);
    put_buffer(p, -1, 0, 0);
    AParcel_writeInt32(p, m ? 1 : 0);
    AParcel_writeInt32(p, 0);
    put_end(p, at);
    call(s->callback, 1, p);
}

/* ---- Pictures ---- */

static void buffer_put(struct buffer *b) { /* with the session's lock held */
    if (!b || --b->refs) return;
    if (b->phone) g_ahb.release(b->phone);
    g_gralloc->unregisterBuffer(g_gralloc, b->handle);
    native_handle_t *h = b->handle;
    for (int i = 0; i < h->numFds; i++) close(h->data[i]);
    free(h);
    free(b);
}

static void request_free(struct session *s, struct request *r) {
    pthread_mutex_lock(&s->lock);
    for (int i = 0; i < r->outputs; i++) {
        buffer_put(r->output[i].buffer);
        if (r->output[i].fence >= 0) close(r->output[i].fence);
    }
    pthread_mutex_unlock(&s->lock);
    free_camera_metadata(r->settings);
    free(r);
}

static int setting(const camera_metadata_t *m, uint32_t tag, int index, int otherwise) {
    camera_metadata_ro_entry_t e;
    if (find_camera_metadata_ro_entry(m, tag, &e) || e.count <= (size_t)index) return otherwise;
    return e.type == TYPE_BYTE ? e.data.u8[index] : e.data.i32[index];
}

static int clamp(int64_t v, int low, int high) { return v < low ? low : v > high ? high : v; }

/* What kind of YUV the stream's dataspace asks for */
static void yuv_kind(const struct stream *s, struct dbx_camera_target *t) {
    uint32_t d = s->dataspace, standard = d >> 16 & 63, range = d >> 27 & 7;
    if (d == 0x101) standard = 2, range = 1;      /* the short names from before Android 7, */
    else if (d == 0x104) standard = 1, range = 2; /* which the video encoders still use */
    else if (d && d < 0x10000) range = 2;
    t->full_range = range ? range == 1 : s->format != FORMAT_PRIVATE;
    t->bt709 = standard == 1;
}

#define ROUND_UP(v, a) (((v) + (a) - 1) & ~((a) - 1))

/* Memory that the host writes a picture for a phone's buffer into */
static int phone_target(struct session *s, int i, struct buffer *b, const struct stream *st, struct dbx_camera_target *t, int *fd) {
    int blob = st->format == FORMAT_BLOB, format = st->format == FORMAT_PRIVATE ? FORMAT_YUV : st->format;
    if (blob && st->bytes <= JPEG_FOOTER) return -1;
    if (!b->phone)
        b->phone = blob ? ahb_wrap(b->handle, st->bytes, 1, format, AHB_CPU_WRITE)
                        : ahb_wrap(b->handle, st->width, st->height, format, AHB_CPU_WRITE | AHB_GPU_TEXTURE);
    if (!b->phone) return -1;
    if (blob) {
        t->size = st->bytes - JPEG_FOOTER;
    } else {
        t->stride = ROUND_UP(t->width, 32u);
        t->size = t->stride * t->height + 2 * ROUND_UP(t->stride / 2, 16u) * ((t->height + 1) / 2);
    }
    if (s->picture[i].size < t->size) {
        if (s->picture[i].at) munmap(s->picture[i].at, s->picture[i].size);
        if (s->picture[i].at) close(s->picture[i].fd);
        s->picture[i].at = NULL;
        s->picture[i].size = 0;
        int m = syscall(SYS_memfd_create, "camera", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (m < 0 || ftruncate(m, t->size) || fcntl(m, F_ADD_SEALS, F_SEAL_SHRINK)) { if (m >= 0) close(m); return -1; }
        void *at = mmap(NULL, t->size, PROT_READ, MAP_SHARED, m, 0);
        if (at == MAP_FAILED) { close(m); return -1; }
        s->picture[i].fd = m;
        s->picture[i].size = t->size;
        s->picture[i].at = at;
    }
    *fd = s->picture[i].fd;
    return 0;
}

static int phone_copy(const uint8_t *from, AHardwareBuffer *to, const struct dbx_camera_target *t, uint32_t jpeg_bytes) {
    if (t->format == DBX_CAMERA_JPEG) {
        uint8_t *at;
        if (jpeg_bytes > t->size || g_ahb.lock(to, AHB_CPU_WRITE, -1, NULL, (void **)&at)) return -1;
        memcpy(at, from, jpeg_bytes);
        memcpy(at + t->size, (int32_t[]){0x00FF, jpeg_bytes}, JPEG_FOOTER);
        return g_ahb.unlock(to, NULL);
    }
    struct ahb_planes p;
    if (g_ahb.lock_planes(to, AHB_CPU_WRITE, -1, NULL, &p)) return -1;
    uint32_t cw = (t->width + 1) / 2, ch = (t->height + 1) / 2, cs = ROUND_UP(t->stride / 2, 16u);
    int r = -1;
    if (p.count == 3) {
        const uint8_t *v = from + (size_t)t->stride * t->height, *u = v + (size_t)cs * ch;
        for (uint32_t y = 0; y < t->height; y++)
            memcpy((uint8_t *)p.plane[0].data + (size_t)y * p.plane[0].row_stride, from + (size_t)y * t->stride, t->width);
        for (int i = 1; i < 3; i++)
            for (uint32_t y = 0, step = p.plane[i].pixel_stride; y < ch; y++) {
                uint8_t *restrict out = (uint8_t *)p.plane[i].data + (size_t)y * p.plane[i].row_stride;
                const uint8_t *restrict in = (i == 1 ? u : v) + (size_t)y * cs;
                if (step == 1) memcpy(out, in, cw);
                else if (step == 2) for (uint32_t x = 0; x < cw; x++) out[2 * x] = in[x];
                else for (uint32_t x = 0; x < cw; x++) out[step * x] = in[x];
            }
        r = 0;
    }
    return g_ahb.unlock(to, NULL) ? -1 : r;
}

static void jpeg_settings(const camera_metadata_t *m, struct dbx_camera_target *t) {
    t->format = DBX_CAMERA_JPEG;
    t->quality = clamp(setting(m, ANDROID_JPEG_QUALITY, 0, 92), 1, 100);
    t->rotation = setting(m, ANDROID_JPEG_ORIENTATION, 0, 0);
    t->thumb_width = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_SIZE, 0, 0), 0, 512);
    t->thumb_height = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_SIZE, 1, 0), 0, 512);
    t->thumb_quality = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_QUALITY, 0, 85), 1, 100);
}

static int host_picture(struct session *s, const struct request *r, struct dbx_camera_frame_done *done) {
    const camera_metadata_t *m = r->settings;
    struct dbx_camera_frame f = {.magic = DBX_CAMERA_MAGIC, .count = r->outputs};
    int fds[MAX_STREAMS], locked = 0, result = -1;
    int64_t w = s->info.mode[0].width, h = s->info.mode[0].height, one = DBX_CAMERA_CROP_ONE;
    f.crop_x = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 0, 0) * one / w, 0, one - 1);
    f.crop_y = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 1, 0) * one / h, 0, one - 1);
    f.crop_width = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 2, w) * one / w, 1, one - f.crop_x);
    f.crop_height = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 3, h) * one / h, 1, one - f.crop_y);

    for (; locked < r->outputs; locked++) {
        const struct output *o = &r->output[locked];
        const struct dbx_buffer *b = o->buffer ? dbx_buffer_get(o->buffer->handle) : NULL;
        const struct stream *st = NULL;
        for (int i = 0; i < s->streams; i++)
            if (s->stream[i].id == o->stream) st = &s->stream[i];
        if (!o->buffer || !st) goto out;
        if (o->fence >= 0) {
            struct pollfd p = {.fd = o->fence, .events = POLLIN};
            if (poll(&p, 1, 1000) != 1) goto out;
        }
        struct dbx_camera_target *t = &f.target[locked];
        t->width = st->width;
        t->height = st->height;
        if (!b) {
            if (st->format == FORMAT_BLOB) jpeg_settings(m, t);
            else t->format = DBX_CAMERA_YV12, yuv_kind(st, t);
            if (phone_target(s, locked, o->buffer, st, t, &fds[locked])) {
                ALOGE("a buffer of stream %d is not usable", st->id);
                goto out;
            }
            continue;
        }
        if (b->real_format == FORMAT_BLOB) {
            if (b->width <= JPEG_FOOTER || b->width > b->size) goto out;
            jpeg_settings(m, t);
            t->size = b->width - JPEG_FOOTER;
        } else if (b->real_format == FORMAT_YV12) {
            t->format = DBX_CAMERA_YV12;
            t->width = b->width;
            t->height = b->height;
            t->stride = b->byte_stride;
            t->size = b->size;
            yuv_kind(st, t);
        } else {
            ALOGE("buffer in format %x", b->real_format);
            goto out;
        }
        fds[locked] = b->fd;
        void *at;
        if (g_gralloc->lock(g_gralloc, o->buffer->handle, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, b->width, b->height, &at)) goto out;
    }

    union { char buf[CMSG_SPACE(sizeof(fds))]; struct cmsghdr align; } u;
    memset(&u, 0, sizeof(u));
    struct iovec io = {&f, sizeof(f)};
    struct msghdr msg = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = CMSG_SPACE(locked * sizeof(int))};
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(locked * sizeof(int));
    memcpy(CMSG_DATA(c), fds, locked * sizeof(int));
    if (sendmsg(s->fd, &msg, MSG_NOSIGNAL) != (ssize_t)sizeof(f) || recv(s->fd, done, sizeof(*done), 0) != (ssize_t)sizeof(*done)) {
        s->lost = 1;
        goto out;
    }
    result = done->status ? -1 : 0;
    if (done->status == DBX_CAMERA_GONE) s->lost = 1;
    for (int i = 0; i < locked && !result; i++) {
        const struct dbx_buffer *b = dbx_buffer_get(r->output[i].buffer->handle);
        void *at;
        if (!b) {
            result = phone_copy(s->picture[i].at, r->output[i].buffer->phone, &f.target[i], done->bytes[i]);
            continue;
        }
        if (f.target[i].format != DBX_CAMERA_JPEG) continue;
        if (g_gralloc->lock(g_gralloc, r->output[i].buffer->handle, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, b->width, b->height, &at)) continue;
        /* Where readers of a JPEG buffer look for its length */
        memcpy((char *)at + b->width - JPEG_FOOTER, (int32_t[]){0x00FF, done->bytes[i]}, JPEG_FOOTER);
    }
out:
    while (locked--)
        if (!r->output[locked].buffer->phone && g_gralloc->unlock(g_gralloc, r->output[locked].buffer->handle)) result = -1;
    return result;
}

static void *work(void *arg) {
    struct session *s = arg;
    int reported = 0;
    pthread_mutex_lock(&s->lock);
    for (;;) {
        while (!s->head && !s->stop) pthread_cond_wait(&s->change, &s->lock);
        struct request *r = s->head;
        if (!r) break;
        s->head = r->next;
        if (!s->head) s->tail = &s->head;
        s->queued--;
        s->busy = 1;
        int skip = s->flushing || s->stop;
        pthread_mutex_unlock(&s->lock);

        struct dbx_camera_frame_done done = {0};
        camera_metadata_t *m = NULL;
        if (!skip && !s->lost && s->fd >= 0 && !host_picture(s, r, &done)) m = camera_result(r->settings, done.time_ns);
        if (s->lost && !reported) {
            ALOGE("the host's camera is gone");
            reported = 1;
            notify(s, -1, ERROR_DEVICE, 0);
        }
        notify(s, r->number, m ? 0 : ERROR_REQUEST, done.time_ns);
        send_result(s, r, m);
        free_camera_metadata(m);
        request_free(s, r);

        pthread_mutex_lock(&s->lock);
        s->busy = 0;
        pthread_cond_broadcast(&s->change);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

/* ---- Session ---- */

static void drain(struct session *s) {
    pthread_mutex_lock(&s->lock);
    s->flushing++;
    while (s->head || s->busy) pthread_cond_wait(&s->change, &s->lock);
    s->flushing--;
    pthread_mutex_unlock(&s->lock);
}

/* Forgets the buffers of a stream, or only one of them (id >= 0). Needs the lock. */
static void forget(struct session *s, int stream, int64_t id) {
    for (struct buffer **at = &s->buffers; *at;) {
        struct buffer *b = *at;
        if (b->stream == stream && (id < 0 || b->id == id)) {
            *at = b->next;
            buffer_put(b);
        } else
            at = &b->next;
    }
}

static void session_close(struct session *s) {
    pthread_mutex_lock(&s->lock);
    int was = s->closed;
    s->closed = s->stop = 1;
    pthread_cond_broadcast(&s->change);
    pthread_mutex_unlock(&s->lock);
    if (was) return;
    pthread_join(s->worker, NULL);
    disconnect(s->fd);
    s->fd = -1;
    pthread_mutex_lock(&s->lock);
    while (s->buffers) forget(s, s->buffers->stream, -1);
    for (int i = 0; i < MAX_STREAMS; i++)
        if (s->picture[i].at) {
            munmap(s->picture[i].at, s->picture[i].size);
            close(s->picture[i].fd);
            s->picture[i].at = NULL;
            s->picture[i].size = 0;
        }
    pthread_mutex_unlock(&s->lock);
    free_camera_metadata(s->last);
    s->last = NULL;
    AIBinder_decStrong(s->callback);
    ALOGI("camera %u closed", s->info.id);
}

/* For a string that is always empty here: the physical camera */
static bool no_string(void *unused, int32_t length, char **out) {
    static char nothing[256]; /* never read */
    (void)unused;
    *out = length > 0 ? nothing : NULL;
    return length <= (int32_t)sizeof(nothing);
}

static int read_streams(const AParcel *p, struct stream *out, int *count) {
    int32_t end = get_begin(p), n = 0;
    if (end <= 0 || AParcel_readInt32(p, &n) || n < 1) return -1;
    *count = n;
    for (int i = 0; i < n; i++) {
        struct stream t;
        int64_t usage;
        int32_t e = get_begin(p);
        if (e <= 0 || AParcel_readInt32(p, &t.id) || AParcel_readInt32(p, &t.type) || AParcel_readInt32(p, &t.width) ||
            AParcel_readInt32(p, &t.height) || AParcel_readInt32(p, &t.format) || AParcel_readInt64(p, &usage) ||
            AParcel_readInt32(p, &t.dataspace) || AParcel_readInt32(p, &t.rotation) ||
            AParcel_readString(p, NULL, no_string) || AParcel_readInt32(p, &t.bytes) || get_end(p, e))
            return -1;
        if (i < MAX_STREAMS) out[i] = t;
    }
    return get_end(p, end);
}

static int streams_fine(const struct dbx_camera_info *c, const struct stream *s, int n) {
    int files = 0;
    if (n > MAX_STREAMS) return 0;
    for (int i = 0; i < n; i++) {
        if (s[i].type || s[i].rotation || s[i].width < 2 || s[i].height < 2 || !camera_fps(c, s[i].width, s[i].height)) return 0;
        if (s[i].format == FORMAT_BLOB) files++;
        else if (s[i].format != FORMAT_PRIVATE && s[i].format != FORMAT_YUV && s[i].format != FORMAT_YV12) return 0;
    }
    return files <= 1 && n - files <= 3;
}

static int configure(struct session *s, const struct stream *streams, int n) {
    if (!streams_fine(&s->info, streams, n)) return ILLEGAL_ARGUMENT;
    drain(s);
    uint32_t w = 0, h = 0;
    pthread_mutex_lock(&s->lock);
    for (int i = 0; i < s->streams; i++) {
        int kept = 0;
        for (int j = 0; j < n; j++) kept |= streams[j].id == s->stream[i].id;
        if (!kept) forget(s, s->stream[i].id, -1);
    }
    pthread_mutex_unlock(&s->lock);
    for (int i = 0; i < n; i++) {
        s->stream[i] = streams[i];
        ALOGI("stream %d: %dx%d format %x dataspace %x", streams[i].id, streams[i].width, streams[i].height, streams[i].format, streams[i].dataspace);
        if ((uint32_t)streams[i].width > w) w = streams[i].width;
        if ((uint32_t)streams[i].height > h) h = streams[i].height;
    }
    s->streams = n;
    /* The largest sides of different streams together may be more than the camera has. */
    if (!camera_fps(&s->info, w, h)) w = s->info.mode[0].width, h = s->info.mode[0].height;
    if (s->lost) return DISCONNECTED;
    if (s->fd >= 0 && s->width == w && s->height == h) return 0;
    disconnect(s->fd);
    struct dbx_camera_hello hello = {DBX_CAMERA_MAGIC, DBX_CAMERA_OPEN, s->info.id, w, h};
    uint32_t status = 1;
    s->fd = connect_host(&hello, 5);
    if (s->fd < 0 || recv(s->fd, &status, sizeof(status), 0) != sizeof(status) || status) {
        ALOGE("the host does not open its camera %u", s->info.id);
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        return INTERNAL_ERROR;
    }
    s->width = w;
    s->height = h;
    return 0;
}

static int read_handle(const AParcel *p, native_handle_t **out) {
    int32_t end = get_begin(p), fds = 0, ints = 0;
    *out = NULL;
    if (end <= 0 || AParcel_readInt32(p, &fds) || fds < 0 || fds > 16) return -1;
    int fd[16], n = 0;
    native_handle_t *h = NULL;
    for (; n < fds; n++)
        if (AParcel_readParcelFileDescriptor(p, &fd[n]) || fd[n] < 0) goto bad;
    if (AParcel_readInt32(p, &ints) || ints < 0 || ints > 1024) goto bad;
    if (fds || ints) {
        h = malloc(sizeof(*h) + sizeof(int) * (fds + ints));
        if (!h) goto bad;
        h->version = sizeof(*h);
        h->numFds = fds;
        h->numInts = ints;
        memcpy(h->data, fd, fds * sizeof(int));
        for (int i = 0; i < ints; i++)
            if (AParcel_readInt32(p, &h->data[fds + i])) goto bad;
    }
    if (get_end(p, end)) goto bad;
    *out = h;
    return 0;
bad:
    while (n--) close(fd[n]);
    free(h);
    return -1;
}

static int read_output(struct session *s, const AParcel *p, struct output *o) {
    native_handle_t *handle = NULL, *fence = NULL;
    int32_t end = get_begin(p), status;
    *o = (struct output){.fence = -1};
    if (end <= 0 || AParcel_readInt32(p, &o->stream) || AParcel_readInt64(p, &o->id) || read_handle(p, &handle)) return -1;
    int r = AParcel_readInt32(p, &status) || read_handle(p, &fence) || get_end(p, end) ? -1 : 0;
    if (fence) {
        if (fence->numFds) o->fence = fence->data[0];
        for (int i = 1; i < fence->numFds; i++) close(fence->data[i]);
        free(fence);
    }
    pthread_mutex_lock(&s->lock);
    if (handle) { /* the first time that this one is used */
        struct buffer *b = calloc(1, sizeof(*b));
        if (b && !g_gralloc->registerBuffer(g_gralloc, handle)) {
            forget(s, o->stream, o->id);
            *b = (struct buffer){.next = s->buffers, .refs = 1, .stream = o->stream, .id = o->id, .handle = handle};
            s->buffers = b;
        } else {
            ALOGE("a buffer of stream %d is not usable", o->stream);
            for (int i = 0; i < handle->numFds; i++) close(handle->data[i]);
            free(handle);
            free(b);
        }
    }
    for (struct buffer *b = s->buffers; b; b = b->next)
        if (b->stream == o->stream && b->id == o->id) {
            b->refs++;
            o->buffer = b;
            break;
        }
    pthread_mutex_unlock(&s->lock);
    return r;
}

static int read_request(struct session *s, const AParcel *p) {
    struct request *r = calloc(1, sizeof(*r));
    struct bytes settings = {0};
    int64_t queue;
    int32_t end = get_begin(p), e, w, h, n = 0;
    if (!r) return -1;
    if (end <= 0 || AParcel_readInt32(p, &r->number) || AParcel_readInt64(p, &queue) || (e = get_begin(p)) <= 0 ||
        AParcel_readByteArray(p, &settings, bytes_room) || get_end(p, e) || (e = get_begin(p)) <= 0 || get_end(p, e) ||
        AParcel_readInt32(p, &w) || AParcel_readInt32(p, &h) || AParcel_readInt32(p, &n) || n < 1 || n > MAX_STREAMS)
        goto bad;
    if (settings.size) {
        size_t size = settings.size;
        camera_metadata_t *m = (camera_metadata_t *)settings.data;
        if (validate_camera_metadata_structure(m, &size)) goto bad;
        free_camera_metadata(s->last);
        s->last = clone_camera_metadata(m);
    }
    if (!s->last || !(r->settings = clone_camera_metadata(s->last))) goto bad;
    for (; r->outputs < n; r->outputs++)
        if (read_output(s, p, &r->output[r->outputs])) {
            r->outputs++;
            goto bad;
        }
    if (get_end(p, end)) goto bad;
    free(settings.data);
    pthread_mutex_lock(&s->lock);
    while (s->queued >= MAX_REQUESTS && !s->stop) pthread_cond_wait(&s->change, &s->lock);
    *s->tail = r;
    s->tail = &r->next;
    s->queued++;
    pthread_cond_broadcast(&s->change);
    pthread_mutex_unlock(&s->lock);
    return 0;
bad:
    free(settings.data);
    request_free(s, r);
    return -1;
}

/* ---- Calls ---- */

static binder_status_t reply(AParcel *out, int error) {
    AStatus *status = error ? AStatus_fromServiceSpecificError(error) : AStatus_newOk();
    binder_status_t r = AParcel_writeStatusHeader(out, status);
    AStatus_delete(status);
    return r;
}

static binder_status_t reply_int(AParcel *out, int32_t v) {
    reply(out, 0);
    return AParcel_writeInt32(out, v);
}

static binder_status_t reply_string(AParcel *out, const char *v) {
    reply(out, 0);
    return AParcel_writeString(out, v, strlen(v));
}

static binder_status_t reply_metadata(AParcel *out, camera_metadata_t *m) {
    reply(out, m ? 0 : ILLEGAL_ARGUMENT);
    if (m) put_metadata(out, m);
    free_camera_metadata(m);
    return STATUS_OK;
}

static AIBinder *read_callback(const AParcel *in, const AIBinder_Class *class) {
    AIBinder *b = NULL;
    if (AParcel_readStrongBinder(in, &b) || !b) return NULL;
    if (AIBinder_associateClass(b, class)) return b;
    AIBinder_decStrong(b);
    return NULL;
}

#define SESSION_HASH "ef5889d8da1473ff5dfc481b9ce32a3f173ea048"
#define PROVIDER_HASH "5904a53ea55472ca9b45b731cb148c65d1090ba5"

static binder_status_t session_locked(struct session *s, transaction_code_t code, const AParcel *in, AParcel *out) {
    struct stream streams[MAX_STREAMS];
    int32_t n, r;
    if (s->closed && code != CALL(0)) return reply(out, DISCONNECTED);
    switch (code) {
    case CALL(0): /* close */ session_close(s); return reply(out, 0);
    case CALL(1): /* configureStreams */
        if (read_streams(in, streams, &n)) return STATUS_BAD_VALUE;
        r = configure(s, streams, n);
        reply(out, r);
        if (r) return STATUS_OK;
        AParcel_writeInt32(out, n);
        for (int i = 0; i < n; i++) {
            int hidden = streams[i].format == FORMAT_PRIVATE;
            int32_t at = put_begin(out);
            AParcel_writeInt32(out, streams[i].id);
            AParcel_writeInt32(out, hidden ? FORMAT_YUV : streams[i].format);
            AParcel_writeInt64(out, USAGE_CAMERA_OUTPUT | USAGE_CPU_WRITE);
            AParcel_writeInt64(out, 0);
            AParcel_writeInt32(out, 4);
            AParcel_writeInt32(out, hidden && !streams[i].dataspace ? DATASPACE_VIDEO : streams[i].dataspace);
            AParcel_writeString(out, "", 0);
            AParcel_writeBool(out, false);
            AParcel_writeBool(out, false);
            put_end(out, at);
        }
        return STATUS_OK;
    case CALL(2): /* constructDefaultRequestSettings */
        if (AParcel_readInt32(in, &n)) return STATUS_BAD_VALUE;
        return reply_metadata(out, camera_default_request(&s->info, n));
    case CALL(4): /* getCaptureRequestMetadataQueue */
    case CALL(5): { /* getCaptureResultMetadataQueue: none, all goes through binder */
        reply(out, 0);
        int32_t at = put_begin(out);
        AParcel_writeInt32(out, 0);
        put_no_handle(out);
        AParcel_writeInt32(out, 1);
        AParcel_writeInt32(out, 0);
        put_end(out, at);
        return STATUS_OK;
    }
    case CALL(6): /* isReconfigurationRequired */ reply(out, 0); return AParcel_writeBool(out, false);
    case CALL(7): /* processCaptureRequest */
        if (AParcel_readInt32(in, &n)) return STATUS_BAD_VALUE;
        for (r = 0; r < n; r++)
            if (read_request(s, in)) return reply(out, ILLEGAL_ARGUMENT);
        n = 0;
        if (!AParcel_readInt32(in, &n))
            for (int i = 0; i < n; i++) {
                int32_t end = get_begin(in), stream;
                int64_t id;
                if (end <= 0 || AParcel_readInt32(in, &stream) || AParcel_readInt64(in, &id) || get_end(in, end)) break;
                pthread_mutex_lock(&s->lock);
                forget(s, stream, id);
                pthread_mutex_unlock(&s->lock);
            }
        return reply_int(out, r);
    case CALL(9): /* switchToOffline */ return reply(out, NOT_SUPPORTED);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t session_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    struct session *s = AIBinder_getUserData(b);
    switch (code) {
    case CALL_VERSION: return reply_int(out, 1);
    case CALL_HASH: return reply_string(out, SESSION_HASH);
    case CALL(3): /* flush */ drain(s); return reply(out, 0);
    case CALL(8): /* signalStreamFlush, oneway */ return STATUS_OK;
    case CALL(10): /* repeatingRequestEnd */ return reply(out, 0);
    }
    pthread_mutex_lock(&s->call);
    binder_status_t r = session_locked(s, code, in, out);
    pthread_mutex_unlock(&s->call);
    return r;
}

static void session_destroy(void *data) {
    session_close(data);
    free(data);
}

static binder_status_t device_open(const struct dbx_camera_info *info, const AParcel *in, AParcel *out) {
    AIBinder *callback = read_callback(in, g_device_callback_class);
    struct session *s = callback ? calloc(1, sizeof(*s)) : NULL;
    if (!s) goto bad;
    s->info = *info;
    s->callback = callback;
    s->fd = -1;
    s->tail = &s->head;
    pthread_mutex_init(&s->call, NULL);
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->change, NULL);
    if (pthread_create(&s->worker, NULL, work, s)) goto bad;
    AIBinder *b = AIBinder_new(g_session_class, s);
    AIBinder_markVintfStability(b);
    reply(out, 0);
    AParcel_writeStrongBinder(out, b);
    AIBinder_decStrong(b);
    ALOGI("camera %u opened", info->id);
    return STATUS_OK;
bad:
    free(s);
    if (callback) AIBinder_decStrong(callback);
    return reply(out, callback ? INTERNAL_ERROR : ILLEGAL_ARGUMENT);
}

static binder_status_t device_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    int index = (int)(intptr_t)AIBinder_getUserData(b);
    struct stream streams[MAX_STREAMS];
    int32_t n;
    if (code == CALL_VERSION) return reply_int(out, 1);
    if (code == CALL_HASH) return reply_string(out, SESSION_HASH);
    pthread_mutex_lock(&g_lock);
    struct slot slot = g_slot[index], other[SLOTS];
    memcpy(other, g_slot, sizeof(other));
    pthread_mutex_unlock(&g_lock);
    if (!slot.present) return reply(out, DISCONNECTED);
    switch (code) {
    case CALL(0): /* getCameraCharacteristics */ return reply_metadata(out, camera_characteristics(&slot.info, slot.front));
    case CALL(1): /* getPhysicalCameraCharacteristics */ return reply(out, ILLEGAL_ARGUMENT);
    case CALL(2): { /* getResourceCost */
        reply(out, 0);
        int32_t at = put_begin(out);
        AParcel_writeInt32(out, 50);
        n = 0;
        for (int i = 0; i < SLOTS; i++) n += i != index && other[i].present && other[i].info.id == slot.info.id;
        AParcel_writeInt32(out, n);
        for (int i = 0; i < SLOTS; i++)
            if (i != index && other[i].present && other[i].info.id == slot.info.id) {
                char name[40];
                AParcel_writeString(out, name, snprintf(name, sizeof(name), NAME "%d", i));
            }
        put_end(out, at);
        return STATUS_OK;
    }
    case CALL(3): /* isStreamCombinationSupported */
        if (read_streams(in, streams, &n)) return STATUS_BAD_VALUE;
        reply(out, 0);
        return AParcel_writeBool(out, streams_fine(&slot.info, streams, n));
    case CALL(4): /* open */ return device_open(&slot.info, in, out);
    case CALL(5): case CALL(6): case CALL(7): case CALL(8): /* injection and torch */ return reply(out, NOT_SUPPORTED);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t provider_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b;
    char name[40], *wanted = NULL;
    int n = 0;
    switch (code) {
    case CALL_VERSION: return reply_int(out, 1);
    case CALL_HASH: return reply_string(out, PROVIDER_HASH);
    case CALL(0): { /* setCallback */
        AIBinder *callback = read_callback(in, g_provider_callback_class);
        pthread_mutex_lock(&g_lock);
        AIBinder *old = g_callback;
        g_callback = callback;
        pthread_mutex_unlock(&g_lock);
        if (old) AIBinder_decStrong(old);
        return reply(out, callback ? 0 : ILLEGAL_ARGUMENT);
    }
    case CALL(1): /* getVendorTags */
    case CALL(5): /* getConcurrentCameraIds */ return reply_int(out, 0);
    case CALL(2): /* getCameraIdList */
        reply(out, 0);
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < SLOTS; i++) n += g_slot[i].present;
        AParcel_writeInt32(out, n);
        for (int i = 0; i < SLOTS; i++)
            if (g_slot[i].present) AParcel_writeString(out, name, snprintf(name, sizeof(name), NAME "%d", i));
        pthread_mutex_unlock(&g_lock);
        return STATUS_OK;
    case CALL(3): /* getCameraDeviceInterface */
        if (AParcel_readString(in, &wanted, string_room) || !wanted) return STATUS_BAD_VALUE;
        for (; n < SLOTS; n++) {
            snprintf(name, sizeof(name), NAME "%d", n);
            if (!strcmp(name, wanted)) break;
        }
        free(wanted);
        if (n == SLOTS) return reply(out, ILLEGAL_ARGUMENT);
        reply(out, 0);
        return AParcel_writeStrongBinder(out, g_device[n]);
    case CALL(4): /* notifyDeviceStateChange */ return reply(out, 0);
    case CALL(6): /* isConcurrentStreamCombinationSupported */ reply(out, 0); return AParcel_writeBool(out, false);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

/* ---- Which cameras there are ---- */

static void tell(AIBinder *callback, int index, int present) {
    AParcel *p;
    char name[40];
    if (AIBinder_prepareTransaction(callback, &p)) return;
    AParcel_writeString(p, name, snprintf(name, sizeof(name), NAME "%d", index));
    AParcel_writeInt32(p, present);
    call(callback, 0, p);
}

/* Video sizes that every camera can do well: apps read the file named here when they first ask. */
static void set_profiles(const struct slot *slot) {
    static const struct { const char *name; uint32_t width, height; } level[] = {
        {"1080p", 1920, 1080}, {"720p", 1280, 720}, {"480p", 640, 480}};
    char path[PROP_VALUE_MAX];
    int k = 0;
    for (int i = 0; i < SLOTS; i++)
        while (slot[i].present && k < 2 && camera_fps(&slot[i].info, level[k].width, level[k].height) < 24) k++;
    snprintf(path, sizeof(path), "/vendor/etc/media_profiles_%s.xml", level[k].name);
    if (__system_property_set("media.settings.xml", path)) ALOGE("cannot choose %s", path);
}

static void set_cameras(const struct dbx_camera_list *l) {
    struct slot new[SLOTS], old[SLOTS];
    memset(new, 0, sizeof(new));
    int n = l->count > DBX_CAMERA_MAX ? 0 : l->count;
    /* Many apps expect a camera on each side. A computer's first one looks at the user;
     * a phone says which one does. */
    for (int i = 0; i < (n == 1 ? 2 : n); i++) {
        new[i].info = l->camera[n == 1 ? 0 : i < 2 && !l->camera[0].facing ? 1 - i : i];
        new[i].front = n > 1 && new[i].info.facing ? new[i].info.facing == DBX_CAMERA_FRONT : i == 1;
        new[i].present = new[i].info.modes && new[i].info.modes <= DBX_CAMERA_MODES;
        for (uint32_t k = 0; k < new[i].info.modes && new[i].present; k++) {
            const struct dbx_camera_mode *m = &new[i].info.mode[k];
            if (!m->width || !m->height || !m->fps || m->width > 8192 || m->height > 8192) new[i].present = 0;
        }
    }
    pthread_mutex_lock(&g_lock);
    memcpy(old, g_slot, sizeof(old));
    memcpy(g_slot, new, sizeof(new));
    AIBinder *callback = g_callback;
    if (callback) AIBinder_incStrong(callback);
    pthread_mutex_unlock(&g_lock);
    ALOGI("the host has %d camera(s)", n);
    set_profiles(new);
    if (!callback) return;
    for (int i = 0; i < SLOTS; i++) {
        if (!memcmp(&old[i], &new[i], sizeof(old[i]))) continue;
        if (old[i].present) tell(callback, i, 0);
        if (new[i].present) tell(callback, i, 1);
    }
    AIBinder_decStrong(callback);
}

/* ---- Start ---- */

static void *create(void *data) { return data; }
static void destroy(void *data) { (void)data; }
static binder_status_t no_call(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b, (void)code, (void)in, (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static void *serve(void *arg) {
    (void)arg;
    ABinderProcess_joinThreadPool();
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    void *lib = dlopen("/vendor/lib64/hw/gralloc.droidbox.so", RTLD_NOW);
    g_gralloc = lib ? dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR) : NULL;
    if (!g_gralloc) {
        ALOGE("no gralloc: %s", dlerror());
        return 1;
    }
#define DEVICE "android.hardware.camera.device."
#define PROVIDER "android.hardware.camera.provider."
    g_device_class = AIBinder_Class_define(DEVICE "ICameraDevice", create, destroy, device_call);
    g_session_class = AIBinder_Class_define(DEVICE "ICameraDeviceSession", create, session_destroy, session_call);
    g_device_callback_class = AIBinder_Class_define(DEVICE "ICameraDeviceCallback", create, destroy, no_call);
    g_provider_callback_class = AIBinder_Class_define(PROVIDER "ICameraProviderCallback", create, destroy, no_call);
    for (int i = 0; i < SLOTS; i++) {
        g_device[i] = AIBinder_new(g_device_class, (void *)(intptr_t)i);
        AIBinder_markVintfStability(g_device[i]);
    }
    AIBinder *provider = AIBinder_new(AIBinder_Class_define(PROVIDER "ICameraProvider", create, destroy, provider_call), NULL);
    AIBinder_markVintfStability(provider);
    ABinderProcess_setThreadPoolMaxThreadCount(4);

    for (int started = 0;;) {
        struct dbx_camera_hello hello = {.magic = DBX_CAMERA_MAGIC, .what = DBX_CAMERA_LIST};
        struct dbx_camera_list l;
        int s = connect_host(&hello, 0);
        do {
            if (s < 0 || recv(s, &l, sizeof(l), 0) != (ssize_t)sizeof(l)) {
                memset(&l, 0, sizeof(l));
                if (s >= 0) close(s);
                s = -1;
            }
            if (s >= 0 || g_slot[0].present) set_cameras(&l);
            /* Only now: cameraserver asks for the list at once. */
            pthread_t t;
            if (!started++ && (AServiceManager_addService(provider, PROVIDER "ICameraProvider/internal/0") ||
                               pthread_create(&t, NULL, serve, NULL))) {
                ALOGE("cannot register");
                return 1;
            }
        } while (s >= 0);
        sleep(2);
    }
}
