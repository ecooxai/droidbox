/* The host's cameras through V4L2. Part of droidbox-camera.c. */
#pragma once
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>

#define MAX_FORMATS 512
#define BUFFERS 4

struct format {
    uint32_t fourcc, width, height, fps;
};

static int xioctl(int fd, unsigned long request, void *arg) {
    int r;
    do r = ioctl(fd, request, arg); while (r < 0 && errno == EINTR);
    return r;
}

/* ---- What the cameras can do ---- */

static int understood(uint32_t fourcc) {
    return fourcc == V4L2_PIX_FMT_YUYV || fourcc == V4L2_PIX_FMT_NV12 || fourcc == V4L2_PIX_FMT_YUV420 ||
           fourcc == V4L2_PIX_FMT_MJPEG || fourcc == V4L2_PIX_FMT_JPEG;
}

static uint32_t best_fps(int fd, uint32_t fourcc, uint32_t w, uint32_t h) {
    uint32_t best = 0;
    for (int i = 0; i < 64; i++) {
        struct v4l2_frmivalenum v = {.index = i, .pixel_format = fourcc, .width = w, .height = h};
        if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &v)) break;
        struct v4l2_fract f = v.type == V4L2_FRMIVAL_TYPE_DISCRETE ? v.discrete : v.stepwise.min;
        uint32_t fps = f.numerator ? (f.denominator + f.numerator / 2) / f.numerator : 0;
        if (fps > best) best = fps;
        if (v.type != V4L2_FRMIVAL_TYPE_DISCRETE) break;
    }
    return best ? best : 30;
}

static int read_formats(int fd, struct format *out, int max) {
    static const uint32_t usual[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 960}, {1280, 720},
                                        {800, 600},   {640, 480},   {640, 360},   {320, 240}};
    int n = 0;
    struct v4l2_capability cap;
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap)) return 0;
    uint32_t can = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    if (!(can & V4L2_CAP_VIDEO_CAPTURE) || !(can & V4L2_CAP_STREAMING)) return 0;
    for (int i = 0; i < 128; i++) {
        struct v4l2_fmtdesc d = {.index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
        if (xioctl(fd, VIDIOC_ENUM_FMT, &d)) break;
        if (!understood(d.pixelformat)) continue;
        for (int j = 0; j < 128 && n < max; j++) {
            struct v4l2_frmsizeenum s = {.index = j, .pixel_format = d.pixelformat};
            if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s)) break;
            if (s.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                uint32_t w = s.discrete.width, h = s.discrete.height;
                if (w && h && w <= MAX_SIDE && h <= MAX_SIDE && !(w & 1) && !(h & 1))
                    out[n++] = (struct format){d.pixelformat, w, h, best_fps(fd, d.pixelformat, w, h)};
                continue;
            }
            for (size_t u = 0; u < sizeof(usual) / sizeof(usual[0]) && n < max; u++) {
                uint32_t w = usual[u][0], h = usual[u][1];
                if (w < s.stepwise.min_width || w > s.stepwise.max_width || h < s.stepwise.min_height ||
                    h > s.stepwise.max_height || (s.stepwise.step_width && (w - s.stepwise.min_width) % s.stepwise.step_width) ||
                    (s.stepwise.step_height && (h - s.stepwise.min_height) % s.stepwise.step_height))
                    continue;
                out[n++] = (struct format){d.pixelformat, w, h, best_fps(fd, d.pixelformat, w, h)};
            }
            break;
        }
    }
    return n;
}

static int allowed(uint32_t id) {
    const char *only = getenv("DROIDBOX_CAMERA");
    char path[32];
    snprintf(path, sizeof(path), "/dev/video%u", id);
    return !only || !*only || !strcmp(only, path);
}

static int open_camera(uint32_t id) {
    char path[32];
    if (id > 255 || !allowed(id)) return -1;
    snprintf(path, sizeof(path), "/dev/video%u", id);
    return open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
}

static int larger_first(const void *a, const void *b) {
    const struct dbx_camera_mode *x = a, *y = b;
    uint32_t p = x->width * x->height, q = y->width * y->height;
    return p < q ? 1 : p > q ? -1 : (int)y->width - (int)x->width;
}

static void list_cameras(struct dbx_camera_list *l) {
    memset(l, 0, sizeof(*l));
    for (uint32_t id = 0; id < 64 && l->count < DBX_CAMERA_MAX; id++) {
        int fd = open_camera(id);
        if (fd < 0) continue;
        struct format f[MAX_FORMATS];
        struct dbx_camera_mode m[MAX_FORMATS];
        int n = read_formats(fd, f, MAX_FORMATS), k = 0;
        close(fd);
        for (int i = 0; i < n; i++) {
            int j = 0;
            while (j < k && (m[j].width != f[i].width || m[j].height != f[i].height)) j++;
            if (j == k) m[k++] = (struct dbx_camera_mode){f[i].width, f[i].height, f[i].fps};
            else if (f[i].fps > m[j].fps) m[j].fps = f[i].fps;
        }
        if (!k) continue;
        qsort(m, k, sizeof(m[0]), larger_first);
        struct dbx_camera_info *c = &l->camera[l->count++];
        c->id = id;
        c->modes = k < DBX_CAMERA_MODES ? k : DBX_CAMERA_MODES;
        memcpy(c->mode, m, c->modes * sizeof(m[0]));
    }
}

