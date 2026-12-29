/* droidbox-camera: gives Android the pictures of the host's cameras (V4L2, or an Android phone's camera service).
 *
 * usage: droidbox-camera DIRECTORY   (listens on DIRECTORY/camera.sock)
 * DROIDBOX_CAMERA=/dev/videoN offers only that one; DROIDBOX_CAMERA=none offers nothing.
 *
 * A camera is only opened while an Android app uses one. Messages come from the guest and are not trusted. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libyuv.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <turbojpeg.h>
#include <unistd.h>

#include "droidbox_camera.h"

#ifdef __ANDROID__
#include <android/log.h>
#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "droidbox-camera", __VA_ARGS__)
#else
#define LOG(...) fprintf(stderr, "droidbox-camera: " __VA_ARGS__)
#endif
#define MAX_CONNECTIONS 16
#define MAX_SIDE 8192
#define FRAME_TIMEOUT_MS 3000
#define STALE_NS 100000000LL
#define ALIGN(v, a) (((v) + (a) - 1) & ~((a) - 1))

struct kind {
    int full_range; /* 0 to 255 as in JPEG files, not Y 16 to 235, U and V 16 to 240 */
    int bt709;      /* not BT.601 */
};

/* A picture in planar 4:2:0. */
struct picture {
    uint8_t *memory;
    size_t capacity;
    uint8_t *plane[3];
    int stride[3];
    int width, height;
    struct kind kind;
};

static const struct kind g_jpeg = {.full_range = 1};
static int g_connections;

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* ---- Pictures ---- */

static int shape(struct picture *p, int w, int h) {
    int cw = (w + 1) / 2, ch = (h + 1) / 2, ys = ALIGN(w, 64), cs = ALIGN(cw, 64);
    size_t need = (size_t)ys * h + 2 * (size_t)cs * ch;
    if (need > p->capacity) {
        free(p->memory);
        p->capacity = 0;
        p->memory = aligned_alloc(64, ALIGN(need, 64));
        if (!p->memory) return -1;
        p->capacity = need;
    }
    p->plane[0] = p->memory;
    p->plane[1] = p->memory + (size_t)ys * h;
    p->plane[2] = p->plane[1] + (size_t)cs * ch;
    p->stride[0] = ys;
    p->stride[1] = p->stride[2] = cs;
    p->width = w;
    p->height = h;
    return 0;
}

