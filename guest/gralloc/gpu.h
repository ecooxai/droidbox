/* gralloc's side of the connection to the host's GPU service. */
#pragma once
#include "droidbox_buffer.h"

/* Gives the buffer a GPU image. 0, or -errno and the buffer stays without one. */
int gpu_alloc(struct dbx_buffer *b);
/* Copies the GPU image to the shared memory (to_vram = 0) or back. The caller holds the buffer's lock. */
int gpu_copy(struct dbx_buffer *b, int to_vram);
void gpu_forget(struct dbx_buffer *b);