static void serve_list(int s) {
    struct dbx_camera_list now, last;
    int watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (watch >= 0) inotify_add_watch(watch, "/dev", IN_CREATE | IN_DELETE | IN_ATTRIB);
    list_cameras(&last);
    while (send(s, &last, sizeof(last), MSG_NOSIGNAL) == (ssize_t)sizeof(last)) {
        do {
            struct pollfd p[2] = {{.fd = s, .events = POLLIN}, {.fd = watch, .events = POLLIN}};
            if (poll(p, 2, -1) < 0 && errno != EINTR) goto out;
            if (p[0].revents) goto out; /* the guest has nothing to say here: it left */
            /* A new device's permissions are set a moment after it appears. */
            usleep(300000);
            char events[4096];
            while (read(watch, events, sizeof(events)) > 0) {}
            list_cameras(&now);
        } while (!memcmp(&now, &last, sizeof(now)));
        last = now;
    }
out:
    if (watch >= 0) close(watch);
}

/* ---- Capture ---- */

struct camera {
    int fd, streaming;
    struct format format;
    uint32_t line;
    struct { void *at; size_t size; } buffer[BUFFERS];
    uint32_t buffers;
    struct picture now, scaled, thumb;
    tjhandle tj;
};

#define CAMERA_NONE {.fd = -1}

static void camera_close(struct camera *c) {
    for (uint32_t i = 0; i < c->buffers; i++) munmap(c->buffer[i].at, c->buffer[i].size);
    if (c->fd >= 0) close(c->fd);
    if (c->tj) tjDestroy(c->tj);
    free(c->now.memory), free(c->scaled.memory), free(c->thumb.memory);
}

/* The smallest that covers what is wanted at 30 pictures a second, or else the nearest to it. */
static int better(const struct format *a, const struct format *b, uint32_t w, uint32_t h) {
    int ca = a->width >= w && a->height >= h, cb = b->width >= w && b->height >= h;
    if (ca != cb) return ca;
    int fa = a->fps < 30 ? a->fps : 30, fb = b->fps < 30 ? b->fps : 30;
    if (fa != fb) return fa > fb;
    uint64_t pa = (uint64_t)a->width * a->height, pb = (uint64_t)b->width * b->height;
    if (pa != pb) return ca ? pa < pb : pa > pb;
    /* raw pictures need no decoding */
    return b->fourcc == V4L2_PIX_FMT_MJPEG || b->fourcc == V4L2_PIX_FMT_JPEG;
}

