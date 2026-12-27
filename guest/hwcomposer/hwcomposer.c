/* hwcomposer.droidbox: one display, whose frames go to droidbox's window on the host.
 *
 * SurfaceFlinger composes everything with the GPU; the finished picture's shared memory is handed over. */
#define LOG_TAG "hwcomposer.droidbox"
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <hardware/gralloc.h>
#include <hardware/hardware.h>
#include <hardware/hwcomposer2.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <system/graphics.h>
#include <time.h>
#include <unistd.h>

#include "droidbox_buffer.h"
#include "droidbox_display.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

#define DISPLAY 1
#define CONFIG 1
#define MAX_LAYERS 256
#define HOST_DIR "/dev/droidbox/"

struct layer {
    int used;
    int32_t requested; /* composition type */
    int changed;
};

struct composer {
    hwc2_device_t base;
    pthread_mutex_t lock;
    pthread_cond_t vsync_changed;
    struct layer layers[MAX_LAYERS];
    int width, height, dpi;
    int64_t period;
    int vsync_on;
    HWC2_PFN_VSYNC vsync;
    hwc2_callback_data_t vsync_data;
    buffer_handle_t target;
    int target_fence;
    /* only used by the thread that presents */
    int sock;
    int64_t retry_at;
    uint32_t sequence;
    _Atomic uint64_t shown, dropped;
};

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static int property_int(const char *name, int fallback) {
    char v[PROP_VALUE_MAX];
    int n = __system_property_get(name, v) > 0 ? atoi(v) : 0;
    return n > 0 ? n : fallback;
}

static struct composer *self(hwc2_device_t *d) { return (struct composer *)d; }

static struct layer *find_layer(struct composer *c, hwc2_layer_t id) {
    return id >= 1 && id <= MAX_LAYERS && c->layers[id - 1].used ? &c->layers[id - 1] : NULL;
}

#define CHECK_DISPLAY(d) do { if ((d) != DISPLAY) return HWC2_ERROR_BAD_DISPLAY; } while (0)

/* --- the host's window --------------------------------------------------------------------- */

static void host_connect(struct composer *c) {
    if (c->sock >= 0 || now_ns() < c->retry_at) return;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = HOST_DIR DBX_DISPLAY_SOCKET};
    if (s >= 0 && connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
        c->sock = s;
        ALOGI("connected to the window");
        return;
    }
    if (s >= 0) close(s);
    c->retry_at = now_ns() + 500000000; /* the window may be closed; Android goes on without it */
}

static void host_disconnect(struct composer *c) {
    close(c->sock);
    c->sock = -1;
    ALOGI("the window is gone");
}

static void host_show(struct composer *c, const struct dbx_buffer *b) {
    host_connect(c);
    if (c->sock < 0) {
        c->dropped++;
        return;
    }
    struct dbx_frame f = {
        .magic = DBX_DISPLAY_MAGIC, .sequence = ++c->sequence,
        .width = b->width, .height = b->height, .byte_stride = b->byte_stride,
        .format = b->real_format, .size = b->size,
    };
    struct iovec io = {&f, sizeof(f)};
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    memset(&u, 0, sizeof(u));
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &b->fd, sizeof(int));
    if (TEMP_FAILURE_RETRY(sendmsg(c->sock, &m, MSG_NOSIGNAL)) != (ssize_t)sizeof(f)) {
        host_disconnect(c);
        return;
    }
    /* The buffer is ours again when the host has read it. */
    int64_t deadline = now_ns() + 1000000000;
    for (;;) {
        int left = (int)((deadline - now_ns()) / 1000000);
        struct pollfd p = {.fd = c->sock, .events = POLLIN};
        struct dbx_frame_done done;
        if (left <= 0 || TEMP_FAILURE_RETRY(poll(&p, 1, left)) <= 0 ||
            TEMP_FAILURE_RETRY(recv(c->sock, &done, sizeof(done), 0)) != (ssize_t)sizeof(done)) {
            host_disconnect(c);
            return;
        }
        if (done.sequence == f.sequence) break;
    }
    c->shown++;
}

/* --- vsync --------------------------------------------------------------------------------- */

