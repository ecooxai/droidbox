/* The graphics buffer that every droidbox module shares.
 *
 * A buffer is plain shared memory (memfd): the CPU maps it, the composer passes the fd to the host
 * window, and no GPU driver has to know about it. */
#pragma once
#include <cutils/native_handle.h>
#include <stdint.h>

#define DBX_BUFFER_MAGIC 0x44425831 /* "DBX1" */

struct dbx_buffer {
    native_handle_t base;
    int fd;
    /* ints; the same in every process */
    int magic;
    int width, height;
    int format;          /* what was asked for */
    int real_format;     /* what the memory holds */
    int usage;
    int stride;          /* pixels */
    int byte_stride;
    int size;
    /* ints; only valid in the process whose pid is `owner` */
    int owner;
    int map_lo, map_hi;
};

#define DBX_BUFFER_FDS 1
#define DBX_BUFFER_INTS 12

static inline const struct dbx_buffer *dbx_buffer_get(const native_handle_t *h) {
    if (!h || h->version != (int)sizeof(native_handle_t) || h->numFds != DBX_BUFFER_FDS ||
        h->numInts != DBX_BUFFER_INTS)
        return 0;
    const struct dbx_buffer *b = (const struct dbx_buffer *)h;
    return b->magic == DBX_BUFFER_MAGIC ? b : 0;
}
