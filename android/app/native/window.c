/* The app's side of display.sock and input.sock: shows the guest's pictures, without copying them, and sends touches. */
#define _GNU_SOURCE
#include <android/hardware_buffer_jni.h>
#include <android/native_window_jni.h>
#include <android/surface_control.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "app.h"
#include "droidbox_ahb.h"
#include "droidbox_display.h"

static char g_dir[100];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER; /* everything below */
static ANativeWindow *g_window;
/* Counted here, because ASurfaceControl_acquire only came with Android 12 */
static struct layer { ASurfaceControl *control; int users; } *g_layer;
static int g_width, g_height; /* of the window */
static int g_display = -1;
static unsigned g_connection; /* counts them, so that a late answer does not go to the next one */
static AHardwareBuffer *g_slot[DBX_PHONE_SLOTS];
static struct dbx_phone_frame g_last;
/* A guest that draws on the CPU sends shared memory: then this holds the last picture, and there is no g_layer */
static struct pixels { ino_t file; size_t size; const char *at; unsigned used; } g_map[4];
static const struct pixels *g_pixels;
static struct dbx_frame g_frame;
static int g_turn; /* how the guest turned its screen, quarter turns as Android's Surface.ROTATION_*; its pictures are not turned */
static JavaVM *g_vm;
static jclass g_native;
static jmethodID g_turned;

static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_input = -1;

int serve(const char *name, int type) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (snprintf(a.sun_path, sizeof(a.sun_path), "%s/%s", g_dir, name) >= (int)sizeof(a.sun_path)) return -1;
    unlink(a.sun_path);
    int s = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    /* The folder can only be reached by this app and by the guest, whose services have uids of their own. */
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || chmod(a.sun_path, 0666) || listen(s, 4)) {
        LOGE("%s: %s", name, strerror(errno));
        return -1;
    }
    return s;
}

/* ---- Display ---- */

struct shown {
    unsigned connection;
    uint32_t sequence;
    struct layer *layer;
};

/* Needs the lock */
static void leave_layer(struct layer *l) {
    if (--l->users) return;
    ASurfaceControl_release(l->control);
    free(l);
}

static void answer(unsigned connection, uint32_t sequence) {
    struct dbx_frame_done d = {sequence};
    pthread_mutex_lock(&g_lock);
    if (g_display >= 0 && connection == g_connection) send(g_display, &d, sizeof(d), MSG_NOSIGNAL | MSG_DONTWAIT);
    pthread_mutex_unlock(&g_lock);
}

/* The frame is on the screen: the one before it is free once its fence says so. */
static void on_shown(void *context, ASurfaceTransactionStats *stats) {
    struct shown *w = context;
    int fence = ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, w->layer->control);
    if (fence >= 0) {
        struct pollfd p = {.fd = fence, .events = POLLIN};
        poll(&p, 1, 200);
        close(fence);
    }
    answer(w->connection, w->sequence);
    pthread_mutex_lock(&g_lock);
    leave_layer(w->layer);
    pthread_mutex_unlock(&g_lock);
    free(w);
}

/* Needs the lock: the size of the guest's picture when it is upright, and its scale in the window */
static float upright(int *w, int *h) {
    *w = g_turn & 1 ? g_last.height : g_last.width;
    *h = g_turn & 1 ? g_last.width : g_last.height;
    if (!*w || !*h) return 1;
    float x = (float)g_width / *w, y = (float)g_height / *h;
    return x < y ? x : y;
}