static void *vsync_thread(void *arg) {
    struct composer *c = arg;
    int64_t next = now_ns();
    for (;;) {
        pthread_mutex_lock(&c->lock);
        while (!c->vsync_on || !c->vsync) pthread_cond_wait(&c->vsync_changed, &c->lock);
        pthread_mutex_unlock(&c->lock);
        int64_t now = now_ns();
        next += ((now - next) / c->period + 1) * c->period; /* always on the same grid */
        struct timespec t = {next / 1000000000, next % 1000000000};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
        pthread_mutex_lock(&c->lock);
        HWC2_PFN_VSYNC f = c->vsync_on ? c->vsync : NULL;
        hwc2_callback_data_t data = c->vsync_data;
        pthread_mutex_unlock(&c->lock);
        if (f) f(data, DISPLAY, next);
    }
    return NULL;
}

/* --- HWC2 functions ------------------------------------------------------------------------ */

static int32_t register_callback(hwc2_device_t *d, int32_t what, hwc2_callback_data_t data,
                                 hwc2_function_pointer_t f) {
    struct composer *c = self(d);
    if (what == HWC2_CALLBACK_VSYNC) {
        pthread_mutex_lock(&c->lock);
        c->vsync = (HWC2_PFN_VSYNC)f;
        c->vsync_data = data;
        pthread_cond_signal(&c->vsync_changed);
        pthread_mutex_unlock(&c->lock);
    } else if (what == HWC2_CALLBACK_HOTPLUG && f) {
        ((HWC2_PFN_HOTPLUG)f)(data, DISPLAY, HWC2_CONNECTION_CONNECTED);
    }
    return HWC2_ERROR_NONE;
}

static int32_t set_vsync(hwc2_device_t *d, hwc2_display_t id, int32_t on) {
    CHECK_DISPLAY(id);
    if (on != HWC2_VSYNC_ENABLE && on != HWC2_VSYNC_DISABLE) return HWC2_ERROR_BAD_PARAMETER;
    struct composer *c = self(d);
    pthread_mutex_lock(&c->lock);
    c->vsync_on = on == HWC2_VSYNC_ENABLE;
    pthread_cond_signal(&c->vsync_changed);
    pthread_mutex_unlock(&c->lock);
    return HWC2_ERROR_NONE;
}

static int32_t create_layer(hwc2_device_t *d, hwc2_display_t id, hwc2_layer_t *out) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    int32_t r = HWC2_ERROR_NO_RESOURCES;
    pthread_mutex_lock(&c->lock);
    for (int i = 0; i < MAX_LAYERS; i++) {
        if (c->layers[i].used) continue;
        c->layers[i] = (struct layer){.used = 1, .requested = HWC2_COMPOSITION_CLIENT};
        *out = i + 1;
        r = HWC2_ERROR_NONE;
        break;
    }
    pthread_mutex_unlock(&c->lock);
    return r;
}

static int32_t destroy_layer(hwc2_device_t *d, hwc2_display_t id, hwc2_layer_t layer) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    pthread_mutex_lock(&c->lock);
    struct layer *l = find_layer(c, layer);
    if (l) l->used = 0;
    pthread_mutex_unlock(&c->lock);
    return l ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_LAYER;
}

static int32_t set_composition(hwc2_device_t *d, hwc2_display_t id, hwc2_layer_t layer, int32_t type) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    pthread_mutex_lock(&c->lock);
    struct layer *l = find_layer(c, layer);
    if (l) {
        l->requested = type;
        l->changed = type != HWC2_COMPOSITION_CLIENT;
    }
    pthread_mutex_unlock(&c->lock);
    return l ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_LAYER;
}

static int32_t validate(hwc2_device_t *d, hwc2_display_t id, uint32_t *types, uint32_t *requests) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    *types = *requests = 0;
    pthread_mutex_lock(&c->lock);
    for (int i = 0; i < MAX_LAYERS; i++) *types += c->layers[i].used && c->layers[i].changed;
    pthread_mutex_unlock(&c->lock);
    return *types ? HWC2_ERROR_HAS_CHANGES : HWC2_ERROR_NONE;
}

