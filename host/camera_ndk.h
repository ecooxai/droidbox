/* The cameras of an Android phone through camera2. Part of droidbox-camera.c. */
#pragma once
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImageReader.h>

#define IMAGES 4

struct camera {
    ACameraDevice *device;
    ACameraCaptureSession *session;
    ACaptureSessionOutputContainer *outputs;
    ACaptureSessionOutput *output;
    ACameraOutputTarget *target;
    ACaptureRequest *request;
    AImageReader *reader;
    pthread_mutex_t lock;
    pthread_cond_t change;
    int waiting, gone, ready; /* `ready`: lock and change exist */
    struct picture now, scaled, thumb;
    tjhandle tj;
};

#define CAMERA_NONE {0}

static ACameraManager *manager(void) {
    static ACameraManager *m;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!m) m = ACameraManager_create();
    pthread_mutex_unlock(&lock);
    return m;
}

static int larger_first(const void *a, const void *b) {
    const struct dbx_camera_mode *x = a, *y = b;
    uint32_t p = x->width * x->height, q = y->width * y->height;
    return p < q ? 1 : p > q ? -1 : (int)y->width - (int)x->width;
}

static int usual(const struct dbx_camera_mode *m) {
    static const uint32_t size[][2] = {{3840, 2160}, {1920, 1080}, {1600, 1200}, {1280, 960}, {1280, 720},
                                       {800, 600}, {640, 480}, {640, 360}, {352, 288}, {320, 240}, {176, 144}};
    for (size_t i = 0; i < sizeof(size) / sizeof(size[0]); i++)
        if (m->width == size[i][0] && m->height == size[i][1]) return 1;
    return 0;
}

static int read_modes(const ACameraMetadata *c, struct dbx_camera_mode *m, int max) {
    ACameraMetadata_const_entry sizes, times;
    int n = 0;
    if (ACameraMetadata_getConstEntry(c, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &sizes) ||
        ACameraMetadata_getConstEntry(c, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &times))
        return 0;
    for (uint32_t i = 0; i + 3 < sizes.count && n < max; i += 4) {
        const int32_t *s = sizes.data.i32 + i;
        if (s[0] != AIMAGE_FORMAT_YUV_420_888 || s[3] || s[1] > MAX_SIDE || s[2] > MAX_SIDE || s[1] & 1 || s[2] & 1) continue;
        uint32_t fps = 30;
        for (uint32_t j = 0; j + 3 < times.count; j += 4) {
            const int64_t *t = times.data.i64 + j;
            if (t[0] == s[0] && t[1] == s[1] && t[2] == s[2] && t[3] > 0) fps = (1000000000 + t[3] / 2) / t[3];
        }
        m[n++] = (struct dbx_camera_mode){s[1], s[2], fps < 1 ? 1 : fps > 60 ? 60 : fps};
    }
    qsort(m, n, sizeof(m[0]), larger_first);
    /* There may be more than the guest has room for: the unusual ones go, the smallest first. */
    for (int i = n - 1; i > 0 && n > DBX_CAMERA_MODES; i--)
        if (!usual(&m[i])) memmove(&m[i], &m[i + 1], (--n - i) * sizeof(m[0]));
    return n < DBX_CAMERA_MODES ? n : DBX_CAMERA_MODES;
}

static void list_cameras(struct dbx_camera_list *l) {
    ACameraIdList *ids = NULL;
    memset(l, 0, sizeof(*l));
    if (ACameraManager_getCameraIdList(manager(), &ids) || !ids) return;
    for (int i = 0; i < ids->numCameras && l->count < DBX_CAMERA_MAX; i++) {
        ACameraMetadata *c = NULL;
        ACameraMetadata_const_entry e;
        struct dbx_camera_mode m[256];
        if (ACameraManager_getCameraCharacteristics(manager(), ids->cameraIds[i], &c)) continue;
        int n = read_modes(c, m, 256);
        if (n) {
            struct dbx_camera_info *o = &l->camera[l->count++];
            o->id = i;
            o->modes = n;
            memcpy(o->mode, m, n * sizeof(m[0]));
            if (!ACameraMetadata_getConstEntry(c, ACAMERA_SENSOR_ORIENTATION, &e)) o->orientation = e.data.i32[0];
            if (!ACameraMetadata_getConstEntry(c, ACAMERA_LENS_FACING, &e))
                o->facing = e.data.u8[0] == ACAMERA_LENS_FACING_FRONT ? DBX_CAMERA_FRONT : DBX_CAMERA_BACK;
        }
        ACameraMetadata_free(c);
    }
    ACameraManager_deleteCameraIdList(ids);
}