static void need_layer(void) {
    ASurfaceControl *control = g_layer || !g_window ? NULL : ASurfaceControl_createFromWindow(g_window, "droidbox");
    if (!control) return;
    g_layer = malloc(sizeof(*g_layer));
    *g_layer = (struct layer){control, 1};
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    ASurfaceTransaction_setVisibility(t, control, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
    ASurfaceTransaction_setBufferTransparency(t, control, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
}

/* Needs the lock: copies the last picture into the window, which waits when the phone's screen is slower. */
static int show_pixels(void) {
    static const int32_t back[] = {ANATIVEWINDOW_TRANSFORM_IDENTITY, ANATIVEWINDOW_TRANSFORM_ROTATE_270,
                                   ANATIVEWINDOW_TRANSFORM_ROTATE_180, ANATIVEWINDOW_TRANSFORM_ROTATE_90};
    ANativeWindow_Buffer b;
    if (!g_window || !g_pixels || ANativeWindow_setBuffersGeometry(g_window, g_frame.width, g_frame.height, WINDOW_FORMAT_RGBX_8888)) return -1;
    ANativeWindow_setBuffersTransform(g_window, back[g_turn]);
    if (ANativeWindow_lock(g_window, &b, NULL)) return -1;
    size_t to = b.stride * 4, line = g_frame.width * 4;
    if (to == g_frame.byte_stride) memcpy(b.bits, g_pixels->at, (size_t)g_frame.byte_stride * (g_frame.height - 1) + line);
    else for (uint32_t y = 0; y < g_frame.height; y++) memcpy((char *)b.bits + y * to, g_pixels->at + (size_t)y * g_frame.byte_stride, line);
    return ANativeWindow_unlockAndPost(g_window);
}

/* Needs the lock; takes FD. The guest draws into the same few buffers in turn, so that they stay mapped. */
static int take_pixels(const struct dbx_frame *f, int fd) {
    struct stat s;
    int bad = f->format != 1 && f->format != 2, i = 0, oldest = 0;
    if (bad || fstat(fd, &s) || !f->width || !f->height || f->width > 16384 || f->height > 16384 || f->byte_stride < f->width * 4 ||
        f->byte_stride > 1 << 20 || (uint64_t)s.st_size < (uint64_t)f->byte_stride * f->height) { close(fd); return -1; }
    static unsigned used;
    while (i < 4 && !(g_map[i].at && g_map[i].file == s.st_ino && g_map[i].size == (size_t)s.st_size)) {
        if (g_map[i].used < g_map[oldest].used) oldest = i;
        i++;
    }
    if (i == 4) {
        i = oldest;
        if (g_map[i].at) munmap((void *)g_map[i].at, g_map[i].size);
        void *m = mmap(NULL, s.st_size, PROT_READ, MAP_SHARED, fd, 0);
        g_map[i] = (struct pixels){s.st_ino, s.st_size, m == MAP_FAILED ? NULL : m, 0};
    }
    close(fd);
    g_map[i].used = ++used;
    if (!g_map[i].at) return -1;
    g_pixels = &g_map[i];
    g_frame = *f;
    g_last.width = f->width;
    g_last.height = f->height;
    return 0;
}

/* Needs the lock; takes the fence. F is, or is about to be, g_last. */
static int show(const struct dbx_phone_frame *f, int fence, int tell) {
    if (g_pixels) return show_pixels();
    need_layer();
    if (!g_layer || !f->width || !g_slot[f->slot]) return -1;
    ASurfaceTransaction *t = ASurfaceTransaction_create();
    ASurfaceTransaction_setBuffer(t, g_layer->control, g_slot[f->slot], fence);
    static const int32_t back[] = {ANATIVEWINDOW_TRANSFORM_IDENTITY, ANATIVEWINDOW_TRANSFORM_ROTATE_270,
                                   ANATIVEWINDOW_TRANSFORM_ROTATE_180, ANATIVEWINDOW_TRANSFORM_ROTATE_90};
    int w, h;
    float k = upright(&w, &h);
    w = w * k + .5f;
    h = h * k + .5f;
    ARect from = {0, 0, f->width, f->height};
    ARect to = {(g_width - w) / 2, (g_height - h) / 2, (g_width + w) / 2, (g_height + h) / 2};
    ASurfaceTransaction_setGeometry(t, g_layer->control, &from, &to, back[g_turn]);
    if (tell) {
        struct shown *c = malloc(sizeof(*c));
        *c = (struct shown){g_connection, f->sequence, g_layer};
        g_layer->users++;
        ASurfaceTransaction_setOnComplete(t, c, on_shown);
    }
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
    return 0;
}

/* Only for the display's thread */
static AHardwareBuffer *buffer_of(int token) {
    static int service = -1;
    char path[sizeof(g_dir) + sizeof(DBX_GPU_SOCKET) + 1];
    snprintf(path, sizeof(path), "%s/%s", g_dir, DBX_GPU_SOCKET);
    return dbx_ahb_of_token(&service, path, token);
}

static void picture(int s) {
    for (;;) {
        union { struct dbx_phone_frame f; struct dbx_frame pixels; } in;
        struct iovec io = {&in, sizeof(in)};
        union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
        ssize_t n = TEMP_FAILURE_RETRY(recvmsg(s, &m, MSG_CMSG_CLOEXEC));
        int fence = -1;
        struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL;
        if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&fence, CMSG_DATA(h), sizeof(int));
        if (n == (ssize_t)sizeof(in.pixels) && in.pixels.magic == DBX_DISPLAY_MAGIC && fence >= 0) {
            pthread_mutex_lock(&g_lock);
            int hidden = take_pixels(&in.pixels, fence) || show_pixels();
            unsigned connection = g_connection;
            pthread_mutex_unlock(&g_lock);
            if (hidden) usleep(16000);
            answer(connection, in.pixels.sequence);
            continue;
        }
        struct dbx_phone_frame f = in.f;
        AHardwareBuffer *b = NULL;
        int fine = n == (ssize_t)sizeof(f) && f.magic == DBX_PHONE_MAGIC && f.slot < DBX_PHONE_SLOTS && f.width &&
                   f.height && f.width <= 16384 && f.height <= 16384;
        if (fine && f.fresh == DBX_PHONE_TOKEN && fence >= 0) {
            b = buffer_of(fence);
            close(fence);
            fence = -1;
            if (!b) fine = 0;
        } else if (fine && f.fresh && AHardwareBuffer_recvHandleFromUnixSocket(s, &b)) {
            fine = 0;
        }
        if (!fine) {
            LOGE("the guest's picture is not usable here");
            if (fence >= 0) close(fence);
            return;
        }
        pthread_mutex_lock(&g_lock);
        if (b) {
            if (g_slot[f.slot]) AHardwareBuffer_release(g_slot[f.slot]);
            g_slot[f.slot] = b;
        }
        g_last = f;
        int hidden = show(&f, fence, 1);
        unsigned connection = g_connection;
        pthread_mutex_unlock(&g_lock);
        if (hidden) { /* Android goes on, but not faster than on a screen */
            if (fence >= 0) close(fence);
            usleep(16000);
            answer(connection, f.sequence);
        }
    }
}

static void *display_thread(void *arg) {
    int l = (int)(intptr_t)arg;
    for (;;) {
        int s = accept4(l, NULL, NULL, SOCK_CLOEXEC);
        if (s < 0) { usleep(100000); continue; }
        pthread_mutex_lock(&g_lock);
        g_display = s;
        g_connection++;
        pthread_mutex_unlock(&g_lock);
        LOGI("the guest's screen is here");
        picture(s);
        LOGI("the guest's screen is gone");
        pthread_mutex_lock(&g_lock);
        g_display = -1;
        g_last.width = 0;
        for (int i = 0; i < DBX_PHONE_SLOTS; i++) {
            if (g_slot[i]) AHardwareBuffer_release(g_slot[i]);
            g_slot[i] = NULL;
        }
        g_pixels = NULL;
        for (int i = 0; i < 4; i++) {
            if (g_map[i].at) munmap((void *)g_map[i].at, g_map[i].size);
            g_map[i] = (struct pixels){0};
        }
        pthread_mutex_unlock(&g_lock);
        close(s);
    }
    return NULL;
}

static void set_surface(ANativeWindow *w, int width, int height) {
    pthread_mutex_lock(&g_lock);
    if (g_layer) leave_layer(g_layer);
    if (g_window) ANativeWindow_release(g_window);
    g_layer = NULL;
    g_window = w;
    g_width = width;
    g_height = height;
    if (w) show(&g_last, -1, 0);
    pthread_mutex_unlock(&g_lock);
}

/* ---- Input ---- */

static void send_input(struct dbx_input e) {
    int32_t *v = (int32_t *)&e;
    for (size_t i = 0; i < sizeof(e) / 4; i++) v[i] = htonl(v[i]);
    pthread_mutex_lock(&g_input_lock);
    if (g_input >= 0 && send(g_input, &e, sizeof(e), MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof(e))
        shutdown(g_input, SHUT_RDWR); /* half an event would confuse what follows; the guest connects again */
    pthread_mutex_unlock(&g_input_lock);
}

static void tell_turned(void) {
    JNIEnv *env;
    if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL)) return;
    (*env)->CallStaticVoidMethod(env, g_native, g_turned);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*g_vm)->DetachCurrentThread(g_vm);
}

