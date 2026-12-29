/* Buffers of the phone's own allocator, for modules of a guest that runs on an Android phone. Everything goes through
 * libnativewindow, which vendor code may use and which knows the phone's mapper. */
#pragma once
#include <cutils/native_handle.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>

typedef struct AHardwareBuffer AHardwareBuffer;
struct ahb_desc { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; };
struct ahb_plane { void *data; uint32_t pixel_stride, row_stride; };
struct ahb_planes { uint32_t count; struct ahb_plane plane[4]; };
struct ahb_rect { int32_t left, top, right, bottom; };

enum { AHB_CPU_WRITE = 3 << 4, AHB_GPU_TEXTURE = 1 << 8, AHB_GPU_TARGET = 1 << 9, AHB_OVERLAY = 1 << 11,
       /* What SurfaceFlinger draws the whole screen into (HW_FB is 1 << 12). Has to be exactly this. */
       AHB_SCREEN = AHB_GPU_TEXTURE | AHB_GPU_TARGET | AHB_OVERLAY | 1 << 12 };

static struct {
    int (*allocate)(const struct ahb_desc *, AHardwareBuffer **);
    void (*describe)(const AHardwareBuffer *, struct ahb_desc *);
    void (*release)(AHardwareBuffer *);
    int (*from_handle)(const struct ahb_desc *, const native_handle_t *, int32_t, AHardwareBuffer **);
    int (*send)(const AHardwareBuffer *, int);
    int (*lock)(AHardwareBuffer *, uint64_t, int32_t, const struct ahb_rect *, void **);
    int (*lock_planes)(AHardwareBuffer *, uint64_t, int32_t, const struct ahb_rect *, struct ahb_planes *);
    int (*unlock)(AHardwareBuffer *, int32_t *);
    int fine;
} g_ahb;

static void ahb_load(void) {
    void *l = dlopen("libnativewindow.so", RTLD_NOW);
    if (!l) return;
    g_ahb.fine = 1;
#define F(field, name) if (!(*(void **)&g_ahb.field = dlsym(l, "AHardwareBuffer_" name))) g_ahb.fine = 0
    F(allocate, "allocate");
    F(describe, "describe");
    F(release, "release");
    F(from_handle, "createFromHandle");
    F(send, "sendHandleToUnixSocket");
    F(lock, "lock");
    F(lock_planes, "lockPlanes");
    F(unlock, "unlock");
#undef F
}

/* Wraps a copy of the handle. The stride is not in it; another buffer of the same kind has the same one. */
static AHardwareBuffer *ahb_wrap(const native_handle_t *h, uint32_t w, uint32_t height, uint32_t format, uint64_t usage) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, ahb_load);
    if (!g_ahb.fine) {
        ALOGE("libnativewindow has not all functions");
        return 0;
    }
    struct ahb_desc d = {w, height, 1, format, usage, 0, 0, 0}, like;
    AHardwareBuffer *b = 0;
    int e = g_ahb.allocate(&d, &b);
    if (e) {
        ALOGE("cannot allocate %ux%u, format %u: %d", w, height, format, e);
        return 0;
    }
    g_ahb.describe(b, &like);
    g_ahb.release(b);
    d.stride = like.stride;
    b = 0;
    e = g_ahb.from_handle(&d, h, 3 /* clone */, &b);
    if (e) ALOGE("cannot wrap a buffer of %ux%u, stride %u: %d", w, height, d.stride, e);
    return e ? 0 : b;
}
