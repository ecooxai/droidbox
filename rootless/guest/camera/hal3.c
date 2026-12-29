/* camera.droidbox.so: Android 11's camera driver, with pictures from the app on the phone (guest/include/droidbox_camera.h).
 *
 * Android's own camera provider loads it. The phone's side writes straight into the memory of Android's buffers.
 * What Android is told about a camera is the same as in guest/camera, which is the driver for newer versions. */
#include <dlfcn.h>
#include <errno.h>
#include <hardware/camera3.h>
#include <hardware/camera_common.h>
#include <hardware/gralloc.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "../../../guest/camera/camera.h"
#include "droidbox_buffer.h"

#define SLOTS (DBX_CAMERA_MAX + 1)
#define MAX_STREAMS 4
#define MAX_REQUESTS 64
#define DATASPACE_VIDEO 0x10C20000 /* BT.601, 16 to 235: what the GPU driver assumes of YV12 */
#define JPEG_FOOTER 8
#define TEMPLATES 5

struct slot {
    int present, front;
    struct dbx_camera_info info;
    camera_metadata_t *about;
};

struct request {
    struct request *next;
    uint32_t number, outputs;
    camera_metadata_t *settings; /* own copy */
    camera3_stream_buffer_t output[MAX_STREAMS];
};

struct session {
    camera3_device_t base; /* first */
    struct dbx_camera_info info;
    const camera3_callback_ops_t *callback;
    pthread_t worker;
    camera_metadata_t *last, *usual[TEMPLATES];
    uint32_t width, height;
    pthread_mutex_t lock; /* everything below */
    pthread_cond_t change;
    struct request *head, **tail;
    int queued, busy, flushing, stop;
    int fd, lost;
};

static struct slot g_slot[SLOTS];
static struct dbx_camera_list g_list;
static int g_slots;
static gralloc_module_t *g_gralloc;

/* camera_metadata.c reports bad data to this one, which the NDK does not have */
int __android_log_error_write(int tag, const char *what, int32_t uid, const char *data, uint32_t size);
int __android_log_error_write(int tag, const char *what, int32_t uid, const char *data, uint32_t size) {
    (void)uid, (void)data, (void)size;
    ALOGE("%x %s", tag, what);
    return 0;
}

/* ---- The phone's side ---- */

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

/* The other side frees its camera before it closes its end; the next user must not come earlier. */
static void disconnect(int s) {
    char c;
    if (s < 0) return;
    shutdown(s, SHUT_WR);
    while (recv(s, &c, 1, 0) > 0) {}
    close(s);
}

/* ---- Pictures ---- */

static int setting(const camera_metadata_t *m, uint32_t tag, int index, int otherwise) {
    camera_metadata_ro_entry_t e;
    if (find_camera_metadata_ro_entry(m, tag, &e) || e.count <= (size_t)index) return otherwise;
    return e.type == TYPE_BYTE ? e.data.u8[index] : e.data.i32[index];
}

static int clamp(int64_t v, int low, int high) { return v < low ? low : v > high ? high : v; }

/* What kind of YUV the stream's dataspace asks for */
static void yuv_kind(const camera3_stream_t *s, struct dbx_camera_target *t) {
    uint32_t d = s->data_space, standard = d >> 16 & 63, range = d >> 27 & 7;
    if (d == 0x101) standard = 2, range = 1;      /* the short names from before Android 7, */
    else if (d == 0x104) standard = 1, range = 2; /* which the video encoders still use */
    else if (d && d < 0x10000) range = 2;
    t->full_range = range ? range == 1 : s->format != FORMAT_PRIVATE;
    t->bt709 = standard == 1;
}

static void jpeg_settings(const camera_metadata_t *m, struct dbx_camera_target *t) {
    t->format = DBX_CAMERA_JPEG;
    t->quality = clamp(setting(m, ANDROID_JPEG_QUALITY, 0, 92), 1, 100);
    t->rotation = setting(m, ANDROID_JPEG_ORIENTATION, 0, 0);
    t->thumb_width = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_SIZE, 0, 0), 0, 512);
    t->thumb_height = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_SIZE, 1, 0), 0, 512);
    t->thumb_quality = clamp(setting(m, ANDROID_JPEG_THUMBNAIL_QUALITY, 0, 85), 1, 100);
}

