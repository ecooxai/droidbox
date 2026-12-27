/* droidbox: Android's screen in a window.
 *
 * usage: droidbox-window RUN_DIR
 *
 * Listens in RUN_DIR for the composer (frames as shared memory) and the input agent of the guest. */
#define _GNU_SOURCE
#include <SDL2/SDL.h>
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "droidbox_display.h"

enum { ACTION_DOWN = 0, ACTION_UP = 1, ACTION_MOVE = 2 };
enum { KEYCODE_HOME = 3, KEYCODE_BACK = 4 };
enum { META_SHIFT = 1, META_ALT = 2, META_CTRL = 0x1000, META_CAPS = 0x100000 };

/* Frames arrive on one thread and are drawn on the main one, which owns the window. */
static struct {
    pthread_mutex_t lock;
    unsigned char *pixels;
    size_t capacity;
    int width, height, stride, fresh;
} g_frame = {.lock = PTHREAD_MUTEX_INITIALIZER};

static Uint32 g_event; /* a frame has arrived, or the rotation has changed */
static _Atomic int g_rotation; /* quarter turns, as Android's Surface.ROTATION_* */
static int g_input_listen;
static int g_input = -1;
static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;

static int listen_on(const char *dir, const char *name, int type) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (snprintf(a.sun_path, sizeof(a.sun_path), "%s/%s", dir, name) >= (int)sizeof(a.sun_path)) {
        fprintf(stderr, "droidbox: %s is too long a path for a socket\n", dir);
        exit(1);
    }
    int s = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    unlink(a.sun_path);
    /* Only this directory's owner and the guest's system user reach it; RUN_DIR itself guards the way. */
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || chmod(a.sun_path, 0666) || listen(s, 4)) {
        perror(a.sun_path);
        exit(1);
    }
    return s;
}

/* --- frames -------------------------------------------------------------------------------- */

#define CACHED 8
struct mapping {
    dev_t dev;
    ino_t ino;
    void *at;
    size_t size;
    unsigned used;
};

static void *map_cached(struct mapping *cache, int fd, size_t size) {
    static unsigned clock;
    struct stat st;
    if (fstat(fd, &st) || (size_t)st.st_size < size) return NULL;
    struct mapping *oldest = &cache[0];
    for (int i = 0; i < CACHED; i++) {
        if (cache[i].at && cache[i].dev == st.st_dev && cache[i].ino == st.st_ino && cache[i].size >= size) {
            cache[i].used = ++clock;
            return cache[i].at;
        }
        if (cache[i].used < oldest->used) oldest = &cache[i];
    }
    void *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return NULL;
    if (oldest->at) munmap(oldest->at, oldest->size);
    *oldest = (struct mapping){st.st_dev, st.st_ino, p, size, ++clock};
    return p;
}

static int bytes_per_pixel(uint32_t format) { return format == 1 || format == 2 ? 4 : 0; }

static int take_frame(int sock, struct mapping *cache) {
    struct dbx_frame f;
    struct iovec io = {&f, sizeof(f)};
    union { char buf[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } u;
    struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
    ssize_t n = TEMP_FAILURE_RETRY(recvmsg(sock, &m, MSG_CMSG_CLOEXEC));
    int fd = -1;
    for (struct cmsghdr *h = n >= 0 ? CMSG_FIRSTHDR(&m) : NULL; h; h = CMSG_NXTHDR(&m, h))
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof(int));
    if (n != (ssize_t)sizeof(f) || f.magic != DBX_DISPLAY_MAGIC || fd < 0) {
        if (fd >= 0) close(fd);
        return -1;
    }
    int bpp = bytes_per_pixel(f.format);
    int ok = bpp && f.width && f.height && f.width <= 16384 && f.height <= 16384 && f.byte_stride <= 65536 &&
             f.byte_stride >= f.width * bpp && (uint64_t)f.byte_stride * f.height <= f.size;
    const unsigned char *src = ok ? map_cached(cache, fd, f.size) : NULL;
    close(fd);
    if (src) {
        size_t bytes = (size_t)f.byte_stride * f.height;
        pthread_mutex_lock(&g_frame.lock);
        if (g_frame.capacity < bytes) {
            free(g_frame.pixels);
            g_frame.pixels = malloc(bytes);
            g_frame.capacity = g_frame.pixels ? bytes : 0;
        }
        if (g_frame.pixels) {
            memcpy(g_frame.pixels, src, bytes);
            g_frame.width = (int)f.width;
            g_frame.height = (int)f.height;
            g_frame.stride = (int)f.byte_stride;
        }
        int wake = !g_frame.fresh;
        g_frame.fresh = 1;
        pthread_mutex_unlock(&g_frame.lock);
        if (wake) SDL_PushEvent(&(SDL_Event){.type = g_event});
    } else {
        fprintf(stderr, "droidbox: a frame of %ux%u, format %u cannot be shown\n", f.width, f.height, f.format);
    }
    struct dbx_frame_done done = {f.sequence};
    return send(sock, &done, sizeof(done), MSG_NOSIGNAL) == (ssize_t)sizeof(done) ? 0 : -1;
}