static uint8_t clip(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* From one kind of YUV to another: Y' = y0 + yy Y + yu U + yv V, U' = uu U + uv V, V' = vu U + vv V. */
static void convert(uint8_t *const plane[3], const int stride[3], int w, int h, struct kind from, struct kind to) {
    static const double k[2][2] = {{0.299, 0.114}, {0.2126, 0.0722}}; /* parts of red and blue in Y */
    double r1 = k[from.bt709][0], b1 = k[from.bt709][1], r2 = k[to.bt709][0], b2 = k[to.bt709][1], g = (1 - r2 - b2) / (1 - r1 - b1);
    double u = 2 * (1 - b1), v = 2 * (1 - r1); /* blue - Y and red - Y for U and V of 1 */
    double a = b2 * u - g * b1 * u, b = r2 * v - g * r1 * v;
    double cin = from.full_range ? 255 : 224, cout = to.full_range ? 255 : 224;
    double yin = from.full_range ? 255 : 219, yout = to.full_range ? 255 : 219, one = 1 << 14, c = one * cout / cin;
    int yy = lrint(one * yout / yin), yu = lrint(one * a * yout / cin), yv = lrint(one * b * yout / cin);
    int uu = lrint(c * (u - a) / (2 * (1 - b2))), uv = lrint(c * -b / (2 * (1 - b2)));
    int vu = lrint(c * -a / (2 * (1 - r2))), vv = lrint(c * (v - b) / (2 * (1 - r2)));
    int y0 = ((to.full_range ? 0 : 16) << 14) - (from.full_range ? 0 : 16) * yy + (1 << 13), cw = (w + 1) / 2;
    int part[MAX_SIDE + 2];
    for (int y = 0; y < (h + 1) / 2; y++) {
        uint8_t *restrict pu = plane[1] + (size_t)y * stride[1], *restrict pv = plane[2] + (size_t)y * stride[2];
        for (int x = 0; x < cw; x++) part[2 * x] = part[2 * x + 1] = y0 + yu * (pu[x] - 128) + yv * (pv[x] - 128);
        for (int x = 0; x < cw; x++) {
            int cu = pu[x] - 128, cv = pv[x] - 128;
            pu[x] = clip(128 + ((uu * cu + uv * cv + (1 << 13)) >> 14));
            pv[x] = clip(128 + ((vu * cu + vv * cv + (1 << 13)) >> 14));
        }
        for (int l = 2 * y; l < 2 * y + 2 && l < h; l++) {
            uint8_t *restrict line = plane[0] + (size_t)l * stride[0];
            for (int x = 0; x < w; x++) line[x] = clip((yy * line[x] + part[x]) >> 14);
        }
    }
}

/* Scales the middle of the wanted part, cut to the target's proportions. */
static int scale(const struct picture *in, const struct dbx_camera_frame *f, uint8_t *const plane[3],
                 const int stride[3], int w, int h, struct kind kind) {
    int64_t cw = (int64_t)in->width * f->crop_width / DBX_CAMERA_CROP_ONE,
            ch = (int64_t)in->height * f->crop_height / DBX_CAMERA_CROP_ONE;
    int64_t x = (int64_t)in->width * f->crop_x / DBX_CAMERA_CROP_ONE,
            y = (int64_t)in->height * f->crop_y / DBX_CAMERA_CROP_ONE;
    if (cw * h > ch * w) {
        int64_t n = ch * w / h;
        x += (cw - n) / 2;
        cw = n;
    } else {
        int64_t n = cw * h / w;
        y += (ch - n) / 2;
        ch = n;
    }
    x &= ~1, y &= ~1, cw &= ~1, ch &= ~1;
    if (cw < 2 || ch < 2 || x < 0 || y < 0 || x + cw > in->width || y + ch > in->height) return -1;
    if (I420Scale(in->plane[0] + y * in->stride[0] + x, in->stride[0],
                     in->plane[1] + y / 2 * in->stride[1] + x / 2, in->stride[1],
                     in->plane[2] + y / 2 * in->stride[2] + x / 2, in->stride[2], cw, ch,
                     plane[0], stride[0], plane[1], stride[1], plane[2], stride[2], w, h, kFilterBox))
        return -1;
    if (in->kind.full_range != kind.full_range || in->kind.bt709 != kind.bt709)
        convert(plane, stride, w, h, in->kind, kind);
    return 0;
}

/* ---- JPEG with Exif ---- */

struct exif {
    uint8_t *at;      /* start of the TIFF header */
    uint32_t entry;   /* where the next entry goes */
    uint32_t data;    /* where the next long value goes */
};

static void put16(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v), put16(p + 2, v >> 16); }

/* Starts a directory of n entries; the caller sets where the following one is. */
static uint32_t directory(struct exif *e, int n) {
    uint32_t start = e->data;
    put16(e->at + start, n);
    e->entry = start + 2;
    e->data = start + 2 + 12 * n + 4;
    put32(e->at + e->data - 4, 0);
    return start;
}

static void number(struct exif *e, int tag, int type, uint32_t v) { /* type 3: 16 bit, 4: 32 bit */
    uint8_t *p = e->at + e->entry;
    put16(p, tag), put16(p + 2, type), put32(p + 4, 1), put32(p + 8, v);
    e->entry += 12;
}

static void text(struct exif *e, int tag, const char *s) { /* more than 3 characters */
    uint8_t *p = e->at + e->entry;
    uint32_t n = strlen(s) + 1;
    put16(p, tag), put16(p + 2, 2), put32(p + 4, n), put32(p + 8, e->data);
    memcpy(e->at + e->data, s, n);
    e->data += ALIGN(n, 2);
    e->entry += 12;
}

/* Returns a whole JPEG from turbojpeg (free with tjFree), 0 bytes if it failed. */
static unsigned long compress(tjhandle tj, const struct picture *p, int quality, unsigned char **out) {
    unsigned long n = 0;
    const unsigned char *planes[3] = {p->plane[0], p->plane[1], p->plane[2]};
    *out = NULL;
    if (tjCompressFromYUVPlanes(tj, planes, p->width, p->stride, p->height, TJSAMP_420, out, &n, quality, 0)) {
        LOG("JPEG: %s\n", tjGetErrorStr2(tj));
        return 0;
    }
    return n;
}