static int lock_buffer(const camera3_stream_buffer_t *o, void **at) {
    const struct dbx_buffer *b = dbx_buffer_get(*o->buffer);
    return g_gralloc->lock(g_gralloc, *o->buffer, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, b->width, b->height, at);
}

static int host_picture(struct session *s, const struct request *r, struct dbx_camera_frame_done *done) {
    const camera_metadata_t *m = r->settings;
    struct dbx_camera_frame f = {.magic = DBX_CAMERA_MAGIC, .count = r->outputs};
    int fds[MAX_STREAMS], result = -1;
    uint32_t locked = 0;
    int64_t w = s->info.mode[0].width, h = s->info.mode[0].height, one = DBX_CAMERA_CROP_ONE;
    f.crop_x = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 0, 0) * one / w, 0, one - 1);
    f.crop_y = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 1, 0) * one / h, 0, one - 1);
    f.crop_width = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 2, w) * one / w, 1, one - f.crop_x);
    f.crop_height = clamp(setting(m, ANDROID_SCALER_CROP_REGION, 3, h) * one / h, 1, one - f.crop_y);

    for (; locked < r->outputs; locked++) {
        const camera3_stream_buffer_t *o = &r->output[locked];
        const struct dbx_buffer *b = dbx_buffer_get(*o->buffer);
        struct dbx_camera_target *t = &f.target[locked];
        void *at;
        if (!b) {
            ALOGE("a buffer of another kind");
            goto out;
        }
        if (o->acquire_fence >= 0) {
            struct pollfd p = {.fd = o->acquire_fence, .events = POLLIN};
            if (poll(&p, 1, 1000) != 1) goto out;
        }
        if (b->real_format == FORMAT_BLOB) {
            if (b->width <= JPEG_FOOTER || b->width > b->size) goto out;
            t->width = o->stream->width;
            t->height = o->stream->height;
            jpeg_settings(m, t);
            t->size = b->width - JPEG_FOOTER;
        } else if (b->real_format == FORMAT_YV12) {
            t->format = DBX_CAMERA_YV12;
            t->width = b->width;
            t->height = b->height;
            t->stride = b->byte_stride;
            t->size = b->size;
            yuv_kind(o->stream, t);
        } else {
            ALOGE("buffer in format %x", b->real_format);
            goto out;
        }
        fds[locked] = b->fd;
        if (lock_buffer(o, &at)) goto out;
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
    for (uint32_t i = 0; i < locked && !result; i++) {
        void *at;
        if (f.target[i].format != DBX_CAMERA_JPEG) continue;
        if (done->bytes[i] > f.target[i].size || lock_buffer(&r->output[i], &at)) { result = -1; break; }
        /* Where readers of a JPEG buffer look for its length */
        memcpy((char *)at + f.target[i].size, (int32_t[]){CAMERA3_JPEG_BLOB_ID, done->bytes[i]}, JPEG_FOOTER);
    }
out:
    while (locked--)
        if (g_gralloc->unlock(g_gralloc, *r->output[locked].buffer)) result = -1;
    return result;
}

/* ---- Session ---- */

static void tell_error(struct session *s, uint32_t number, int code) {
    camera3_notify_msg_t n = {.type = CAMERA3_MSG_ERROR};
    n.message.error.frame_number = number;
    n.message.error.error_code = code;
    s->callback->notify(s->callback, &n);
}