static void *display_thread(void *arg) {
    int listener = *(int *)arg;
    for (;;) {
        int s = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
        if (s < 0) continue;
        fprintf(stderr, "droidbox: Android's display is connected\n");
        struct mapping cache[CACHED] = {0};
        while (take_frame(s, cache) == 0) {}
        for (int i = 0; i < CACHED; i++)
            if (cache[i].at) munmap(cache[i].at, cache[i].size);
        close(s);
        fprintf(stderr, "droidbox: Android's display is gone\n");
    }
    return NULL;
}

/* --- input --------------------------------------------------------------------------------- */

static void *rotation_thread(void *arg) {
    int s = (int)(intptr_t)arg;
    int32_t v;
    while (TEMP_FAILURE_RETRY(recv(s, &v, sizeof(v), MSG_WAITALL)) == (ssize_t)sizeof(v)) {
        g_rotation = (int)(ntohl((uint32_t)v) & 3);
        SDL_PushEvent(&(SDL_Event){.type = g_event});
    }
    close(s);
    return NULL;
}

static void *input_thread(void *arg) {
    (void)arg;
    for (;;) {
        int s = accept4(g_input_listen, NULL, NULL, SOCK_CLOEXEC);
        if (s < 0) continue;
        pthread_mutex_lock(&g_input_lock);
        if (g_input >= 0) close(g_input);
        g_input = s;
        pthread_mutex_unlock(&g_input_lock);
        pthread_t t;
        int listening = dup(s); /* its thread ends when the guest closes the connection */
        if (listening >= 0 && pthread_create(&t, NULL, rotation_thread, (void *)(intptr_t)listening) == 0) pthread_detach(t);
        else if (listening >= 0) close(listening);
        fprintf(stderr, "droidbox: input is connected\n");
    }
    return NULL;
}

