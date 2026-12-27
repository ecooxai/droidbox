/* audio.primary.droidbox: speaker and microphone, forwarded to droidbox-audio on the host. */
#define LOG_TAG "audio.droidbox"
#include <android/log.h>
#include <errno.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "droidbox_audio.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define SOCKET_PATH "/dev/droidbox/" DBX_AUDIO_SOCKET
#define DEFAULT_RATE 48000
#define PLAY_MS 10
#define RECORD_MS 20
#define PLAY_LATENCY_MS 40
#define RETRY_NS 1000000000LL

struct stream {
    union { /* first: the framework casts between them */
        struct audio_stream common;
        struct audio_stream_out out;
        struct audio_stream_in in;
    };
    int direction;
    uint32_t rate, channels;
    audio_channel_mask_t mask;
    audio_devices_t device;

    pthread_mutex_t io; /* the connection */
    int fd;
    int64_t retry_at; /* no host: when to try again */
    int64_t due;      /* no host: when the next samples are due */

    pthread_mutex_t lock; /* the counters below */
    uint64_t frames;      /* moved since the stream opened */
    uint64_t frames_at_start; /* at the last standby */
    uint64_t position;    /* heard, or recorded, at position_time */
    int64_t position_time;
};

struct device {
    struct audio_hw_device base;
};
static atomic_bool g_mic_mute;

static int64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static size_t frame_size(const struct stream *s) { return s->channels * sizeof(int16_t); }

/* ---- connection; called with s->io held ---- */

static int transfer_all(int fd, struct iovec *iov, int n, bool sending) {
    while (n) {
        struct msghdr m = {.msg_iov = iov, .msg_iovlen = n};
        ssize_t r = sending ? sendmsg(fd, &m, MSG_NOSIGNAL) : recvmsg(fd, &m, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        while (n && (size_t)r >= iov->iov_len) r -= iov->iov_len, iov++, n--;
        if (n) iov->iov_base = (char *)iov->iov_base + r, iov->iov_len -= r;
    }
    return 0;
}

static void hang_up(struct stream *s) {
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
}

static bool connected(struct stream *s) {
    if (s->fd >= 0) return true;
    int64_t now = now_ns();
    if (now < s->retry_at) return false;
    s->retry_at = now + RETRY_NS;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval t = {.tv_sec = 3}; /* PulseAudio's virtual devices can need 2 s to start recording */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = SOCKET_PATH};
    struct dbx_audio_open o = {DBX_AUDIO_MAGIC, s->direction, s->rate, s->channels};
    struct iovec iov = {&o, sizeof(o)};
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) || transfer_all(fd, &iov, 1, true)) {
        close(fd);
        return false;
    }
    s->fd = fd;
    return true;
}

static bool exchange(struct stream *s, void *samples, uint32_t bytes, uint32_t *latency_us) {
    if (!connected(s)) return false;
    bool play = s->direction == DBX_AUDIO_PLAY;
    struct iovec out[2] = {{&bytes, sizeof(bytes)}, {samples, bytes}};
    struct iovec in[2] = {{latency_us, sizeof(*latency_us)}, {samples, bytes}};
    if (!transfer_all(s->fd, out, play ? 2 : 1, true) && !transfer_all(s->fd, in, play ? 1 : 2, false)) return true;
    ALOGE("lost the host's sound service (%s)", play ? "speaker" : "microphone");
    hang_up(s);
    return false;
}

/* Without a host, time still passes as if a device were there: apps wait for their sound to end. */
static void pretend(struct stream *s, size_t frames) {
    int64_t now = now_ns(), length = frames * 1000000000LL / s->rate;
    if (s->due < now - 100000000LL) s->due = now;
    s->due += length;
    if (s->due > now) {
        struct timespec t = {(s->due - now) / 1000000000LL, (s->due - now) % 1000000000LL};
        nanosleep(&t, NULL);
    }
}