static void answer(struct session *s, struct request *r, camera_metadata_t *m, int64_t time_ns) {
    if (m) {
        camera3_notify_msg_t n = {.type = CAMERA3_MSG_SHUTTER};
        n.message.shutter.frame_number = r->number;
        n.message.shutter.timestamp = time_ns;
        s->callback->notify(s->callback, &n);
    } else {
        tell_error(s, r->number, CAMERA3_MSG_ERROR_REQUEST);
    }
    for (uint32_t i = 0; i < r->outputs; i++) {
        if (r->output[i].acquire_fence >= 0) close(r->output[i].acquire_fence);
        r->output[i].acquire_fence = r->output[i].release_fence = -1;
        r->output[i].status = m ? CAMERA3_BUFFER_STATUS_OK : CAMERA3_BUFFER_STATUS_ERROR;
    }
    camera3_capture_result_t c = {.frame_number = r->number, .result = m, .num_output_buffers = r->outputs,
                                  .output_buffers = r->output, .partial_result = m ? 1 : 0};
    s->callback->process_capture_result(s->callback, &c);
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
            ALOGE("the phone's camera is gone");
            reported = 1;
            tell_error(s, 0, CAMERA3_MSG_ERROR_DEVICE);
        }
        answer(s, r, m, done.time_ns);
        free_camera_metadata(m);
        free_camera_metadata(r->settings);
        free(r);

        pthread_mutex_lock(&s->lock);
        s->busy = 0;
        pthread_cond_broadcast(&s->change);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static struct session *of(const camera3_device_t *d) { return (struct session *)d; }

static int flush(const camera3_device_t *d) {
    struct session *s = of(d);
    pthread_mutex_lock(&s->lock);
    s->flushing++;
    while (s->head || s->busy) pthread_cond_wait(&s->change, &s->lock);
    s->flushing--;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static int initialize(const camera3_device_t *d, const camera3_callback_ops_t *callback) {
    struct session *s = of(d);
    s->callback = callback;
    return -pthread_create(&s->worker, NULL, work, s);
}

static int streams_fine(const struct dbx_camera_info *c, uint32_t n, camera3_stream_t *const *stream) {
    uint32_t files = 0;
    if (!n || n > MAX_STREAMS) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const camera3_stream_t *t = stream[i];
        if (t->stream_type != CAMERA3_STREAM_OUTPUT || t->rotation || t->width < 2 || t->height < 2 || !camera_fps(c, t->width, t->height)) return 0;
        if (t->format == FORMAT_BLOB) files++;
        else if (t->format != FORMAT_PRIVATE && t->format != FORMAT_YUV && t->format != FORMAT_YV12) return 0;
    }
    return files <= 1 && n - files <= 3;
}

static int configure(const camera3_device_t *d, camera3_stream_configuration_t *l) {
    struct session *s = of(d);
    uint32_t w = 0, h = 0;
    if (l->operation_mode || !streams_fine(&s->info, l->num_streams, l->streams)) return -EINVAL;
    flush(d);
    for (uint32_t i = 0; i < l->num_streams; i++) {
        camera3_stream_t *t = l->streams[i];
        ALOGI("stream %u: %ux%u format %x dataspace %x", i, t->width, t->height, t->format, t->data_space);
        t->usage |= GRALLOC_USAGE_HW_CAMERA_WRITE | GRALLOC_USAGE_SW_WRITE_OFTEN;
        t->max_buffers = 4;
        if (t->format == FORMAT_PRIVATE && !t->data_space) t->data_space = DATASPACE_VIDEO;
        if (t->width > w) w = t->width;
        if (t->height > h) h = t->height;
    }
    /* The largest sides of different streams together may be more than the camera has. */
    if (!camera_fps(&s->info, w, h)) w = s->info.mode[0].width, h = s->info.mode[0].height;
    if (s->lost) return -ENODEV;
    if (s->fd >= 0 && s->width == w && s->height == h) return 0;
    disconnect(s->fd);
    struct dbx_camera_hello hello = {DBX_CAMERA_MAGIC, DBX_CAMERA_OPEN, s->info.id, w, h};
    uint32_t status = 1;
    s->fd = connect_host(&hello, 5);
    if (s->fd < 0 || recv(s->fd, &status, sizeof(status), 0) != sizeof(status) || status) {
        ALOGE("the phone does not open its camera %u", s->info.id);
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        return -ENODEV;
    }
    s->width = w;
    s->height = h;
    return 0;
}