static uint32_t write_jpeg(tjhandle tj, const struct picture *p, const struct picture *thumb,
                           const struct dbx_camera_target *t, uint8_t *out, uint32_t room) {
    unsigned char *file, *small = NULL;
    unsigned long n = compress(tj, p, t->quality, &file), sn = thumb ? compress(tj, thumb, t->thumb_quality, &small) : 0;
    uint32_t total = 0;
    static _Thread_local uint8_t head[65536];
    if (sn > 60000) sn = 0; /* the whole Exif part must fit in 64 KiB */
    if (n < 20) goto out;

    memset(head, 0, 1024);
    memcpy(head, "\xff\xd8\xff\xe1\0\0Exif\0\0II*\0\x08\0\0\0", 20);
    struct exif e = {.at = head + 12, .data = 8};
    char now[32];
    time_t clock = time(NULL);
    struct tm tm;
    strftime(now, sizeof(now), "%Y:%m:%d %H:%M:%S", localtime_r(&clock, &tm));
    uint32_t first = directory(&e, 5);
    text(&e, 0x10f, "droidbox");
    text(&e, 0x110, "Host camera");
    number(&e, 0x112, 3, t->rotation == 90 ? 6 : t->rotation == 180 ? 3 : t->rotation == 270 ? 8 : 1);
    text(&e, 0x132, now);
    number(&e, 0x8769, 4, e.data);
    directory(&e, 4);
    text(&e, 0x9003, now);
    text(&e, 0x9004, now);
    number(&e, 0xa002, 4, p->width);
    number(&e, 0xa003, 4, p->height);
    if (sn) {
        put32(e.at + first + 2 + 12 * 5, e.data);
        directory(&e, 3);
        number(&e, 0x103, 3, 6);
        number(&e, 0x201, 4, e.data);
        number(&e, 0x202, 4, sn);
        memcpy(e.at + e.data, small, sn);
        e.data += sn;
    }
    uint32_t length = e.data + 8; /* with its own size and "Exif\0\0" */
    head[4] = length >> 8, head[5] = length;

    /* The Exif part takes the place of turbojpeg's JFIF part. */
    uint32_t skip = 2;
    if (file[2] == 0xff && file[3] == 0xe0) skip += 2 + (file[4] << 8 | file[5]);
    if (skip < n && length + 4 + (n - skip) <= room) {
        memcpy(out, head, length + 4);
        memcpy(out + length + 4, file + skip, n - skip);
        total = length + 4 + (n - skip);
    } else
        LOG("a picture of %lu bytes does not fit in %u\n", n, room);
out:
    tjFree(file);
    tjFree(small);
    return total;
}

#ifdef __ANDROID__
#include "camera_ndk.h"
#else
#include "camera_v4l2.h"
#endif

/* ---- The guest's requests ---- */

static int sane(const struct dbx_camera_frame *f, int fds) {
    const uint32_t one = DBX_CAMERA_CROP_ONE;
    if (f->magic != DBX_CAMERA_MAGIC || !f->count || f->count > DBX_CAMERA_TARGETS || (int)f->count != fds ||
        f->crop_width > one || f->crop_height > one || f->crop_x > one - f->crop_width || f->crop_y > one - f->crop_height)
        return 0;
    for (uint32_t i = 0; i < f->count; i++) {
        const struct dbx_camera_target *t = &f->target[i];
        if (t->width < 2 || t->height < 2 || t->width > MAX_SIDE || t->height > MAX_SIDE || !t->size || t->size > 1u << 28) return 0;
        if (t->format == DBX_CAMERA_YV12) {
            if (t->stride < t->width || t->stride > 2 * MAX_SIDE ||
                (uint64_t)t->stride * t->height + 2ull * ALIGN(t->stride / 2, 16) * ((t->height + 1) / 2) > t->size)
                return 0;
        } else if (t->format != DBX_CAMERA_JPEG || t->quality < 1 || t->quality > 100 || t->thumb_width > 512 ||
                   t->thumb_height > 512 || t->thumb_quality < 1 || t->thumb_quality > 100)
            return 0;
    }
    return 1;
}

