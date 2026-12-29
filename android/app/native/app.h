#pragma once
#include <android/log.h>
#include <sys/socket.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "droidbox", __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "droidbox", __VA_ARGS__)

/* Both listen in the directory argv[1], and do not return. */
int audio_main(int argc, char **argv);
int camera_main(int argc, char **argv);
/* Listens on a socket in the folder that the guest sees. */
int serve(const char *name, int type);
