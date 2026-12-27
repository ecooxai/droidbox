/* What the guest's composer and the host's window say to each other, over a SOCK_SEQPACKET socket. */
#pragma once
#include <stdint.h>

#define DBX_DISPLAY_SOCKET "display.sock"
#define DBX_INPUT_SOCKET "input.sock"
#define DBX_DISPLAY_MAGIC 0x44425846 /* "DBXF" */

/* Guest to host, one for each frame, with the buffer's memfd as SCM_RIGHTS. */
struct dbx_frame {
    uint32_t magic;
    uint32_t sequence;
    uint32_t width, height;
    uint32_t byte_stride;
    uint32_t format; /* HAL_PIXEL_FORMAT_* */
    uint32_t size;
};

/* Host to guest when it has read the frame, so that the buffer may be drawn into again. */
struct dbx_frame_done {
    uint32_t sequence;
};

/* On the input socket (SOCK_STREAM), big-endian as Java reads it. The agent sends one int32_t whenever the screen's
 * rotation changes and when it connects: 0 to 3 quarter turns (Surface.ROTATION_*). The host sends: */
enum dbx_input_type { DBX_TOUCH = 1, DBX_KEY = 2, DBX_SCROLL = 3 };
struct dbx_input {
    int32_t type;
    int32_t action; /* MotionEvent or KeyEvent action */
    int32_t code;   /* pointer id, or key code */
    int32_t x, y;   /* pixels of the screen as rotated; for scrolling also where the pointer is; key: x is Linux's key number */
    int32_t a, b;   /* key: meta state, repeat count; scroll: horizontal, vertical in 1/120 steps */
};
