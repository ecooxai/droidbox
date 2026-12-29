/* The guest's store of the older kind of video and audio codecs, without which Android 11 finds none of the newer kind
   either. Its own program is a 32-bit one, which the engine has no side for; the libraries are there for 64 bits too. */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* libc++'s string, for text of more than 22 bytes or in place, and its vector */
struct string { union { struct { size_t capacity, size; const char *data; }; char small[24]; }; };
struct vector { struct string *begin, *end, *room; };

static struct string text(const char *s) {
    struct string t = {0};
    size_t n = strlen(s);
    if (n > 22) { t.capacity = (n + 16) & ~15ul | 1; t.size = n; t.data = s; }
    else { t.small[0] = n << 1; memcpy(t.small + 1, s, n); }
    return t;
}

static void *symbol(void *lib, const char *name) {
    void *p = dlsym(lib, name);
    if (!p) { fprintf(stderr, "%s\n", dlerror()); exit(1); }
    return p;
}

int main(void) {
    void *hidl = dlopen("libhidlbase.so", RTLD_NOW), *kinds = dlopen("android.hardware.media.omx@1.0.so", RTLD_NOW),
         *omx = dlopen("libstagefright_omx.so", RTLD_NOW);
    if (!hidl || !kinds || !omx) return fprintf(stderr, "%s\n", dlerror()), 1;
    void (*threads)(size_t, bool) = symbol(hidl, "_ZN7android8hardware22configureRpcThreadpoolEmb");
    void (*serve)(void) = symbol(hidl, "_ZN7android8hardware17joinRpcThreadpoolEv");
    void (*make_omx)(void *) = symbol(omx, "_ZN7android8hardware5media3omx4V1_014implementation3OmxC1Ev");
    void (*make_store)(void *, void *const *, const char *, const struct vector *, const struct vector *, const char *) = symbol(omx,
        "_ZN7android8hardware5media3omx4V1_014implementation8OmxStoreC1ERKNS_2spINS3_4IOmxEEEPKcRKNSt3__16vectorINSD_12basic_stringIcNSD_11char_traitsIcEENSD_9allocatorIcEEEENSI_ISK_EEEESO_SC_");
    int (*offer_omx)(void *, const struct string *) = symbol(kinds,
        "_ZN7android8hardware5media3omx4V1_04IOmx17registerAsServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEE");
    int (*offer_store)(void *, const struct string *) = symbol(kinds,
        "_ZN7android8hardware5media3omx4V1_09IOmxStore17registerAsServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEE");
    threads(16, true);
    struct string name = text("default"), dirs[] = {text("/odm/etc"), text("/vendor/etc"), text("/etc")},
        files[] = {text("media_codecs.xml"), text("media_codecs_performance.xml")};
    struct vector in = {dirs, dirs + 3, dirs + 3}, of = {files, files + 2, files + 2};
    enum { ENOUGH = 8192 }; /* for either object; they stay */
    void *o = calloc(1, ENOUGH), *store = calloc(1, ENOUGH);
    make_omx(o);
    int bad = offer_omx(o, &name);
    if (!bad) { make_store(store, &o, "default", &in, &of, "/data/misc/media/media_codecs_profiling_results.xml"); bad = offer_store(store, &name); }
    if (bad) return fprintf(stderr, "error %d\n", bad), 1;
    serve();
    return 1;
}