static void *input_thread(void *arg) {
    int l = (int)(intptr_t)arg;
    for (;;) {
        int s = accept4(l, NULL, NULL, SOCK_CLOEXEC);
        if (s < 0) { usleep(100000); continue; }
        pthread_mutex_lock(&g_input_lock);
        g_input = s;
        pthread_mutex_unlock(&g_input_lock);
        for (int32_t v; TEMP_FAILURE_RETRY(recv(s, &v, sizeof(v), MSG_WAITALL)) == (ssize_t)sizeof(v);) {
            pthread_mutex_lock(&g_lock);
            g_turn = ntohl(v) & 3;
            show(&g_last, -1, 0);
            pthread_mutex_unlock(&g_lock);
            tell_turned();
        }
        pthread_mutex_lock(&g_input_lock);
        g_input = -1;
        pthread_mutex_unlock(&g_input_lock);
        close(s);
    }
    return NULL;
}

/* ---- Calls from Java ---- */

static void *audio_thread(void *arg) { audio_main(2, (char *[]){"audio", arg, NULL}); return NULL; }
static void *camera_thread(void *arg) { camera_main(2, (char *[]){"camera", arg, NULL}); return NULL; }

static void start(void *(*f)(void *), void *arg) {
    pthread_t t;
    if (!pthread_create(&t, NULL, f, arg)) pthread_detach(t);
}

