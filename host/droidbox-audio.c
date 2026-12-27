/* droidbox-audio: plays Android's sound and records its microphone with PulseAudio (or PipeWire's
 * PulseAudio server).
 *
 * usage: droidbox-audio DIRECTORY   (listens on DIRECTORY/audio.sock)
 * PULSE_SINK and PULSE_SOURCE choose other devices than the default ones.
 *
 * Messages come from the guest and are not trusted. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "droidbox_audio.h"

#define PLAY_BUFFER_MS 40
#define RECORD_PART_MS 10
#define MAX_STREAMS 32

static int g_streams;

static int receive(int fd, void *p, size_t n) { return recv(fd, p, n, MSG_WAITALL) == (ssize_t)n ? 0 : -1; }
static int answer(int fd, const void *p, size_t n) { return send(fd, p, n, MSG_NOSIGNAL) == (ssize_t)n ? 0 : -1; }

static void serve(int fd) {
    struct dbx_audio_open o;
    if (receive(fd, &o, sizeof(o)) || o.magic != DBX_AUDIO_MAGIC || o.direction > DBX_AUDIO_RECORD ||
        o.channels < 1 || o.channels > 2 || o.rate < 8000 || o.rate > 192000)
        return;
    int play = o.direction == DBX_AUDIO_PLAY, error = 0;
    pa_sample_spec spec = {.format = PA_SAMPLE_S16NE, .rate = o.rate, .channels = o.channels};
    pa_buffer_attr buffer = {.maxlength = -1, .tlength = -1, .prebuf = -1, .minreq = -1, .fragsize = -1};
    if (play) {
        buffer.tlength = pa_usec_to_bytes(PLAY_BUFFER_MS * 1000, &spec);
        buffer.prebuf = buffer.tlength / 2;
        buffer.minreq = buffer.tlength / 4;
    } else {
        buffer.fragsize = pa_usec_to_bytes(RECORD_PART_MS * 1000, &spec);
        buffer.maxlength = pa_usec_to_bytes(500 * 1000, &spec); /* a slow reader loses sound, not time */
    }
    pa_simple *pa = pa_simple_new(NULL, "droidbox", play ? PA_STREAM_PLAYBACK : PA_STREAM_RECORD, NULL,
                                  play ? "Android" : "Android microphone", &spec, NULL, &buffer, &error);
    if (!pa) {
        fprintf(stderr, "droidbox-audio: %s: %s\n", play ? "speaker" : "microphone", pa_strerror(error));
        return;
    }
    static _Thread_local char samples[DBX_AUDIO_MAX];
    uint32_t size;
    while (!receive(fd, &size, sizeof(size))) {
        if (!size || size > sizeof(samples) || size % pa_frame_size(&spec)) break;
        if (play ? receive(fd, samples, size) || pa_simple_write(pa, samples, size, &error) < 0
                 : pa_simple_read(pa, samples, size, &error) < 0)
            break;
        pa_usec_t latency = pa_simple_get_latency(pa, &error);
        uint32_t us = latency == (pa_usec_t)-1 || latency > 10000000 ? 0 : latency;
        if (answer(fd, &us, sizeof(us)) || (!play && answer(fd, samples, size))) break;
    }
    if (error) fprintf(stderr, "droidbox-audio: %s: %s\n", play ? "speaker" : "microphone", pa_strerror(error));
    pa_simple_free(pa);
}

static void *stream_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    serve(fd);
    close(fd);
    __atomic_sub_fetch(&g_streams, 1, __ATOMIC_RELAXED);
    return NULL;
}

int main(int argc, char **argv) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (argc != 2 || snprintf(a.sun_path, sizeof(a.sun_path), "%s/" DBX_AUDIO_SOCKET, argv[1]) >= (int)sizeof(a.sun_path)) {
        fprintf(stderr, "usage: droidbox-audio DIRECTORY\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    unlink(a.sun_path);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    /* Android's audio service has its own uid */
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || chmod(a.sun_path, 0666) || listen(s, 16)) {
        perror("droidbox-audio: socket");
        return 1;
    }
    for (;;) {
        int fd = accept4(s, NULL, NULL, SOCK_CLOEXEC);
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
}
