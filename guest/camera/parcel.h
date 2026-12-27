/* Stable AIDL by hand: what the generated code would do, as far as the camera needs it. */
#pragma once
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdlib.h>

/* Part of libbinder_ndk for vendor code; its headers are only for C++. */
void AIBinder_markVintfStability(AIBinder *binder);
binder_exception_t AServiceManager_addService(AIBinder *binder, const char *instance);
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t threads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);

#define CALL(n) (FIRST_CALL_TRANSACTION + (n))
#define CALL_VERSION CALL(16777214)
#define CALL_HASH CALL(16777213)

/* A parcelable: "not null", its size, its fields. */
static inline int32_t put_begin(AParcel *p) {
    AParcel_writeInt32(p, 1);
    int32_t at = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    return at;
}

static inline void put_end(AParcel *p, int32_t at) {
    int32_t end = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, at);
    AParcel_writeInt32(p, end - at);
    AParcel_setDataPosition(p, end);
}

/* Returns where it ends, 0 for null, or -1. Newer senders may have added fields: finish with get_end(). */
static inline int32_t get_begin(const AParcel *p) {
    int32_t there = 0, size = 0, at;
    if (AParcel_readInt32(p, &there)) return -1;
    if (!there) return 0;
    at = AParcel_getDataPosition(p);
    if (AParcel_readInt32(p, &size) || size < 4 || size > AParcel_getDataSize(p) - at) return -1;
    return at + size;
}

static inline int get_end(const AParcel *p, int32_t end) { return AParcel_setDataPosition(p, end) ? -1 : 0; }

struct bytes {
    int8_t *data;
    int32_t size;
};

static inline bool bytes_room(void *to, int32_t n, int8_t **out) {
    struct bytes *b = to;
    if (n < 0) return true;
    b->data = malloc(n + 1);
    b->size = b->data ? n : 0;
    *out = b->data;
    return b->data != NULL;
}

static inline bool string_room(void *to, int32_t n, char **out) {
    if (n < 0) return true;
    *(char **)to = *out = malloc(n + 1);
    return *out != NULL;
}