static void serve_list(int s) {
    struct dbx_camera_list now;
    list_cameras(&now); /* a phone's own cameras stay */
    char c;
    if (send(s, &now, sizeof(now), MSG_NOSIGNAL) == (ssize_t)sizeof(now)) recv(s, &c, 1, 0);
}

static void on_image(void *arg, AImageReader *r) {
    struct camera *c = arg;
    (void)r;
    pthread_mutex_lock(&c->lock);
    c->waiting = 1;
    pthread_cond_signal(&c->change);
    pthread_mutex_unlock(&c->lock);
}
static void on_gone(void *arg, ACameraDevice *d) {
    struct camera *c = arg;
    (void)d;
    pthread_mutex_lock(&c->lock);
    c->gone = 1;
    pthread_cond_signal(&c->change);
    pthread_mutex_unlock(&c->lock);
}
static void on_error(void *arg, ACameraDevice *d, int error) { LOG("error %d\n", error); on_gone(arg, d); }
static void on_session(void *arg, ACameraCaptureSession *s) { (void)arg; (void)s; }

static void camera_close(struct camera *c) {
    if (c->session) {
        ACameraCaptureSession_stopRepeating(c->session);
        ACameraCaptureSession_close(c->session);
    }
    if (c->device) ACameraDevice_close(c->device);
    if (c->request) ACaptureRequest_free(c->request);
    if (c->target) ACameraOutputTarget_free(c->target);
    if (c->outputs) ACaptureSessionOutputContainer_free(c->outputs);
    if (c->output) ACaptureSessionOutput_free(c->output);
    if (c->reader) AImageReader_delete(c->reader);
    if (c->ready) {
        pthread_mutex_destroy(&c->lock);
        pthread_cond_destroy(&c->change);
    }
    if (c->tj) tjDestroy(c->tj);
    free(c->now.memory), free(c->scaled.memory), free(c->thumb.memory);
}

/* The smallest that covers what is wanted at 30 pictures a second, or else the nearest to it. */
static int better(const struct dbx_camera_mode *a, const struct dbx_camera_mode *b, uint32_t w, uint32_t h) {
    int ca = a->width >= w && a->height >= h, cb = b->width >= w && b->height >= h;
    if (ca != cb) return ca;
    int fa = a->fps < 30 ? a->fps : 30, fb = b->fps < 30 ? b->fps : 30;
    if (fa != fb) return fa > fb;
    uint64_t pa = (uint64_t)a->width * a->height, pb = (uint64_t)b->width * b->height;
    return ca ? pa < pb : pa > pb;
}

