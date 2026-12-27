/* Sound between Android's audio module and droidbox-audio on the host (audio.sock).
 * One connection per stream. Samples are signed 16 bit, interleaved, native byte order.
 *
 * The guest opens with struct dbx_audio_open, then repeats:
 *   playing:   uint32 size, samples   ->   uint32 latency (us), once the host took the samples
 *   recording: uint32 size            ->   uint32 latency (us), samples
 * The host's sound device sets the pace: an answer comes when it is ready for more. */
#pragma once
#include <stdint.h>

#define DBX_AUDIO_SOCKET "audio.sock"
#define DBX_AUDIO_MAGIC 0x31415844 /* DXA1 */
#define DBX_AUDIO_MAX 65536        /* most sample bytes in one message */

enum { DBX_AUDIO_PLAY, DBX_AUDIO_RECORD };

struct dbx_audio_open {
    uint32_t magic, direction, rate, channels;
};