static ssize_t move(struct stream *s, void *samples, size_t bytes) {
    size_t done = 0;
    pthread_mutex_lock(&s->io);
    while (done < bytes) {
        uint32_t part = bytes - done < DBX_AUDIO_MAX ? bytes - done : DBX_AUDIO_MAX, latency_us = 0;
        part -= part % frame_size(s);
        if (!part) break;
        char *p = (char *)samples + done;
        if (!exchange(s, p, part, &latency_us)) {
            if (s->direction == DBX_AUDIO_RECORD) memset(p, 0, part);
            pretend(s, part / frame_size(s));
        }
        done += part;

        uint64_t waiting = (uint64_t)latency_us * s->rate / 1000000;
        pthread_mutex_lock(&s->lock);
        s->frames += part / frame_size(s);
        uint64_t position = s->direction == DBX_AUDIO_RECORD ? s->frames + waiting
                            : s->frames > waiting            ? s->frames - waiting
                                                             : 0;
        if (position > s->position) s->position = position;
        s->position_time = now_ns();
        pthread_mutex_unlock(&s->lock);
    }
    pthread_mutex_unlock(&s->io);
    return done;
}

/* ---- both directions ---- */

static uint32_t st_rate(const struct audio_stream *c) { return ((const struct stream *)c)->rate; }
static int st_set_rate(struct audio_stream *c, uint32_t rate) { return rate == st_rate(c) ? 0 : -ENOSYS; }
static audio_channel_mask_t st_channels(const struct audio_stream *c) { return ((const struct stream *)c)->mask; }
static audio_format_t st_format(const struct audio_stream *c) { (void)c; return AUDIO_FORMAT_PCM_16_BIT; }
static int st_set_format(struct audio_stream *c, audio_format_t f) { return f == st_format(c) ? 0 : -ENOSYS; }
static audio_devices_t st_device(const struct audio_stream *c) { return ((const struct stream *)c)->device; }
static int st_set_device(struct audio_stream *c, audio_devices_t d) { ((struct stream *)c)->device = d; return 0; }
static int st_effect(const struct audio_stream *c, effect_handle_t e) { (void)c, (void)e; return 0; }
static char *st_get_parameters(const struct audio_stream *c, const char *keys) { (void)c, (void)keys; return strdup(""); }

static size_t st_buffer_size(const struct audio_stream *c) {
    const struct stream *s = (const struct stream *)c;
    size_t frames = s->rate * (s->direction == DBX_AUDIO_PLAY ? PLAY_MS : RECORD_MS) / 1000;
    return (frames + 15) / 16 * 16 * frame_size(s);
}