static int camera_open(struct camera *c, uint32_t id, uint32_t w, uint32_t h) {
    struct dbx_camera_list l;
    const struct dbx_camera_info *info = NULL;
    list_cameras(&l);
    for (uint32_t i = 0; i < l.count; i++)
        if (l.camera[i].id == id) info = &l.camera[i];
    if (!info) return -1;
    const struct dbx_camera_mode *m = info->mode;
    for (uint32_t i = 1; i < info->modes; i++)
        if (better(&info->mode[i], m, w, h)) m = &info->mode[i];

    pthread_condattr_t clock;
    pthread_condattr_init(&clock);
    pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
    pthread_mutex_init(&c->lock, NULL);
    pthread_cond_init(&c->change, &clock);
    pthread_condattr_destroy(&clock);
    c->ready = 1;
    c->now.kind = g_jpeg; /* what camera2 gives for this format */

    ACameraDevice_StateCallbacks device = {.context = c, .onDisconnected = on_gone, .onError = on_error};
    ACameraCaptureSession_stateCallbacks session = {.context = c, .onClosed = on_session, .onReady = on_session, .onActive = on_session};
    AImageReader_ImageListener listener = {.context = c, .onImageAvailable = on_image};
    ACameraIdList *ids = NULL;
    ANativeWindow *window = NULL;
    camera_status_t r = ACameraManager_getCameraIdList(manager(), &ids);
    if (!r && (int)id < ids->numCameras) r = ACameraManager_openCamera(manager(), ids->cameraIds[id], &device, &c->device);
    if (ids) ACameraManager_deleteCameraIdList(ids);
    if (r || !c->device) {
        LOG("camera %u does not open: %d\n", id, r); /* the app may not have the permission */
        return -1;
    }
    if (AImageReader_new(m->width, m->height, AIMAGE_FORMAT_YUV_420_888, IMAGES, &c->reader) ||
        AImageReader_setImageListener(c->reader, &listener) || AImageReader_getWindow(c->reader, &window) ||
        ACaptureSessionOutputContainer_create(&c->outputs) || ACaptureSessionOutput_create(window, &c->output) ||
        ACaptureSessionOutputContainer_add(c->outputs, c->output) || ACameraOutputTarget_create(window, &c->target) ||
        ACameraDevice_createCaptureRequest(c->device, TEMPLATE_PREVIEW, &c->request) ||
        ACaptureRequest_addTarget(c->request, c->target) ||
        ACameraDevice_createCaptureSession(c->device, c->outputs, &session, &c->session) ||
        ACameraCaptureSession_setRepeatingRequest(c->session, NULL, 1, &c->request, NULL)) {
        LOG("camera %u does not start\n", id);
        return -1;
    }
    c->tj = tjInitCompress();
    LOG("camera %u: %ux%u at %u fps for %ux%u\n", id, m->width, m->height, m->fps, w, h);
    return c->tj ? 0 : -1;
}

static int unpack(struct camera *c, AImage *i) {
    uint8_t *at[3];
    int32_t line[3], step, w, h, size;
    if (AImage_getWidth(i, &w) || AImage_getHeight(i, &h) || w > MAX_SIDE || h > MAX_SIDE) return -1;
    for (int p = 0; p < 3; p++)
        if (AImage_getPlaneData(i, p, &at[p], &size) || AImage_getPlaneRowStride(i, p, &line[p])) return -1;
    if (AImage_getPlanePixelStride(i, 1, &step) || shape(&c->now, w, h)) return -1;
    struct picture *o = &c->now;
    return Android420ToI420(at[0], line[0], at[1], line[1], at[2], line[2], step, o->plane[0], o->stride[0],
                            o->plane[1], o->stride[1], o->plane[2], o->stride[2], w, h);
}

/* Waits for the camera's next picture. If the guest was slow, only the latest one counts. */
static int capture(struct camera *c, int64_t *time_ns) {
    int64_t end = now_ns() + FRAME_TIMEOUT_MS * 1000000LL;
    struct timespec t = {end / 1000000000, end % 1000000000};
    for (;;) {
        pthread_mutex_lock(&c->lock);
        int late = 0;
        while (!c->waiting && !c->gone && !late) late = pthread_cond_timedwait(&c->change, &c->lock, &t);
        int fine = c->waiting && !c->gone;
        c->waiting = 0;
        pthread_mutex_unlock(&c->lock);
        if (!fine) {
            LOG("no picture from the camera\n");
            return -1;
        }
        AImage *i = NULL;
        if (AImageReader_acquireLatestImage(c->reader, &i) || !i) continue;
        int r = unpack(c, i);
        AImage_delete(i);
        *time_ns = now_ns();
        return r;
    }
}
