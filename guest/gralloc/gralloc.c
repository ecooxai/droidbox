/* gralloc.droidbox: graphics buffers in memfd shared memory (gralloc 0.3 module). */
#define LOG_TAG "gralloc.droidbox"
#define _GNU_SOURCE
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <hardware/gralloc.h>
#include <hardware/hardware.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <system/graphics.h>
#include <unistd.h>

#include "droidbox_buffer.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALIGN(v, a) (((v) + (a) - 1) & ~((int64_t)(a) - 1))
#define MAX_DIM 16384
#define AHB_FORMAT_R8 0x38 /* AHARDWAREBUFFER_FORMAT_R8_UNORM */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

struct layout {
    int real_format;
    int stride, byte_stride;
    int64_t size;
};

static int bytes_per_pixel(int format) {
    switch (format) {
    case HAL_PIXEL_FORMAT_RGBA_FP16: return 8;
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
    case HAL_PIXEL_FORMAT_BGRA_8888:
    case HAL_PIXEL_FORMAT_RGBA_1010102: return 4;
    case HAL_PIXEL_FORMAT_RGB_888: return 3;
    case HAL_PIXEL_FORMAT_RGB_565:
    case HAL_PIXEL_FORMAT_YCBCR_422_I:
    case HAL_PIXEL_FORMAT_Y16:
    case HAL_PIXEL_FORMAT_RAW16: return 2;
    case HAL_PIXEL_FORMAT_Y8:
    case AHB_FORMAT_R8: return 1;
    default: return 0;
    }
}

static int is_yuv420(int format) {
    return format == HAL_PIXEL_FORMAT_YV12 || format == HAL_PIXEL_FORMAT_YCRCB_420_SP;
}

static int compute_layout(int w, int h, int format, int usage, struct layout *l) {
    if (w <= 0 || h <= 0) return -EINVAL;
    if (format == HAL_PIXEL_FORMAT_BLOB) {
        l->real_format = format;
        l->stride = l->byte_stride = w;
        l->size = ALIGN((int64_t)w * h, 4096);
        return l->size > INT32_MAX ? -EINVAL : 0;
    }
    if (w > MAX_DIM || h > MAX_DIM) return -EINVAL;
    if (format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED)
        format = usage & (GRALLOC_USAGE_HW_CAMERA_MASK | GRALLOC_USAGE_HW_VIDEO_ENCODER)
                     ? HAL_PIXEL_FORMAT_YCRCB_420_SP : HAL_PIXEL_FORMAT_RGBX_8888;
    /* The flexible format has one real layout here: planar, as the software codecs write it. */
    if (format == HAL_PIXEL_FORMAT_YCBCR_420_888) format = HAL_PIXEL_FORMAT_YV12;
    l->real_format = format;

    if (is_yuv420(format)) {
        int chroma_height = (h + 1) / 2;
        l->stride = l->byte_stride = (int)ALIGN(w, 32);
        int64_t chroma = format == HAL_PIXEL_FORMAT_YV12
                             ? 2 * ALIGN(l->stride / 2, 16) * chroma_height
                             : (int64_t)l->stride * chroma_height;
        l->size = ALIGN((int64_t)l->stride * h + chroma, 4096);
        return 0;
    }
    int bpp = bytes_per_pixel(format);
    if (!bpp) return -EINVAL;
    l->stride = (int)ALIGN(w, bpp == 3 ? 64 : 64 / bpp);
    l->byte_stride = l->stride * bpp;
    l->size = ALIGN((int64_t)l->byte_stride * h, 4096);
    return l->size > INT32_MAX ? -EINVAL : 0;
}

