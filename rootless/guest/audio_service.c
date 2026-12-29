/* The guest's audio service. Android 11's own is a 32-bit program, which the engine has no side for; the libraries it
   offers are there for 64 bits too, and all it does is to register them. */
#include <signal.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct string { size_t capacity, size; const char *data; }; /* libc++'s, for text of more than 22 bytes */
static struct string text(const char *s) { return (struct string){(strlen(s) + 16) & ~15ul | 1, strlen(s), s}; }

static void *symbol(void *lib, const char *name) {
    void *p = dlsym(lib, name);
    if (!p) fprintf(stderr, "%s\n", dlerror());
    return p;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN); // "dumpsys | head" must not end it
    const char *kind[][2] = {
        {"android.hardware.audio@6.0.so", "android.hardware.audio@6.0::IDevicesFactory"},
        {"android.hardware.audio.effect@6.0.so", "android.hardware.audio.effect@6.0::IEffectsFactory"},
    };
    void *hidl = dlopen("libhidlbase.so", RTLD_NOW);
    if (!hidl) return fprintf(stderr, "%s\n", dlerror()), 1;
    void (*threads)(size_t, bool) = symbol(hidl, "_ZN7android8hardware22configureRpcThreadpoolEmb");
    void (*serve)(void) = symbol(hidl, "_ZN7android8hardware17joinRpcThreadpoolEv");
    int (*offer)(const struct string *, const struct string *, const struct string *) = symbol(hidl,
        "_ZN7android8hardware40registerPassthroughServiceImplementationERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_S9_");
    if (!threads || !serve || !offer) return 1;
    threads(16, true);
    const char *called = "default";
    int kinds = 2;
    if (argc == 4) kinds = 1, kind[0][0] = argv[1], kind[0][1] = argv[2], called = argv[3]; /* another service: library, interface, name */
    struct string name = {0};
    if (strlen(called) > 22) return 1;
    ((char *)&name)[0] = strlen(called) << 1; /* a short one is in place, after its size */
    memcpy((char *)&name + 1, called, strlen(called));
    for (int i = 0; i < kinds; i++) {
        struct string s = text(kind[i][1]);
        if (!dlopen(kind[i][0], RTLD_NOW)) fprintf(stderr, "%s\n", dlerror());
        int bad = offer(&s, &s, &name);
        if (bad) return fprintf(stderr, "%s: error %d\n", kind[i][1], bad), 1;
    }
    serve();
    return 1;
}