static int32_t changed_types(hwc2_device_t *d, hwc2_display_t id, uint32_t *n, hwc2_layer_t *layers,
                             int32_t *types) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    uint32_t found = 0;
    pthread_mutex_lock(&c->lock);
    for (int i = 0; i < MAX_LAYERS; i++) {
        if (!c->layers[i].used || !c->layers[i].changed) continue;
        if (layers && types && found < *n) {
            layers[found] = i + 1;
            types[found] = HWC2_COMPOSITION_CLIENT;
        }
        found++;
    }
    pthread_mutex_unlock(&c->lock);
    *n = found;
    return HWC2_ERROR_NONE;
}

static int32_t accept_changes(hwc2_device_t *d, hwc2_display_t id) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    pthread_mutex_lock(&c->lock);
    for (int i = 0; i < MAX_LAYERS; i++) c->layers[i].changed = 0;
    pthread_mutex_unlock(&c->lock);
    return HWC2_ERROR_NONE;
}

static int32_t set_target(hwc2_device_t *d, hwc2_display_t id, buffer_handle_t target, int32_t fence,
                          int32_t dataspace, hwc_region_t damage) {
    CHECK_DISPLAY(id);
    (void)dataspace; (void)damage;
    struct composer *c = self(d);
    if (c->target_fence >= 0) close(c->target_fence);
    c->target = target;
    c->target_fence = fence;
    return HWC2_ERROR_NONE;
}

static int32_t present(hwc2_device_t *d, hwc2_display_t id, int32_t *fence) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    if (c->target_fence >= 0) {
        struct pollfd p = {.fd = c->target_fence, .events = POLLIN};
        if (TEMP_FAILURE_RETRY(poll(&p, 1, 3000)) == 0) ALOGE("the picture was not finished in 3 s");
        close(c->target_fence);
        c->target_fence = -1;
    }
    const struct dbx_buffer *b = dbx_buffer_get(c->target);
    if (b) {
        /* Locking brings the GPU's picture into the shared memory that the window reads. */
        static const gralloc_module_t *gralloc;
        if (!gralloc) {
            void *lib = dlopen("/vendor/lib64/hw/gralloc.droidbox.so", RTLD_NOW);
            gralloc = lib ? dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR) : NULL;
        }
        void *pixels;
        if (!dbx_buffer_vram_size(b)) {
            host_show(c, b);
        } else if (gralloc && !gralloc->lock(gralloc, c->target, GRALLOC_USAGE_SW_READ_OFTEN, 0, 0, b->width,
                                             b->height, &pixels)) {
            host_show(c, b);
            gralloc->unlock(gralloc, c->target);
        } else {
            c->dropped++;
        }
    }
    *fence = -1; /* already done with the buffer */
    return HWC2_ERROR_NONE;
}

static int32_t release_fences(hwc2_device_t *d, hwc2_display_t id, uint32_t *n, hwc2_layer_t *l, int32_t *f) {
    (void)d; (void)l; (void)f;
    CHECK_DISPLAY(id);
    *n = 0;
    return HWC2_ERROR_NONE;
}

static int32_t display_requests(hwc2_device_t *d, hwc2_display_t id, int32_t *display, uint32_t *n,
                                hwc2_layer_t *l, int32_t *r) {
    (void)d; (void)l; (void)r;
    CHECK_DISPLAY(id);
    *display = 0;
    *n = 0;
    return HWC2_ERROR_NONE;
}

static int32_t attribute(hwc2_device_t *d, hwc2_display_t id, hwc2_config_t config, int32_t what, int32_t *out) {
    CHECK_DISPLAY(id);
    struct composer *c = self(d);
    if (config != CONFIG) return HWC2_ERROR_BAD_CONFIG;
    switch (what) {
    case HWC2_ATTRIBUTE_WIDTH: *out = c->width; break;
    case HWC2_ATTRIBUTE_HEIGHT: *out = c->height; break;
    case HWC2_ATTRIBUTE_VSYNC_PERIOD: *out = (int32_t)c->period; break;
    case HWC2_ATTRIBUTE_DPI_X:
    case HWC2_ATTRIBUTE_DPI_Y: *out = c->dpi * 1000; break;
    default: *out = -1; return HWC2_ERROR_BAD_PARAMETER;
    }
    return HWC2_ERROR_NONE;
}