static const camera_metadata_t *usual_settings(const camera3_device_t *d, int kind) {
    struct session *s = of(d);
    if (kind < 1 || kind >= TEMPLATES) return NULL;
    if (!s->usual[kind]) s->usual[kind] = camera_default_request(&s->info, kind);
    return s->usual[kind];
}

static int take_request(const camera3_device_t *d, camera3_capture_request_t *q) {
    struct session *s = of(d);
    if (q->input_buffer || !q->num_output_buffers || q->num_output_buffers > MAX_STREAMS) return -EINVAL;
    if (q->settings) {
        free_camera_metadata(s->last);
        s->last = clone_camera_metadata(q->settings);
    }
    struct request *r = calloc(1, sizeof(*r));
    if (!r || !s->last || !(r->settings = clone_camera_metadata(s->last))) {
        free(r);
        return -EINVAL;
    }
    r->number = q->frame_number;
    r->outputs = q->num_output_buffers;
    memcpy(r->output, q->output_buffers, r->outputs * sizeof(r->output[0]));
    pthread_mutex_lock(&s->lock);
    while (s->queued >= MAX_REQUESTS) pthread_cond_wait(&s->change, &s->lock);
    *s->tail = r;
    s->tail = &r->next;
    s->queued++;
    pthread_cond_broadcast(&s->change);
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static void dump(const camera3_device_t *d, int fd) {
    struct session *s = of(d);
    dprintf(fd, "droidbox: camera %u of the phone, %ux%u, %d waiting%s\n", s->info.id, s->width, s->height, s->queued, s->lost ? ", gone" : "");
}

static int session_close(hw_device_t *d) {
    struct session *s = (struct session *)d;
    pthread_mutex_lock(&s->lock);
    s->stop = 1;
    pthread_cond_broadcast(&s->change);
    pthread_mutex_unlock(&s->lock);
    if (s->callback) pthread_join(s->worker, NULL);
    disconnect(s->fd);
    free_camera_metadata(s->last);
    for (int i = 0; i < TEMPLATES; i++) free_camera_metadata(s->usual[i]);
    ALOGI("camera %u closed", s->info.id);
    free(s);
    return 0;
}

static camera3_device_ops_t g_ops = {
    .initialize = initialize,
    .configure_streams = configure,
    .construct_default_request_settings = usual_settings,
    .process_capture_request = take_request,
    .dump = dump,
    .flush = flush,
};

/* ---- Module ---- */

static int slot_of(const char *id) {
    char *end;
    long i = strtol(id, &end, 10);
    return *end || end == id || i < 0 || i >= g_slots || !g_slot[i].present ? -1 : (int)i;
}

static int open_camera(const hw_module_t *m, const char *id, hw_device_t **out) {
    int i = slot_of(id);
    if (i < 0) return -ENODEV;
    struct session *s = calloc(1, sizeof(*s));
    if (!s) return -ENOMEM;
    s->base.common = (hw_device_t){.tag = HARDWARE_DEVICE_TAG, .version = CAMERA_DEVICE_API_VERSION_3_3,
                                   .module = (hw_module_t *)m, .close = session_close};
    s->base.ops = &g_ops;
    s->info = g_slot[i].info;
    s->tail = &s->head;
    s->fd = -1;
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->change, NULL);
    *out = &s->base.common;
    return 0;
}

/* Video sizes that every camera can do well: apps read the file named here when they first ask. */
static void set_profiles(void) {
    static const struct { const char *name; uint32_t width, height; } level[] = {
        {"1080p", 1920, 1080}, {"720p", 1280, 720}, {"480p", 640, 480}};
    char path[PROP_VALUE_MAX];
    int k = 0;
    for (int i = 0; i < g_slots; i++)
        while (g_slot[i].present && k < 2 && camera_fps(&g_slot[i].info, level[k].width, level[k].height) < 24) k++;
    snprintf(path, sizeof(path), "/vendor/etc/media_profiles_%s.xml", level[k].name);
    if (__system_property_set("media.settings.xml", path)) ALOGE("cannot choose %s", path);
}