static void send_input(struct dbx_input in) {
    int32_t *v = (int32_t *)&in;
    for (size_t i = 0; i < sizeof(in) / 4; i++) v[i] = (int32_t)htonl((uint32_t)v[i]);
    pthread_mutex_lock(&g_input_lock);
    if (g_input >= 0 && send(g_input, &in, sizeof(in), MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof(in)) {
        close(g_input);
        g_input = -1;
    }
    pthread_mutex_unlock(&g_input_lock);
}

static int android_key(SDL_Scancode s) {
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return 29 + (s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return 8 + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F2 && s <= SDL_SCANCODE_F12) return 132 + (s - SDL_SCANCODE_F2);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return 145 + (s - SDL_SCANCODE_KP_1);
    switch (s) {
    case SDL_SCANCODE_KP_0: return 144;
    case SDL_SCANCODE_KP_DIVIDE: return 154;
    case SDL_SCANCODE_KP_MULTIPLY: return 155;
    case SDL_SCANCODE_KP_MINUS: return 156;
    case SDL_SCANCODE_KP_PLUS: return 157;
    case SDL_SCANCODE_KP_PERIOD: return 158;
    case SDL_SCANCODE_0: return 7;
    case SDL_SCANCODE_RETURN: return 66;
    case SDL_SCANCODE_KP_ENTER: return 160;
    case SDL_SCANCODE_ESCAPE: return KEYCODE_BACK;
    case SDL_SCANCODE_F1: return KEYCODE_HOME;
    case SDL_SCANCODE_BACKSPACE: return 67;
    case SDL_SCANCODE_DELETE: return 112;
    case SDL_SCANCODE_TAB: return 61;
    case SDL_SCANCODE_SPACE: return 62;
    case SDL_SCANCODE_MINUS: return 69;
    case SDL_SCANCODE_EQUALS: return 70;
    case SDL_SCANCODE_LEFTBRACKET: return 71;
    case SDL_SCANCODE_RIGHTBRACKET: return 72;
    case SDL_SCANCODE_BACKSLASH: return 73;
    case SDL_SCANCODE_SEMICOLON: return 74;
    case SDL_SCANCODE_APOSTROPHE: return 75;
    case SDL_SCANCODE_GRAVE: return 68;
    case SDL_SCANCODE_COMMA: return 55;
    case SDL_SCANCODE_PERIOD: return 56;
    case SDL_SCANCODE_SLASH: return 76;
    case SDL_SCANCODE_UP: return 19;
    case SDL_SCANCODE_DOWN: return 20;
    case SDL_SCANCODE_LEFT: return 21;
    case SDL_SCANCODE_RIGHT: return 22;
    case SDL_SCANCODE_HOME: return 122;
    case SDL_SCANCODE_END: return 123;
    case SDL_SCANCODE_PAGEUP: return 92;
    case SDL_SCANCODE_PAGEDOWN: return 93;
    case SDL_SCANCODE_INSERT: return 124;
    case SDL_SCANCODE_LSHIFT: return 59;
    case SDL_SCANCODE_RSHIFT: return 60;
    case SDL_SCANCODE_LALT: return 57;
    case SDL_SCANCODE_RALT: return 58;
    case SDL_SCANCODE_LCTRL: return 113;
    case SDL_SCANCODE_RCTRL: return 114;
    case SDL_SCANCODE_CAPSLOCK: return 115;
    case SDL_SCANCODE_VOLUMEUP: return 24;
    case SDL_SCANCODE_VOLUMEDOWN: return 25;
    default: return 0;
    }
}

/* The physical key as Linux numbers it. Web games read this one (KeyboardEvent.code), not the letter.
 * SDL numbers keys as USB does; the table is Linux's own USB table. */
static int linux_key(SDL_Scancode s) {
    static const unsigned char keys[] = {
        0,  0,  0,  0,  30, 48, 46, 32, 18, 33, 34, 35, 23,  36,  37,  38,  50,  49,  24, 25, 16,
        19, 31, 20, 22, 47, 17, 45, 21, 44, 2,  3,  4,  5,   6,   7,   8,   9,   10,  11, 28, 1,
        14, 15, 57, 12, 13, 26, 27, 43, 43, 39, 40, 41, 51,  52,  53,  58,  59,  60,  61, 62, 63,
        64, 65, 66, 67, 68, 87, 88, 99, 70, 119, 110, 102, 104, 111, 107, 109, 106, 105, 108, 103,
        69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71,  72,  73,  82,  83,  86};
    static const unsigned char modifiers[] = {29, 42, 56, 125, 97, 54, 100, 126};
    if (s >= SDL_SCANCODE_LCTRL && s <= SDL_SCANCODE_RGUI) return modifiers[s - SDL_SCANCODE_LCTRL];
    return (size_t)s < sizeof(keys) ? keys[s] : 0;
}

static int android_meta(Uint16 m) {
    return (m & KMOD_SHIFT ? META_SHIFT : 0) | (m & KMOD_ALT ? META_ALT : 0) | (m & KMOD_CTRL ? META_CTRL : 0) |
           (m & KMOD_CAPS ? META_CAPS : 0);
}

static void press(int key) {
    send_input((struct dbx_input){.type = DBX_KEY, .action = ACTION_DOWN, .code = key});
    send_input((struct dbx_input){.type = DBX_KEY, .action = ACTION_UP, .code = key});
}

/* --- the window ---------------------------------------------------------------------------- */

/* The window takes the shape of a turned screen, unless the user has it full screen or maximised. */
static void turn_window(SDL_Window *w) {
    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED)) return;
    static int before_w, before_h, made_w, made_h; /* the size before the last turn, and the one it was given */
    int ww, wh;
    SDL_Rect usable = {0, 0, 1280, 720};
    SDL_GetWindowSize(w, &ww, &wh);
    SDL_GetDisplayUsableBounds(SDL_max(SDL_GetWindowDisplayIndex(w), 0), &usable);
    double s = SDL_min(1.0, SDL_min(usable.w * 0.9 / wh, usable.h * 0.9 / ww));
    int w2 = (int)(wh * s), h2 = (int)(ww * s);
    if (ww == made_w && wh == made_h) w2 = before_w, h2 = before_h; /* not resized since: as it was */
    before_w = ww;
    before_h = wh;
    made_w = w2;
    made_h = h2;
    SDL_SetWindowSize(w, w2, h2);
    SDL_SetWindowPosition(w, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

/* Where the picture is in the window: as large as fits, in its own proportions. */
static SDL_Rect picture(SDL_Window *w, int gw, int gh) {
    int ww, wh;
    SDL_GetWindowSize(w, &ww, &wh);
    if (!gw || !gh) return (SDL_Rect){0, 0, ww, wh};
    double s = SDL_min((double)ww / gw, (double)wh / gh);
    int pw = SDL_max(1, (int)(gw * s)), ph = SDL_max(1, (int)(gh * s));
    return (SDL_Rect){(ww - pw) / 2, (wh - ph) / 2, pw, ph};
}

static int software_gl(void) {
    const unsigned char *(*get)(unsigned) = (const unsigned char *(*)(unsigned))SDL_GL_GetProcAddress("glGetString");
    const char *name = SDL_GL_GetCurrentContext() && get ? (const char *)get(0x1F01 /* GL_RENDERER */) : NULL;
    return name && (strstr(name, "llvmpipe") || strstr(name, "softpipe") || strstr(name, "SwiftShader"));
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s RUN_DIR\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "droidbox: %s\n", SDL_GetError());
        return 1;
    }
    g_event = SDL_RegisterEvents(1);
    SDL_Rect usable = {0, 0, 1280, 720};
    SDL_GetDisplayUsableBounds(0, &usable);
    int w = SDL_min(1280, usable.w * 9 / 10), h = w * 9 / 16;
    SDL_Window *window = SDL_CreateWindow("droidbox", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                                          SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED) : NULL;
    if (renderer && software_gl()) {
        /* Emulated OpenGL (llvmpipe) costs most of a core for one picture; copying it does not. */
        SDL_DestroyRenderer(renderer);
        renderer = NULL;
        SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
    }
    if (window && !renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer) {
        fprintf(stderr, "droidbox: %s\n", SDL_GetError());
        return 1;
    }
    SDL_RendererInfo info;
    SDL_GetRendererInfo(renderer, &info);
    fprintf(stderr, "droidbox: window on %s, drawn with %s\n", SDL_GetCurrentVideoDriver(), info.name);

    int display_listen = listen_on(argv[1], DBX_DISPLAY_SOCKET, SOCK_SEQPACKET);
    g_input_listen = listen_on(argv[1], DBX_INPUT_SOCKET, SOCK_STREAM);
    pthread_t t;
    pthread_create(&t, NULL, display_thread, &display_listen);
    pthread_create(&t, NULL, input_thread, NULL);

    SDL_Texture *texture = NULL;
    int fw = 0, fh = 0, rotation = 0, touching = 0, frames = 0;
    Uint32 counted = SDL_GetTicks();
    for (SDL_Event e; SDL_WaitEvent(&e);) {
        int redraw = 0;
        int side = rotation & 1, gw = side ? fh : fw, gh = side ? fw : fh; /* the screen as Android sees it */
        SDL_Rect p = picture(window, gw, gh);
#define GX(v) SDL_clamp(((v) - p.x) * gw / p.w, 0, SDL_max(gw - 1, 0))
#define GY(v) SDL_clamp(((v) - p.y) * gh / p.h, 0, SDL_max(gh - 1, 0))
        if (e.type == SDL_QUIT) break;
        if (e.type == g_event) {
            pthread_mutex_lock(&g_frame.lock);
            if (fw != g_frame.width || fh != g_frame.height) {
                if (texture) SDL_DestroyTexture(texture);
                fw = g_frame.width;
                fh = g_frame.height;
                texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, fw, fh);
                if (texture) SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
            }
            if (texture && g_frame.fresh) SDL_UpdateTexture(texture, NULL, g_frame.pixels, g_frame.stride);
            frames += g_frame.fresh;
            g_frame.fresh = 0;
            pthread_mutex_unlock(&g_frame.lock);
            int turned = g_rotation;
            if ((turned ^ rotation) & 1) turn_window(window);
            rotation = turned;
            redraw = 1;
        } else if (e.type == SDL_WINDOWEVENT) {
            redraw = 1;
        } else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
            int down = e.type == SDL_MOUSEBUTTONDOWN;
            int inside = SDL_PointInRect(&(SDL_Point){e.button.x, e.button.y}, &p);
            if (e.button.button == SDL_BUTTON_LEFT && (down ? inside : touching)) {
                touching = down;
                SDL_CaptureMouse(down);
                send_input((struct dbx_input){.type = DBX_TOUCH, .action = down ? ACTION_DOWN : ACTION_UP,
                                              .x = GX(e.button.x), .y = GY(e.button.y)});
            } else if (down && e.button.button == SDL_BUTTON_RIGHT) {
                press(KEYCODE_BACK);
            } else if (down && e.button.button == SDL_BUTTON_MIDDLE) {
                press(KEYCODE_HOME);
            }
        } else if (e.type == SDL_MOUSEMOTION && touching) {
            send_input((struct dbx_input){.type = DBX_TOUCH, .action = ACTION_MOVE,
                                          .x = GX(e.motion.x), .y = GY(e.motion.y)});
        } else if (e.type == SDL_MOUSEWHEEL) {
            int mx, my;
            SDL_GetMouseState(&mx, &my);
            send_input((struct dbx_input){.type = DBX_SCROLL, .x = GX(mx), .y = GY(my),
                                          .a = (int)(e.wheel.preciseX * 120), .b = (int)(e.wheel.preciseY * 120)});
        } else if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && e.key.keysym.scancode == SDL_SCANCODE_F11) {
            if (e.type == SDL_KEYDOWN && !e.key.repeat)
                SDL_SetWindowFullscreen(window, SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP
                                                    ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        } else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
            int key = android_key(e.key.keysym.scancode);
            if (key)
                send_input((struct dbx_input){.type = DBX_KEY, .code = key, .x = linux_key(e.key.keysym.scancode),
                                              .action = e.type == SDL_KEYDOWN ? ACTION_DOWN : ACTION_UP,
                                              .a = android_meta(e.key.keysym.mod), .b = e.key.repeat});
        }
        if (redraw) {
            side = rotation & 1;
            p = picture(window, side ? fh : fw, side ? fw : fh);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            if (texture && !rotation) SDL_RenderCopy(renderer, texture, NULL, &p);
            if (texture && rotation) {
                /* Android turns the drawing clockwise on the panel; this turns it back, around the middle. */
                SDL_Rect r = side ? (SDL_Rect){p.x + (p.w - p.h) / 2, p.y + (p.h - p.w) / 2, p.h, p.w} : p;
                SDL_RenderCopyEx(renderer, texture, NULL, &r, rotation * -90.0, NULL, SDL_FLIP_NONE);
            }
            SDL_RenderPresent(renderer);
        }
        Uint32 now = SDL_GetTicks();
        if (now - counted >= 1000) {
            if (getenv("DROIDBOX_FPS")) fprintf(stderr, "droidbox: %.1f fps\n", frames * 1000.0 / (now - counted));
            frames = 0;
            counted = now;
        }
    }
    SDL_Quit();
    return 0;
}