static int32_t configs(hwc2_device_t *d, hwc2_display_t id, uint32_t *n, hwc2_config_t *out) {
    (void)d;
    CHECK_DISPLAY(id);
    if (out && *n) out[0] = CONFIG;
    *n = 1;
    return HWC2_ERROR_NONE;
}

static int32_t active_config(hwc2_device_t *d, hwc2_display_t id, hwc2_config_t *out) {
    (void)d;
    CHECK_DISPLAY(id);
    *out = CONFIG;
    return HWC2_ERROR_NONE;
}

static int32_t set_config(hwc2_device_t *d, hwc2_display_t id, hwc2_config_t config) {
    (void)d;
    CHECK_DISPLAY(id);
    return config == CONFIG ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_CONFIG;
}

static int32_t display_name(hwc2_device_t *d, hwc2_display_t id, uint32_t *size, char *out) {
    (void)d;
    CHECK_DISPLAY(id);
    static const char name[] = "droidbox";
    if (out) memcpy(out, name, *size < sizeof(name) - 1 ? *size : sizeof(name) - 1);
    *size = sizeof(name) - 1;
    return HWC2_ERROR_NONE;
}

static int32_t display_type(hwc2_device_t *d, hwc2_display_t id, int32_t *out) {
    (void)d;
    CHECK_DISPLAY(id);
    *out = HWC2_DISPLAY_TYPE_PHYSICAL;
    return HWC2_ERROR_NONE;
}

static int32_t doze_support(hwc2_device_t *d, hwc2_display_t id, int32_t *out) {
    (void)d;
    CHECK_DISPLAY(id);
    *out = 0;
    return HWC2_ERROR_NONE;
}

static int32_t color_modes(hwc2_device_t *d, hwc2_display_t id, uint32_t *n, int32_t *out) {
    (void)d;
    CHECK_DISPLAY(id);
    if (out && *n) out[0] = HAL_COLOR_MODE_NATIVE;
    *n = 1;
    return HWC2_ERROR_NONE;
}

static int32_t hdr(hwc2_device_t *d, hwc2_display_t id, uint32_t *n, int32_t *types, float *a, float *b, float *m) {
    (void)d; (void)types;
    CHECK_DISPLAY(id);
    *n = 0;
    *a = *b = *m = 0;
    return HWC2_ERROR_NONE;
}

static int32_t target_support(hwc2_device_t *d, hwc2_display_t id, uint32_t w, uint32_t h, int32_t format,
                              int32_t dataspace) {
    (void)d; (void)w; (void)h; (void)dataspace;
    CHECK_DISPLAY(id);
    return format == HAL_PIXEL_FORMAT_RGBA_8888 || format == HAL_PIXEL_FORMAT_RGBX_8888
               ? HWC2_ERROR_NONE : HWC2_ERROR_UNSUPPORTED;
}

static int32_t set_power(hwc2_device_t *d, hwc2_display_t id, int32_t mode) {
    (void)d;
    CHECK_DISPLAY(id);
    return mode == HWC2_POWER_MODE_ON || mode == HWC2_POWER_MODE_OFF ? HWC2_ERROR_NONE : HWC2_ERROR_UNSUPPORTED;
}

static int32_t set_color_mode(hwc2_device_t *d, hwc2_display_t id, int32_t mode) {
    (void)d;
    CHECK_DISPLAY(id);
    return mode == HAL_COLOR_MODE_NATIVE ? HWC2_ERROR_NONE : HWC2_ERROR_UNSUPPORTED;
}

static int32_t set_color_transform(hwc2_device_t *d, hwc2_display_t id, const float *m, int32_t hint) {
    (void)d; (void)m; (void)hint;
    CHECK_DISPLAY(id);
    return HWC2_ERROR_NONE; /* composed by SurfaceFlinger, which applies it */
}

static void dump(hwc2_device_t *d, uint32_t *size, char *out) {
    struct composer *c = self(d);
    char text[160];
    int n = snprintf(text, sizeof(text), "droidbox %dx%d, window %s, %llu frames shown, %llu without a window\n",
                     c->width, c->height, c->sock >= 0 ? "connected" : "absent",
                     (unsigned long long)c->shown, (unsigned long long)c->dropped);
    if (out) memcpy(out, text, *size < (uint32_t)n ? *size : (uint32_t)n);
    *size = (uint32_t)n;
}