#define JAVA(type, name) JNIEXPORT type JNICALL Java_com_droidbox_app_Native_##name

JAVA(void, start)(JNIEnv *env, jclass c, jstring dir) {
    (*env)->GetJavaVM(env, &g_vm);
    g_native = (*env)->NewGlobalRef(env, c);
    g_turned = (*env)->GetStaticMethodID(env, c, "turned", "()V");
    const char *d = (*env)->GetStringUTFChars(env, dir, NULL);
    strlcpy(g_dir, d, sizeof(g_dir));
    (*env)->ReleaseStringUTFChars(env, dir, d);
    signal(SIGPIPE, SIG_IGN);
    int s = serve(DBX_DISPLAY_SOCKET, SOCK_SEQPACKET);
    if (s >= 0) start(display_thread, (void *)(intptr_t)s);
    s = serve(DBX_INPUT_SOCKET, SOCK_STREAM);
    if (s >= 0) start(input_thread, (void *)(intptr_t)s);
    start(audio_thread, g_dir);
    start(camera_thread, g_dir);
}

JAVA(void, surface)(JNIEnv *env, jclass c, jobject surface, jint width, jint height) {
    (void)c;
    set_surface(surface ? ANativeWindow_fromSurface(env, surface) : NULL, width, height);
}

/* A place in the window becomes one on the guest's screen. */
JAVA(void, touch)(JNIEnv *env, jclass c, jint action, jint id, jfloat x, jfloat y, jboolean more) {
    (void)env; (void)c;
    pthread_mutex_lock(&g_lock);
    int w, h;
    float k = upright(&w, &h);
    if (g_pixels) { /* they fill the window */
        x = x * w / g_width;
        y = y * h / g_height;
    } else {
        x = (x - (g_width - w * k) / 2) / k;
        y = (y - (g_height - h * k) / 2) / k;
    }
    pthread_mutex_unlock(&g_lock);
    if (!w) return;
    x = x < 0 ? 0 : x > w - 1 ? w - 1 : x;
    y = y < 0 ? 0 : y > h - 1 ? h - 1 : y;
    send_input((struct dbx_input){.type = DBX_TOUCH, .action = action, .code = id, .x = x, .y = y, .a = more});
}

JAVA(void, key)(JNIEnv *env, jclass c, jint action, jint code, jint scan, jint meta, jint repeat) {
    (void)env; (void)c;
    send_input((struct dbx_input){.type = DBX_KEY, .action = action, .code = code, .x = scan, .a = meta, .b = repeat});
}

/* How the guest's screen is turned, plus 4 if it is wide when it is not turned; -1 without a picture */
JAVA(jint, turn)(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    pthread_mutex_lock(&g_lock);
    int t = g_display >= 0 && g_last.width ? g_turn | (g_last.width > g_last.height) << 2 : -1;
    pthread_mutex_unlock(&g_lock);
    return t;
}

/* 0: nothing, 1: the guest runs, 2: and its picture is here */
JAVA(jint, state)(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    pthread_mutex_lock(&g_lock);
    int here = g_display >= 0 && g_last.width;
    pthread_mutex_unlock(&g_lock);
    if (here) return 2;
    char p[128];
    snprintf(p, sizeof(p), "%s/alive", g_dir);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    int runs = flock(fd, LOCK_SH | LOCK_NB) && errno == EWOULDBLOCK;
    close(fd);
    return runs;
}
