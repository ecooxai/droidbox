/* Loaded into the 64-bit media server from Google's image (see media64.sh). The guest's libaudioclient has a security fix that is
 * two months newer: AudioTrack got a string, the name of the app, as its last argument and inside the object, behind all that the
 * media server looks at itself. This has the old constructor, and room for the string. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { OLD_SIZE = 0x428, SIZE = 0x440 };

/* android::AudioTrack::AudioTrack(audio_stream_type_t, unsigned, audio_format_t, unsigned, unsigned long, audio_output_flags_t, callback, void *,
 * int, audio_session_t, transfer_type, audio_offload_info_t const *, unsigned, int, audio_attributes_t const *, bool, float, int[, std::string const &]) */
#define OLD _ZN7android10AudioTrackC1E19audio_stream_type_tj14audio_format_tjm20audio_output_flags_tPFviPvS4_ES4_i15audio_session_tNS0_13transfer_typeEPK20audio_offload_info_tjiPK18audio_attributes_tbfi
#define NEW _ZN7android10AudioTrackC1E19audio_stream_type_tj14audio_format_tjm20audio_output_flags_tPFviPvS4_ES4_i15audio_session_tNS0_13transfer_typeEPK20audio_offload_info_tjiPK18audio_attributes_tbfiRKNSt3__112basic_stringIcNSF_11char_traitsIcEENSF_9allocatorIcEEEE

void NEW(void *, int, unsigned, int, unsigned, size_t, int, void *, void *, int, int, int, const void *, unsigned, int, const void *, bool, float, int, const void *);

void OLD(void *track, int stream, unsigned rate, int format, unsigned channels, size_t frames, int flags, void *callback, void *user, int notify,
         int session, int transfer, const void *offload, unsigned uid, int pid, const void *attributes, bool reconnect, float speed, int port) {
    static const uint64_t none[3]; /* an empty std::string */
    NEW(track, stream, rate, format, channels, frames, flags, callback, user, notify, session, transfer, offload, uid, pid, attributes, reconnect, speed, port, none);
}

/* operator new */
void *_Znwm(size_t n) {
    void *p = malloc(n == OLD_SIZE ? SIZE : n ? n : 1);
    if (!p) abort();
    return p;
}

/* The guest's libmedia also knows one call more to the resource manager, which is in Google's older libresourcemanagerservice:
 * reclaimResourcesFromClientsPendingRemoval. There the call would run another function and crash, so it is refused here. */
typedef int32_t transact(void *binder, uint32_t code, const void *in, void *out);
typedef void *define(const char *name, void *create, void *destroy, transact *on);
enum { RECLAIM_PENDING = 8, UNKNOWN_TRANSACTION = -74 /* -EBADMSG, STATUS_UNKNOWN_TRANSACTION */ };
static transact *g_manager;

static int32_t manager(void *binder, uint32_t code, const void *in, void *out) {
    return code == RECLAIM_PENDING ? UNKNOWN_TRANSACTION : g_manager(binder, code, in, out);
}

void *AIBinder_Class_define(const char *name, void *create, void *destroy, transact *on) {
    define *next = (define *)dlsym(RTLD_NEXT, "AIBinder_Class_define");
    if (!next) abort();
    if (!strcmp(name, "android.media.IResourceManagerService")) { g_manager = on; on = manager; }
    return next(name, create, destroy, on);
}