static int camera_open(struct camera *c, uint32_t id, uint32_t w, uint32_t h) {
    struct format f[MAX_FORMATS];
    c->fd = open_camera(id);
    if (c->fd < 0) {
        LOG("/dev/video%u: %s\n", id, strerror(errno));
        return -1;
    }
    int n = read_formats(c->fd, f, MAX_FORMATS);
    if (!n) return -1;
    struct format *best = f;
    for (int i = 1; i < n; i++)
        if (better(&f[i], best, w, h)) best = &f[i];
    struct v4l2_format v = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    v.fmt.pix.width = best->width;
    v.fmt.pix.height = best->height;
    v.fmt.pix.pixelformat = best->fourcc;
    v.fmt.pix.field = V4L2_FIELD_ANY;
    if (xioctl(c->fd, VIDIOC_S_FMT, &v)) {
        LOG("/dev/video%u: %s\n", id, strerror(errno));
        return -1;
    }
    c->format = (struct format){v.fmt.pix.pixelformat, v.fmt.pix.width, v.fmt.pix.height, best->fps};
    c->line = v.fmt.pix.bytesperline;
    if (!understood(c->format.fourcc) || c->format.width > MAX_SIDE || c->format.height > MAX_SIDE) return -1;
    const struct v4l2_pix_format *p = &v.fmt.pix;
    uint32_t enc = p->ycbcr_enc ? p->ycbcr_enc : V4L2_MAP_YCBCR_ENC_DEFAULT(p->colorspace);
    uint32_t range = p->quantization ? p->quantization : V4L2_MAP_QUANTIZATION_DEFAULT(0, p->colorspace, enc);
    if (c->format.fourcc == V4L2_PIX_FMT_MJPEG || c->format.fourcc == V4L2_PIX_FMT_JPEG) c->now.kind = g_jpeg;
    else c->now.kind = (struct kind){range == V4L2_QUANTIZATION_FULL_RANGE, enc == V4L2_YCBCR_ENC_709 || enc == V4L2_YCBCR_ENC_XV709};
    struct v4l2_streamparm s = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    s.parm.capture.timeperframe = (struct v4l2_fract){1, best->fps};
    xioctl(c->fd, VIDIOC_S_PARM, &s); /* not all cameras have a choice */

    struct v4l2_requestbuffers r = {.count = BUFFERS, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (xioctl(c->fd, VIDIOC_REQBUFS, &r) || !r.count) {
        LOG("/dev/video%u: %s\n", id, strerror(errno));
        return -1;
    }
    for (uint32_t i = 0; i < r.count && i < BUFFERS; i++) {
        struct v4l2_buffer b = {.index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
        if (xioctl(c->fd, VIDIOC_QUERYBUF, &b)) return -1;
        void *p = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, b.m.offset);
        if (p == MAP_FAILED) return -1;
        c->buffer[i].at = p;
        c->buffer[i].size = b.length;
        c->buffers++;
        if (xioctl(c->fd, VIDIOC_QBUF, &b)) return -1;
    }
    c->tj = tjInitCompress();
    LOG("/dev/video%u: %ux%u %.4s at %u fps for %ux%u\n", id, c->format.width, c->format.height,
        (char *)&c->format.fourcc, c->format.fps, w, h);
    return c->tj ? 0 : -1;
}

static int unpack(struct camera *c, const uint8_t *data, size_t bytes) {
    int w = c->format.width, h = c->format.height, line = c->line;
    struct picture *p = &c->now;
    if (shape(p, w, h)) return -1;
#define OUT p->plane[0], p->stride[0], p->plane[1], p->stride[1], p->plane[2], p->stride[2], w, h
    int r = -1;
    switch (c->format.fourcc) {
    case V4L2_PIX_FMT_YUYV:
        if (line >= 2 * w && bytes >= (size_t)line * h) r = YUY2ToI420(data, line, OUT);
        break;
    case V4L2_PIX_FMT_NV12:
        if (line >= w && bytes >= (size_t)line * h * 3 / 2)
            r = NV12ToI420(data, line, data + (size_t)line * h, line, OUT);
        break;
    case V4L2_PIX_FMT_YUV420:
        if (line >= w && bytes >= (size_t)line * h * 3 / 2) {
            const uint8_t *u = data + (size_t)line * h, *v = u + (size_t)line / 2 * (h / 2);
            r = I420Copy(data, line, u, line / 2, v, line / 2, OUT);
        }
        break;
    default: r = MJPGToI420(data, bytes, OUT, w, h);
    }
#undef OUT
    return r;
}

/* Waits for the camera's next picture. */
static int capture(struct camera *c, int64_t *time_ns) {
    if (!c->streaming) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(c->fd, VIDIOC_STREAMON, &type)) {
            LOG("the camera does not start: %s\n", strerror(errno));
            return -1;
        }
        c->streaming = 1;
    }
    int64_t give_up = now_ns() + FRAME_TIMEOUT_MS * 1000000LL;
    for (;;) {
        struct v4l2_buffer b, newer;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(c->fd, VIDIOC_DQBUF, &b)) {
            int64_t left = (give_up - now_ns()) / 1000000;
            struct pollfd p = {.fd = c->fd, .events = POLLIN};
            if (errno != EAGAIN || left <= 0 || (poll(&p, 1, left) < 0 && errno != EINTR)) {
                LOG("no picture from the camera: %s\n", strerror(errno));
                return -1;
            }
            if (p.revents & (POLLERR | POLLHUP) && !(p.revents & POLLIN)) return -1;
            continue;
        }
        /* If the guest was slow, only the latest one counts. */
        for (;;) {
            memset(&newer, 0, sizeof(newer));
            newer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            newer.memory = V4L2_MEMORY_MMAP;
            if (xioctl(c->fd, VIDIOC_DQBUF, &newer)) break;
            xioctl(c->fd, VIDIOC_QBUF, &b);
            b = newer;
        }
        int64_t t = b.timestamp.tv_sec * 1000000000LL + b.timestamp.tv_usec * 1000LL, now = now_ns();
        int monotonic = (b.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
        int bad = b.index >= c->buffers || b.flags & V4L2_BUF_FLAG_ERROR || (monotonic && now - t > STALE_NS) ||
                  unpack(c, c->buffer[b.index].at, b.bytesused);
        xioctl(c->fd, VIDIOC_QBUF, &b);
        if (!bad) {
            *time_ns = monotonic ? t : now;
            return 0;
        }
        if (now > give_up) return -1;
    }
}
