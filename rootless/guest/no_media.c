/* In the place of a media server that is a 32-bit program, which the engine has no side for. Android and its apps wait
   for the server's names without end, and its clients use what they get without a look: so all of its objects are there
   and refuse each request. Android then plays no sound or video files by itself; apps with their own player, such as
   browsers, and those that use MediaCodec or AudioTrack work. */
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>

enum { INVALID_OPERATION = -38 };
enum { PLAYER = 1, RECORDER, METADATA, CODEC_LIST = 7 }; /* what IMediaPlayerService gives out, by the number of the request */

static AIBinder_Class *g_kind[4];

static void *create(void *x) { return x; }
static void destroy(void *x) { (void)x; }

static binder_status_t refuse(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)code; (void)in;
    return AParcel_writeInt32(out, INVALID_OPERATION);
}
static binder_status_t give(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    if (code == CODEC_LIST) return AParcel_writeStrongBinder(out, NULL); /* the client makes its own */
    if (code < PLAYER || code > METADATA) return refuse(b, code, in, out);
    AIBinder *o = AIBinder_new(g_kind[code], NULL);
    binder_status_t r = AParcel_writeStrongBinder(out, o);
    AIBinder_decStrong(o);
    return r;
}
static binder_status_t accept_all(AIBinder *b, transaction_code_t code, const AParcel *in, AParcel *out) {
    (void)b; (void)code; (void)in;
    binder_status_t r = AParcel_writeInt32(out, 0); /* no exception */
    return r ? r : AParcel_writeInt32(out, 0); /* false, where it asks for something */
}

int main(void) {
    void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    binder_status_t (*add)(AIBinder *, const char *) = dlsym(lib, "AServiceManager_addService");
    bool (*threads)(uint32_t) = dlsym(lib, "ABinderProcess_setThreadPoolMaxThreadCount");
    void (*join)(void) = dlsym(lib, "ABinderProcess_joinThreadPool");
    if (!add || !threads || !join) return fprintf(stderr, "%s\n", dlerror()), 1;
    threads(0);
    g_kind[PLAYER] = AIBinder_Class_define("android.media.IMediaPlayer", create, destroy, refuse);
    g_kind[RECORDER] = AIBinder_Class_define("android.media.IMediaRecorder", create, destroy, refuse);
    g_kind[METADATA] = AIBinder_Class_define("android.media.IMediaMetadataRetriever", create, destroy, refuse);
    AIBinder *media = AIBinder_new(AIBinder_Class_define("android.media.IMediaPlayerService", create, destroy, give), NULL);
    AIBinder *resources = AIBinder_new(AIBinder_Class_define("android.media.IResourceManagerService", create, destroy, accept_all), NULL);
    if (add(media, "media.player") || add(resources, "media.resource_manager")) return 1;
    join();
    return 1;
}