static void set_cameras(const struct dbx_camera_list *l) {
    int n = l->count > DBX_CAMERA_MAX ? 0 : l->count;
    /* Many apps expect a camera on each side. A computer's first one looks at the user; a phone says which one does. */
    g_slots = n == 1 ? 2 : n;
    for (int i = 0; i < g_slots; i++) {
        struct slot *s = &g_slot[i];
        s->info = l->camera[n == 1 ? 0 : i < 2 && !l->camera[0].facing ? 1 - i : i];
        s->front = n > 1 && s->info.facing ? s->info.facing == DBX_CAMERA_FRONT : i == 1;
        s->present = s->info.modes && s->info.modes <= DBX_CAMERA_MODES;
        for (uint32_t k = 0; k < s->info.modes && s->present; k++) {
            const struct dbx_camera_mode *m = &s->info.mode[k];
            if (!m->width || !m->height || !m->fps || m->width > 8192 || m->height > 8192) s->present = 0;
        }
    }
    ALOGI("the phone has %d camera(s)", n);
    set_profiles();
}

static int ask(struct dbx_camera_list *l, int seconds) {
    struct dbx_camera_hello hello = {.magic = DBX_CAMERA_MAGIC, .what = DBX_CAMERA_LIST};
    int s = connect_host(&hello, seconds);
    if (s >= 0 && recv(s, l, sizeof(*l), 0) == (ssize_t)sizeof(*l)) return s;
    if (s >= 0) close(s);
    return -1;
}

/* The phone's cameras change when the user allows their use. Android asks for them only at the start, so start again then. */
static void *watch(void *arg) {
    int s = (int)(intptr_t)arg;
    struct dbx_camera_list l;
    memset(&l, 0, sizeof(l));
    if (s >= 0) setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &(struct timeval){0}, sizeof(struct timeval));
    for (;;) {
        if (s < 0) {
            sleep(5);
            s = ask(&l, 0);
        } else if (recv(s, &l, sizeof(l), 0) != (ssize_t)sizeof(l)) {
            close(s);
            s = -1;
        }
        if (s >= 0 && memcmp(&l, &g_list, sizeof(l))) {
            ALOGI("other cameras now, starting again");
            _exit(0);
        }
    }
}

static int start(void) {
    pthread_t t;
    void *lib = dlopen("/vendor/lib64/hw/gralloc.droidbox.so", RTLD_NOW);
    if (!lib || !(g_gralloc = dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR))) {
        ALOGE("no gralloc: %s", dlerror());
        return -ENODEV;
    }
    int s = ask(&g_list, 5);
    if (s < 0) memset(&g_list, 0, sizeof(g_list));
    set_cameras(&g_list);
    if (!pthread_create(&t, NULL, watch, (void *)(intptr_t)s)) pthread_detach(t);
    return 0;
}

static int count(void) { return g_slots; }

static int about(int i, struct camera_info *out) {
    if (i < 0 || i >= g_slots || !g_slot[i].present) return -ENODEV;
    struct slot *s = &g_slot[i];
    if (!s->about) s->about = camera_characteristics(&s->info, s->front);
    if (!s->about) return -ENOMEM;
    *out = (struct camera_info){.facing = s->front ? CAMERA_FACING_FRONT : CAMERA_FACING_BACK, .orientation = s->info.orientation % 360,
                                .device_version = CAMERA_DEVICE_API_VERSION_3_3, .static_camera_characteristics = s->about,
                                .resource_cost = 100};
    return 0;
}

static int set_callbacks(const camera_module_callbacks_t *c) { (void)c; return 0; }
static int torch(const char *id, bool on) { (void)id, (void)on; return -ENOSYS; }

static hw_module_methods_t g_methods = {.open = open_camera};

__attribute__((visibility("default"))) camera_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "droidbox camera",
        .author = "droidbox",
        .methods = &g_methods,
    },
    .get_number_of_cameras = count,
    .get_camera_info = about,
    .set_callbacks = set_callbacks,
    .set_torch_mode = torch,
    .init = start,
};
