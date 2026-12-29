/* What gralloc and the host's GPU service (droidbox-gpu) say to each other, over a SOCK_SEQPACKET socket.
 * Every request gets one reply. */
#pragma once
#include <stdint.h>

#define DBX_GPU_SOCKET "gpu.sock"      /* this service */
#define DBX_VENUS_SOCKET "venus.sock"  /* Vulkan itself: virglrenderer's vtest protocol */
#define DBX_GPU_MAGIC 0x44425847 /* "DBXG" */

enum dbx_gpu_op {
    DBX_GPU_ALLOC = 1,      /* width, height, format -> vram_size, vram_type and the opaque fd */
    DBX_GPU_REGISTER = 2,   /* all fields, with fds {memfd, opaque fd} -> id */
    DBX_GPU_UNREGISTER = 3, /* id */
    DBX_GPU_READ = 4,       /* id: GPU image to shared memory */
    DBX_GPU_WRITE = 5,      /* id: shared memory to GPU image */
    DBX_GPU_AHB = 6,        /* on phones, for the renderer and the window: with a token, answered with its buffer */
};

/* On an Android phone the "opaque fd" is a token: one end of a socket, whose other end the service watches. It stands
 * for a hardware buffer, which goes once nobody has the token any more. vram_type then says how the image looks: */
#define DBX_VRAM_TYPE(t) ((t) & 0xff)
#define DBX_VRAM_AS_RGBA 0x100 /* the image is RGBA, though the guest's memory holds YV12: writing it converts */

struct dbx_gpu_request {
    uint32_t magic, op, id;
    uint32_t width, height;
    uint32_t format; /* HAL_PIXEL_FORMAT_* that the memory holds */
    uint32_t stride; /* pixels */
    uint32_t size;   /* of the shared memory */
    uint64_t vram_size;
    uint32_t vram_type;
    uint32_t reserved;
};

enum dbx_gpu_status { DBX_GPU_OK = 0, DBX_GPU_FAILED = 1, DBX_GPU_UNKNOWN_ID = 2 };

struct dbx_gpu_reply {
    uint32_t status, id;
    uint64_t vram_size;
    uint32_t vram_type;
    uint32_t reserved;
};