static int fill(struct camera *c, const struct dbx_camera_frame *f, const struct dbx_camera_target *t, int fd, uint32_t *bytes) {
    /* The guest must not be able to shorten the memory while it is written to. */
    int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0 || !(seals & F_SEAL_SHRINK) || lseek(fd, 0, SEEK_END) < (off_t)t->size) return -1;
    uint8_t *out = mmap(NULL, t->size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, 0);
    if (out == MAP_FAILED) return -1;
    int r = -1;
    if (t->format == DBX_CAMERA_YV12) {
        int cs = ALIGN(t->stride / 2, 16);
        uint8_t *v = out + (size_t)t->stride * t->height, *u = v + (size_t)cs * ((t->height + 1) / 2);
        r = scale(&c->now, f, (uint8_t *[]){out, u, v}, (int[]){t->stride, cs, cs}, t->width, t->height,
                  (struct kind){!!t->full_range, !!t->bt709});
    } else if (!shape(&c->scaled, t->width, t->height) &&
               !scale(&c->now, f, c->scaled.plane, c->scaled.stride, t->width, t->height, g_jpeg)) {
        int thumb = t->thumb_width > 1 && t->thumb_height > 1 && !shape(&c->thumb, t->thumb_width, t->thumb_height) &&
                    !scale(&c->now, f, c->thumb.plane, c->thumb.stride, t->thumb_width, t->thumb_height, g_jpeg);
        *bytes = write_jpeg(c->tj, &c->scaled, thumb ? &c->thumb : NULL, t, out, t->size);
        r = *bytes ? 0 : -1;
    }
    munmap(out, t->size);
    return r;
}

static void serve_camera(int s, const struct dbx_camera_hello *hello) {
    struct camera c = CAMERA_NONE;
    uint32_t status = camera_open(&c, hello->id, hello->width, hello->height) ? 1 : 0;
    if (send(s, &status, sizeof(status), MSG_NOSIGNAL) != sizeof(status) || status) goto out;
    for (;;) {
        struct dbx_camera_frame f;
        union { char buf[CMSG_SPACE(DBX_CAMERA_TARGETS * sizeof(int))]; struct cmsghdr align; } u;
        struct iovec io = {&f, sizeof(f)};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
        ssize_t n = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        int fds[DBX_CAMERA_TARGETS], nfds = 0;
        for (struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL; h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && !nfds) {
                nfds = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                memcpy(fds, CMSG_DATA(h), nfds * sizeof(int));
            }
        int fine = n == (ssize_t)sizeof(f) && sane(&f, nfds);
        struct dbx_camera_frame_done d = {.status = DBX_CAMERA_GONE};
        if (fine && !capture(&c, &d.time_ns)) {
            d.status = DBX_CAMERA_FINE;
            for (uint32_t i = 0; i < f.count; i++)
                if (fill(&c, &f, &f.target[i], fds[i], &d.bytes[i])) d.status = DBX_CAMERA_FAILED;
        }
        for (int i = 0; i < nfds; i++) close(fds[i]);
        if (!fine || send(s, &d, sizeof(d), MSG_NOSIGNAL) != (ssize_t)sizeof(d) || d.status == DBX_CAMERA_GONE) break;
    }
out:
    camera_close(&c);
}

static void *connection(void *arg) {
    int s = (int)(intptr_t)arg;
    struct dbx_camera_hello h;
    if (recv(s, &h, sizeof(h), 0) == (ssize_t)sizeof(h) && h.magic == DBX_CAMERA_MAGIC) {
        if (h.what == DBX_CAMERA_LIST) serve_list(s);
        else if (h.what == DBX_CAMERA_OPEN) serve_camera(s, &h);
    }
    close(s);
    __atomic_sub_fetch(&g_connections, 1, __ATOMIC_RELAXED);
    return NULL;
}

int main(int argc, char **argv) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (argc != 2 || snprintf(a.sun_path, sizeof(a.sun_path), "%s/" DBX_CAMERA_SOCKET, argv[1]) >= (int)sizeof(a.sun_path)) {
        fprintf(stderr, "usage: droidbox-camera DIRECTORY\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    unlink(a.sun_path);
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    /* Android's camera provider has its own uid */
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || chmod(a.sun_path, 0666) || listen(s, 16)) {
        perror("droidbox-camera: socket");
        return 1;
    }
    for (;;) {
        int fd = accept4(s, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR && errno != ECONNABORTED) usleep(100000);
            continue;
        }
        pthread_t t;
        if (__atomic_add_fetch(&g_connections, 1, __ATOMIC_RELAXED) > MAX_CONNECTIONS ||
            pthread_create(&t, NULL, connection, (void *)(intptr_t)fd)) {
            __atomic_sub_fetch(&g_connections, 1, __ATOMIC_RELAXED);
            close(fd);
        } else
            pthread_detach(t);
    }
}