static uint32_t max_virtual(hwc2_device_t *d) { (void)d; return 0; }
static int32_t create_virtual(hwc2_device_t *d, uint32_t w, uint32_t h, int32_t *f, hwc2_display_t *out) {
    (void)d; (void)w; (void)h; (void)f; (void)out;
    return HWC2_ERROR_NO_RESOURCES;
}
static int32_t destroy_virtual(hwc2_device_t *d, hwc2_display_t id) { (void)d; (void)id; return HWC2_ERROR_BAD_DISPLAY; }

/* A layer's state is SurfaceFlinger's business here. Each has its own type: arguments differ in kind. */
static int32_t layer_i32(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, int32_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_u32(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, uint32_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_alpha(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, float v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_color(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, hwc_color_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_rect(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, hwc_rect_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_frect(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, hwc_frect_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_region(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, hwc_region_t v) {
    (void)d; (void)p; (void)l; (void)v; return HWC2_ERROR_NONE; }
static int32_t layer_cursor(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, int32_t x, int32_t y) {
    (void)d; (void)p; (void)l; (void)x; (void)y; return HWC2_ERROR_NONE; }
static int32_t layer_buffer(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, buffer_handle_t b, int32_t fence) {
    (void)d; (void)p; (void)l; (void)b;
    if (fence >= 0) close(fence);
    return HWC2_ERROR_NONE;
}
static int32_t layer_sideband(hwc2_device_t *d, hwc2_display_t p, hwc2_layer_t l, const native_handle_t *s) {
    (void)d; (void)p; (void)l; (void)s; return HWC2_ERROR_UNSUPPORTED; }
static int32_t output_buffer(hwc2_device_t *d, hwc2_display_t p, buffer_handle_t b, int32_t fence) {
    (void)d; (void)p; (void)b;
    if (fence >= 0) close(fence);
    return HWC2_ERROR_UNSUPPORTED;
}

static hwc2_function_pointer_t get_function(hwc2_device_t *d, int32_t which) {
    (void)d;
#define F(name, type, f) case HWC2_FUNCTION_##name: { HWC2_PFN_##type p = f; return (hwc2_function_pointer_t)p; }
    switch (which) {
    F(ACCEPT_DISPLAY_CHANGES, ACCEPT_DISPLAY_CHANGES, accept_changes)
    F(CREATE_LAYER, CREATE_LAYER, create_layer)
    F(CREATE_VIRTUAL_DISPLAY, CREATE_VIRTUAL_DISPLAY, create_virtual)
    F(DESTROY_LAYER, DESTROY_LAYER, destroy_layer)
    F(DESTROY_VIRTUAL_DISPLAY, DESTROY_VIRTUAL_DISPLAY, destroy_virtual)
    F(DUMP, DUMP, dump)
    F(GET_ACTIVE_CONFIG, GET_ACTIVE_CONFIG, active_config)
    F(GET_CHANGED_COMPOSITION_TYPES, GET_CHANGED_COMPOSITION_TYPES, changed_types)
    F(GET_CLIENT_TARGET_SUPPORT, GET_CLIENT_TARGET_SUPPORT, target_support)
    F(GET_COLOR_MODES, GET_COLOR_MODES, color_modes)
    F(GET_DISPLAY_ATTRIBUTE, GET_DISPLAY_ATTRIBUTE, attribute)
    F(GET_DISPLAY_CONFIGS, GET_DISPLAY_CONFIGS, configs)
    F(GET_DISPLAY_NAME, GET_DISPLAY_NAME, display_name)
    F(GET_DISPLAY_REQUESTS, GET_DISPLAY_REQUESTS, display_requests)
    F(GET_DISPLAY_TYPE, GET_DISPLAY_TYPE, display_type)
    F(GET_DOZE_SUPPORT, GET_DOZE_SUPPORT, doze_support)
    F(GET_HDR_CAPABILITIES, GET_HDR_CAPABILITIES, hdr)
    F(GET_MAX_VIRTUAL_DISPLAY_COUNT, GET_MAX_VIRTUAL_DISPLAY_COUNT, max_virtual)
    F(GET_RELEASE_FENCES, GET_RELEASE_FENCES, release_fences)
    F(PRESENT_DISPLAY, PRESENT_DISPLAY, present)
    F(REGISTER_CALLBACK, REGISTER_CALLBACK, register_callback)
    F(SET_ACTIVE_CONFIG, SET_ACTIVE_CONFIG, set_config)
    F(SET_CLIENT_TARGET, SET_CLIENT_TARGET, set_target)
    F(SET_COLOR_MODE, SET_COLOR_MODE, set_color_mode)
    F(SET_COLOR_TRANSFORM, SET_COLOR_TRANSFORM, set_color_transform)
    F(SET_CURSOR_POSITION, SET_CURSOR_POSITION, layer_cursor)
    F(SET_LAYER_BLEND_MODE, SET_LAYER_BLEND_MODE, layer_i32)
    F(SET_LAYER_BUFFER, SET_LAYER_BUFFER, layer_buffer)
    F(SET_LAYER_COLOR, SET_LAYER_COLOR, layer_color)
    F(SET_LAYER_COMPOSITION_TYPE, SET_LAYER_COMPOSITION_TYPE, set_composition)
    F(SET_LAYER_DATASPACE, SET_LAYER_DATASPACE, layer_i32)
    F(SET_LAYER_DISPLAY_FRAME, SET_LAYER_DISPLAY_FRAME, layer_rect)
    F(SET_LAYER_PLANE_ALPHA, SET_LAYER_PLANE_ALPHA, layer_alpha)
    F(SET_LAYER_SIDEBAND_STREAM, SET_LAYER_SIDEBAND_STREAM, layer_sideband)
    F(SET_LAYER_SOURCE_CROP, SET_LAYER_SOURCE_CROP, layer_frect)
    F(SET_LAYER_SURFACE_DAMAGE, SET_LAYER_SURFACE_DAMAGE, layer_region)
    F(SET_LAYER_TRANSFORM, SET_LAYER_TRANSFORM, layer_i32)
    F(SET_LAYER_VISIBLE_REGION, SET_LAYER_VISIBLE_REGION, layer_region)
    F(SET_LAYER_Z_ORDER, SET_LAYER_Z_ORDER, layer_u32)
    F(SET_OUTPUT_BUFFER, SET_OUTPUT_BUFFER, output_buffer)
    F(SET_POWER_MODE, SET_POWER_MODE, set_power)
    F(SET_VSYNC_ENABLED, SET_VSYNC_ENABLED, set_vsync)
    F(VALIDATE_DISPLAY, VALIDATE_DISPLAY, validate)
    default: return NULL;
    }
#undef F
}

static void capabilities(hwc2_device_t *d, uint32_t *n, int32_t *out) {
    (void)d; (void)out;
    *n = 0;
}

static int hwc_close(hw_device_t *d) { (void)d; return 0; /* lives as long as the service */ }

static int hwc_open(const hw_module_t *m, const char *name, hw_device_t **out) {
    if (strcmp(name, HWC_HARDWARE_COMPOSER)) return -EINVAL;
    static struct composer c;
    c.base.common.tag = HARDWARE_DEVICE_TAG;
    c.base.common.version = HWC_DEVICE_API_VERSION_2_0;
    c.base.common.module = (hw_module_t *)m;
    c.base.common.close = hwc_close;
    c.base.getCapabilities = capabilities;
    c.base.getFunction = get_function;
    pthread_mutex_init(&c.lock, NULL);
    pthread_cond_init(&c.vsync_changed, NULL);
    c.width = property_int("ro.boot.redroid_width", 1280);
    c.height = property_int("ro.boot.redroid_height", 720);
    c.dpi = property_int("ro.boot.redroid_dpi", 160);
    c.period = 1000000000LL / property_int("ro.boot.droidbox_fps", 60);
    c.sock = c.target_fence = -1;
    pthread_t t;
    if (pthread_create(&t, NULL, vsync_thread, &c)) return -ENOMEM;
    pthread_detach(t);
    *out = &c.base.common;
    return 0;
}

static hw_module_methods_t g_methods = {.open = hwc_open};

__attribute__((visibility("default"))) hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = HWC_MODULE_API_VERSION_0_1,
    .id = HWC_HARDWARE_MODULE_ID,
    .name = "droidbox composer",
    .author = "droidbox",
    .methods = &g_methods,
};