static int st_standby(struct audio_stream *c) {
    struct stream *s = (struct stream *)c;
    pthread_mutex_lock(&s->io);
    hang_up(s);
    s->retry_at = 0;
    pthread_mutex_unlock(&s->io);
    pthread_mutex_lock(&s->lock);
    s->frames_at_start = s->frames;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static int st_dump(const struct audio_stream *c, int fd) {
    const struct stream *s = (const struct stream *)c;
    dprintf(fd, "      droidbox %s: %u Hz, %u channels, host %s, %llu frames\n",
            s->direction == DBX_AUDIO_PLAY ? "speaker" : "microphone", s->rate, s->channels,
            s->fd >= 0 ? "connected" : "not connected", (unsigned long long)s->frames);
    return 0;
}

static int st_set_parameters(struct audio_stream *c, const char *kv) {
    const char *r = strstr(kv, AUDIO_PARAMETER_STREAM_ROUTING "=");
    if (r) {
        unsigned long d = strtoul(r + sizeof(AUDIO_PARAMETER_STREAM_ROUTING), NULL, 10);
        if (d) st_set_device(c, d);
    }
    return 0;
}

/* The caller checked nothing: a config that is not supported is replaced by the nearest one that is. */
static struct stream *new_stream(int direction, struct audio_config *config, audio_devices_t device) {
    bool play = direction == DBX_AUDIO_PLAY, ok = true;
    audio_channel_mask_t stereo = play ? AUDIO_CHANNEL_OUT_STEREO : AUDIO_CHANNEL_IN_STEREO;
    audio_channel_mask_t mono = play ? AUDIO_CHANNEL_OUT_MONO : AUDIO_CHANNEL_IN_MONO;
    if (!config->sample_rate) config->sample_rate = DEFAULT_RATE;
    if (!config->channel_mask) config->channel_mask = play ? stereo : mono;
    if (config->format == AUDIO_FORMAT_DEFAULT) config->format = AUDIO_FORMAT_PCM_16_BIT;
    if (config->sample_rate < 8000 || config->sample_rate > 192000) config->sample_rate = DEFAULT_RATE, ok = false;
    if (config->channel_mask != stereo && config->channel_mask != mono) config->channel_mask = stereo, ok = false;
    if (config->format != AUDIO_FORMAT_PCM_16_BIT) config->format = AUDIO_FORMAT_PCM_16_BIT, ok = false;
    if (!ok) return errno = EINVAL, NULL;

    struct stream *s = calloc(1, sizeof(*s));
    if (!s) return errno = ENOMEM, NULL;
    s->direction = direction;
    s->rate = config->sample_rate;
    s->mask = config->channel_mask;
    s->channels = s->mask == mono ? 1 : 2;
    s->device = device;
    s->fd = -1;
    pthread_mutex_init(&s->io, NULL);
    pthread_mutex_init(&s->lock, NULL);
    s->common = (struct audio_stream){
        .get_sample_rate = st_rate, .set_sample_rate = st_set_rate, .get_buffer_size = st_buffer_size,
        .get_channels = st_channels, .get_format = st_format, .set_format = st_set_format, .standby = st_standby,
        .dump = st_dump, .get_device = st_device, .set_device = st_set_device, .set_parameters = st_set_parameters,
        .get_parameters = st_get_parameters, .add_audio_effect = st_effect, .remove_audio_effect = st_effect};
    return s;
}

static void free_stream(struct stream *s) {
    hang_up(s);
    pthread_mutex_destroy(&s->io);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

/* ---- speaker ---- */

static uint32_t out_latency(const struct audio_stream_out *o) { (void)o; return PLAY_LATENCY_MS; }
static int out_volume(struct audio_stream_out *o, float l, float r) { (void)o, (void)l, (void)r; return -ENOSYS; }
static ssize_t out_write(struct audio_stream_out *o, const void *b, size_t n) { return move((struct stream *)o, (void *)b, n); }

static int out_render_position(const struct audio_stream_out *o, uint32_t *frames) {
    struct stream *s = (struct stream *)o;
    pthread_mutex_lock(&s->lock);
    *frames = s->position > s->frames_at_start ? s->position - s->frames_at_start : 0;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static int out_next_write(const struct audio_stream_out *o, int64_t *t) { (void)o, (void)t; return -EINVAL; }

static int out_presentation(const struct audio_stream_out *o, uint64_t *frames, struct timespec *t) {
    struct stream *s = (struct stream *)o;
    pthread_mutex_lock(&s->lock);
    *frames = s->position;
    *t = (struct timespec){s->position_time / 1000000000LL, s->position_time % 1000000000LL};
    pthread_mutex_unlock(&s->lock);
    return t->tv_sec || t->tv_nsec ? 0 : -ENODATA;
}

static int dev_open_out(struct audio_hw_device *d, audio_io_handle_t h, audio_devices_t device,
                        audio_output_flags_t flags, struct audio_config *config, struct audio_stream_out **out,
                        const char *address) {
    (void)d, (void)h, (void)flags, (void)address;
    struct stream *s = new_stream(DBX_AUDIO_PLAY, config, device);
    *out = s ? &s->out : NULL;
    if (!s) return -errno;
    s->out.get_latency = out_latency;
    s->out.set_volume = out_volume;
    s->out.write = out_write;
    s->out.get_render_position = out_render_position;
    s->out.get_next_write_timestamp = out_next_write;
    s->out.get_presentation_position = out_presentation;
    ALOGI("speaker open, %u Hz, %u channels", s->rate, s->channels);
    return 0;
}

static void dev_close_out(struct audio_hw_device *d, struct audio_stream_out *o) { (void)d; free_stream((struct stream *)o); }

/* ---- microphone ---- */

static int in_gain(struct audio_stream_in *i, float g) { (void)i, (void)g; return 0; }
static uint32_t in_lost(struct audio_stream_in *i) { (void)i; return 0; }

static ssize_t in_read(struct audio_stream_in *i, void *b, size_t n) {
    ssize_t r = move((struct stream *)i, b, n);
    if (g_mic_mute) memset(b, 0, n);
    return r;
}

static int in_position(const struct audio_stream_in *i, int64_t *frames, int64_t *t) {
    struct stream *s = (struct stream *)i;
    pthread_mutex_lock(&s->lock);
    *frames = s->position;
    *t = s->position_time;
    pthread_mutex_unlock(&s->lock);
    return *t ? 0 : -ENOSYS;
}

static int dev_open_in(struct audio_hw_device *d, audio_io_handle_t h, audio_devices_t device,
                       struct audio_config *config, struct audio_stream_in **in, audio_input_flags_t flags,
                       const char *address, audio_source_t source) {
    (void)d, (void)h, (void)flags, (void)address, (void)source;
    struct stream *s = new_stream(DBX_AUDIO_RECORD, config, device);
    *in = s ? &s->in : NULL;
    if (!s) return -errno;
    s->in.set_gain = in_gain;
    s->in.read = in_read;
    s->in.get_input_frames_lost = in_lost;
    s->in.get_capture_position = in_position;
    ALOGI("microphone open, %u Hz, %u channels", s->rate, s->channels);
    return 0;
}

static void dev_close_in(struct audio_hw_device *d, struct audio_stream_in *i) { (void)d; free_stream((struct stream *)i); }

/* ---- device ---- */

static int dev_init_check(const struct audio_hw_device *d) { (void)d; return 0; }
static int dev_volume(struct audio_hw_device *d, float v) { (void)d, (void)v; return -ENOSYS; }
static int dev_voice_volume(struct audio_hw_device *d, float v) { (void)d, (void)v; return 0; }
static int dev_mode(struct audio_hw_device *d, audio_mode_t m) { (void)d, (void)m; return 0; }
static int dev_set_mute(struct audio_hw_device *d, bool m) { (void)d; g_mic_mute = m; return 0; }
static int dev_get_mute(const struct audio_hw_device *d, bool *m) { (void)d; *m = g_mic_mute; return 0; }
static int dev_set_parameters(struct audio_hw_device *d, const char *kv) { (void)d, (void)kv; return 0; }
static char *dev_get_parameters(const struct audio_hw_device *d, const char *k) { (void)d, (void)k; return strdup(""); }
static int dev_dump(const struct audio_hw_device *d, int fd) { (void)d, (void)fd; return 0; }

static size_t dev_input_size(const struct audio_hw_device *d, const struct audio_config *c) {
    (void)d;
    size_t frames = (c->sample_rate * RECORD_MS / 1000 + 15) / 16 * 16;
    return frames * audio_channel_count_from_in_mask(c->channel_mask) * sizeof(int16_t);
}

static int dev_close(hw_device_t *d) {
    free(d);
    return 0;
}

static int dev_open(const hw_module_t *module, const char *name, hw_device_t **out) {
    if (strcmp(name, AUDIO_HARDWARE_INTERFACE)) return -EINVAL;
    struct device *d = calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;
    d->base = (struct audio_hw_device){
        .common = {.tag = HARDWARE_DEVICE_TAG, .version = AUDIO_DEVICE_API_VERSION_2_0,
                   .module = (hw_module_t *)module, .close = dev_close},
        .init_check = dev_init_check, .set_voice_volume = dev_voice_volume, .set_master_volume = dev_volume,
        .set_mode = dev_mode, .set_mic_mute = dev_set_mute, .get_mic_mute = dev_get_mute,
        .set_parameters = dev_set_parameters, .get_parameters = dev_get_parameters,
        .get_input_buffer_size = dev_input_size, .open_output_stream = dev_open_out,
        .close_output_stream = dev_close_out, .open_input_stream = dev_open_in, .close_input_stream = dev_close_in,
        .dump = dev_dump};
    *out = &d->base.common;
    return 0;
}

static hw_module_methods_t g_methods = {.open = dev_open};

__attribute__((visibility("default"))) struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "droidbox audio",
        .author = "droidbox",
        .methods = &g_methods,
    },
};