/* The mapping belongs to the process; a handle that came over binder carries its sender's. */
static void *mapping(struct dbx_buffer *b) {
    pthread_mutex_lock(&g_lock);
    void *p;
    if (b->owner == getpid()) {
        p = (void *)(((uint64_t)(uint32_t)b->map_hi << 32) | (uint32_t)b->map_lo);
    } else {
        p = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
        if (p == MAP_FAILED) {
            ALOGE("mmap of %d bytes failed: %s", b->size, strerror(errno));
            p = NULL;
        } else {
            b->owner = getpid();
            b->map_lo = (int)(uint32_t)(uint64_t)p;
            b->map_hi = (int)(uint32_t)((uint64_t)p >> 32);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return p;
}

static void unmap(struct dbx_buffer *b) {
    pthread_mutex_lock(&g_lock);
    if (b->owner == getpid()) {
        munmap((void *)(((uint64_t)(uint32_t)b->map_hi << 32) | (uint32_t)b->map_lo), b->size);
        b->owner = 0;
    }
    pthread_mutex_unlock(&g_lock);
}

static struct dbx_buffer *get(buffer_handle_t h) { return (struct dbx_buffer *)dbx_buffer_get(h); }

/* Checks what another process claims about a buffer before memory is touched through it. */
static int consistent(const struct dbx_buffer *b) {
    struct layout l;
    if (compute_layout(b->width, b->height, b->format, b->usage, &l)) return 0;
    return l.size == b->size && l.stride == b->stride && l.byte_stride == b->byte_stride &&
           l.real_format == b->real_format && lseek(b->fd, 0, SEEK_END) >= b->size;
}

static int gr_register(const gralloc_module_t *m, buffer_handle_t h) {
    (void)m;
    struct dbx_buffer *b = get(h);
    if (!b || !consistent(b)) return -EINVAL;
    b->owner = 0; /* whatever it says is the sender's */
    return 0;
}

static int gr_unregister(const gralloc_module_t *m, buffer_handle_t h) {
    (void)m;
    struct dbx_buffer *b = get(h);
    if (!b) return -EINVAL;
    unmap(b);
    return 0;
}

static int gr_lock(const gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t, int w,
                   int ht, void **vaddr) {
    (void)m; (void)usage; (void)l; (void)t; (void)w; (void)ht;
    struct dbx_buffer *b = get(h);
    if (!b) return -EINVAL;
    void *p = mapping(b);
    if (!p) return -ENOMEM;
    if (vaddr) *vaddr = p;
    return 0;
}

static int gr_unlock(const gralloc_module_t *m, buffer_handle_t h) {
    (void)m;
    return get(h) ? 0 : -EINVAL;
}

static int gr_lock_ycbcr(const gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t,
                         int w, int ht, struct android_ycbcr *out) {
    (void)m; (void)usage; (void)l; (void)t; (void)w; (void)ht;
    struct dbx_buffer *b = get(h);
    if (!b || !is_yuv420(b->real_format)) return -EINVAL;
    char *p = mapping(b);
    if (!p) return -ENOMEM;
    memset(out, 0, sizeof(*out));
    char *chroma = p + (size_t)b->byte_stride * b->height;
    out->y = p;
    out->ystride = b->byte_stride;
    if (b->real_format == HAL_PIXEL_FORMAT_YV12) {
        out->cstride = ALIGN(b->byte_stride / 2, 16);
        out->cr = chroma;
        out->cb = chroma + out->cstride * ((b->height + 1) / 2);
        out->chroma_step = 1;
    } else {
        out->cstride = b->byte_stride;
        out->cr = chroma;
        out->cb = chroma + 1;
        out->chroma_step = 2;
    }
    return 0;
}

static void wait_fence(int fd) {
    if (fd < 0) return;
    struct pollfd p = {.fd = fd, .events = POLLIN};
    if (TEMP_FAILURE_RETRY(poll(&p, 1, 3000)) == 0) ALOGE("a fence did not signal in 3 s");
    close(fd);
}

static int gr_lock_async(const gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t,
                         int w, int ht, void **vaddr, int fence) {
    wait_fence(fence);
    return gr_lock(m, h, usage, l, t, w, ht, vaddr);
}

static int gr_lock_async_ycbcr(const gralloc_module_t *m, buffer_handle_t h, int usage, int l,
                               int t, int w, int ht, struct android_ycbcr *out, int fence) {
    wait_fence(fence);
    return gr_lock_ycbcr(m, h, usage, l, t, w, ht, out);
}

static int gr_unlock_async(const gralloc_module_t *m, buffer_handle_t h, int *fence) {
    *fence = -1;
    return gr_unlock(m, h);
}

static int32_t gr_transport_size(const gralloc_module_t *m, buffer_handle_t h, uint32_t *fds,
                                 uint32_t *ints) {
    (void)m;
    if (!get(h)) return -EINVAL;
    *fds = DBX_BUFFER_FDS;
    *ints = DBX_BUFFER_INTS;
    return 0;
}

static int32_t gr_validate_size(const gralloc_module_t *m, buffer_handle_t h, uint32_t w,
                                uint32_t ht, int32_t format, int usage, uint32_t stride) {
    (void)m;
    struct dbx_buffer *b = get(h);
    struct layout l;
    if (!b || compute_layout((int)w, (int)ht, format, usage, &l)) return -EINVAL;
    if (l.size > b->size) return -EINVAL;
    return format != HAL_PIXEL_FORMAT_BLOB && stride && (int)stride > b->stride ? -EINVAL : 0;
}

static int gr_alloc(alloc_device_t *d, int w, int h, int format, int usage, buffer_handle_t *out,
                    int *stride) {
    (void)d;
    struct layout l;
    int r = compute_layout(w, h, format, usage, &l);
    if (r) {
        ALOGE("cannot allocate %dx%d format %d usage 0x%x", w, h, format, usage);
        return r;
    }
    struct dbx_buffer *b = calloc(1, sizeof(*b));
    if (!b) return -ENOMEM;
    b->fd = (int)syscall(__NR_memfd_create, "dbx-buffer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (b->fd < 0 || ftruncate(b->fd, l.size)) {
        r = -errno;
        ALOGE("memfd of %lld bytes: %s", (long long)l.size, strerror(-r));
        if (b->fd >= 0) close(b->fd);
        free(b);
        return r;
    }
    /* The size is fixed, so no process can make another one fault by truncating. */
    fcntl(b->fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
    b->base.version = sizeof(native_handle_t);
    b->base.numFds = DBX_BUFFER_FDS;
    b->base.numInts = DBX_BUFFER_INTS;
    b->magic = DBX_BUFFER_MAGIC;
    b->width = w;
    b->height = h;
    b->format = format;
    b->real_format = l.real_format;
    b->usage = usage;
    b->stride = l.stride;
    b->byte_stride = l.byte_stride;
    b->size = (int)l.size;
    *out = &b->base;
    *stride = format == HAL_PIXEL_FORMAT_YCBCR_420_888 ? 0 : l.stride;
    return 0;
}

static int gr_free(alloc_device_t *d, buffer_handle_t h) {
    (void)d;
    struct dbx_buffer *b = get(h);
    if (!b) return -EINVAL;
    unmap(b);
    close(b->fd);
    free(b);
    return 0;
}

static int gr_close(hw_device_t *d) {
    free(d);
    return 0;
}

static int gr_open(const hw_module_t *m, const char *name, hw_device_t **out) {
    if (strcmp(name, GRALLOC_HARDWARE_GPU0)) return -EINVAL;
    alloc_device_t *d = calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;
    d->common.tag = HARDWARE_DEVICE_TAG;
    d->common.module = (hw_module_t *)m;
    d->common.close = gr_close;
    d->alloc = gr_alloc;
    d->free = gr_free;
    *out = &d->common;
    return 0;
}

static hw_module_methods_t g_methods = {.open = gr_open};

__attribute__((visibility("default"))) gralloc_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = GRALLOC_MODULE_API_VERSION_0_3,
        .hal_api_version = 0,
        .id = GRALLOC_HARDWARE_MODULE_ID,
        .name = "droidbox memfd gralloc",
        .author = "droidbox",
        .methods = &g_methods,
    },
    .registerBuffer = gr_register,
    .unregisterBuffer = gr_unregister,
    .lock = gr_lock,
    .unlock = gr_unlock,
    .lock_ycbcr = gr_lock_ycbcr,
    .lockAsync = gr_lock_async,
    .unlockAsync = gr_unlock_async,
    .lockAsync_ycbcr = gr_lock_async_ycbcr,
    .getTransportSize = gr_transport_size,
    .validateBufferSize = gr_validate_size,
};
