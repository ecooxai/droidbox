/* The graphics buffer that every droidbox module shares.
 *
 * It is shared memory (memfd) that the CPU maps and the composer passes to the host window. A buffer that
 * the GPU uses has a second part: an image in the host GPU's memory, which the guest's Vulkan driver
 * imports. gralloc copies between the two when the CPU locks and unlocks the buffer. */
#pragma once
#include <cutils/native_handle.h>
#include <stdint.h>

#include "droidbox_gpu.h"

#define DBX_BUFFER_MAGIC 0x44425832 /* "DBX2" */

struct dbx_buffer {
    native_handle_t base;
    int fd;
    int vram_fd;         /* Vulkan opaque fd; another `fd` when there is no GPU image */
    /* ints; the same in every process */
    int magic;
    int width, height;
    int format;          /* what was asked for */
    int real_format;     /* what the memory holds */
    int usage;
    int stride;          /* pixels */
    int byte_stride;
    int size;
    int vram_size_lo, vram_size_hi; /* 0: no GPU image */
    int vram_type;       /* index of the Vulkan memory type, and DBX_VRAM_AS_RGBA */
    /* ints; only valid in the process whose pid is `owner` */
    int owner;
    int map_lo, map_hi;
    int remote_id;       /* the host GPU service's name for it, 0: none yet */
    int written;         /* locked for writing */
};

#define DBX_BUFFER_FDS 2
#define DBX_BUFFER_INTS 17

static inline const struct dbx_buffer *dbx_buffer_get(const native_handle_t *h) {
    if (!h || h->version != (int)sizeof(native_handle_t) || h->numFds != DBX_BUFFER_FDS ||
        h->numInts != DBX_BUFFER_INTS)
        return 0;
    const struct dbx_buffer *b = (const struct dbx_buffer *)h;
    return b->magic == DBX_BUFFER_MAGIC ? b : 0;
}

static inline uint64_t dbx_buffer_vram_size(const struct dbx_buffer *b) {
    return (uint64_t)(uint32_t)b->vram_size_hi << 32 | (uint32_t)b->vram_size_lo;
}
