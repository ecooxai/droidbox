/* The app's side of audio.sock: the phone's speaker and microphone, through AAudio. See droidbox_audio.h. */
#define _GNU_SOURCE
#include <aaudio/AAudio.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "droidbox_audio.h"

#define PLAY_BUFFER_MS 40
#define MAX_STREAMS 32
#define WAIT_NS 1000000000LL

static int g_streams;

static int receive(int fd, void *p, size_t n) { return recv(fd, p, n, MSG_WAITALL) == (ssize_t)n ? 0 : -1; }
static int answer(int fd, const void *p, size_t n) { return send(fd, p, n, MSG_NOSIGNAL) == (ssize_t)n ? 0 : -1; }

static AAudioStream *open_stream(const struct dbx_audio_open *o) {
    AAudioStreamBuilder *b;
    AAudioStream *s = NULL;
    int play = o->direction == DBX_AUDIO_PLAY;
    if (AAudio_createStreamBuilder(&b)) return NULL;
    AAudioStreamBuilder_setDirection(b, play ? AAUDIO_DIRECTION_OUTPUT : AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, o->rate);
    AAudioStreamBuilder_setChannelCount(b, o->channels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    /* The low latency path wakes the CPU for every few milliseconds of sound; Android's mixer has its own buffer. */
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (!r && play) AAudioStream_setBufferSizeInFrames(s, o->rate * PLAY_BUFFER_MS / 1000);
    if (!r) r = AAudioStream_requestStart(s);
    if (r) {
        LOGE("%s: %s", play ? "speaker" : "microphone", AAudio_convertResultToText(r));
        if (s) AAudioStream_close(s);
        return NULL;
    }
    return s;
}

static int transfer(AAudioStream *s, int play, char *samples, uint32_t frames, uint32_t frame_size) {
    for (uint32_t done = 0; done < frames;) {
        char *at = samples + done * frame_size;
        aaudio_result_t n = play ? AAudioStream_write(s, at, frames - done, WAIT_NS)
                                 : AAudioStream_read(s, at, frames - done, WAIT_NS);
        if (n <= 0) return -1; /* also when headphones were plugged in: then there is a new device to open */
        done += n;
    }
    return 0;
}

static void serve_stream(int fd) {
    struct dbx_audio_open o;
    if (receive(fd, &o, sizeof(o)) || o.magic != DBX_AUDIO_MAGIC || o.direction > DBX_AUDIO_RECORD ||
        o.channels < 1 || o.channels > 2 || o.rate < 8000 || o.rate > 192000)
        return;
    int play = o.direction == DBX_AUDIO_PLAY;
    uint32_t frame = 2 * o.channels, size;
    AAudioStream *s = open_stream(&o);
    static _Thread_local char samples[DBX_AUDIO_MAX];
    while (s && !receive(fd, &size, sizeof(size))) {
        if (!size || size > sizeof(samples) || size % frame || (play && receive(fd, samples, size))) break;
        if (transfer(s, play, samples, size / frame, frame)) {
            AAudioStream_close(s);
            s = open_stream(&o);
            if (!s || transfer(s, play, samples, size / frame, frame)) break;
        }
        int64_t waiting = AAudioStream_getFramesWritten(s) - AAudioStream_getFramesRead(s);
        uint32_t us = waiting > 0 && waiting < 10 * (int64_t)o.rate ? waiting * 1000000 / o.rate : 0;
        if (answer(fd, &us, sizeof(us)) || (!play && answer(fd, samples, size))) break;
    }
    if (s) AAudioStream_close(s);
}

static void *stream_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    serve_stream(fd);
    close(fd);
    __atomic_sub_fetch(&g_streams, 1, __ATOMIC_RELAXED);
    return NULL;
}

int audio_main(int argc, char **argv) {
    (void)argc; (void)argv;
    int l = serve(DBX_AUDIO_SOCKET, SOCK_STREAM);
    while (l >= 0) {
        int fd = accept4(l, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR && errno != ECONNABORTED) usleep(100000);
            continue;
        }
        pthread_t t;
        if (__atomic_add_fetch(&g_streams, 1, __ATOMIC_RELAXED) > MAX_STREAMS ||
            pthread_create(&t, NULL, stream_thread, (void *)(intptr_t)fd)) {
            __atomic_sub_fetch(&g_streams, 1, __ATOMIC_RELAXED);
            close(fd);
        } else
            pthread_detach(t);
    }
    return 1;
}
