#pragma once
#include <android/log.h>
#include <stdint.h>
#include <system/camera_metadata.h>

#include "droidbox_camera.h"

#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "camera.droidbox", __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "camera.droidbox", __VA_ARGS__)
#define SOCKET_PATH "/dev/droidbox/" DBX_CAMERA_SOCKET

enum { FORMAT_BLOB = 0x21, FORMAT_PRIVATE = 0x22, FORMAT_YUV = 0x23, FORMAT_YV12 = 0x32315659 };

/* characteristics.c */
/* Pictures a second for a size, 0: not offered */
uint32_t camera_fps(const struct dbx_camera_info *c, uint32_t w, uint32_t h);
camera_metadata_t *camera_characteristics(const struct dbx_camera_info *c, int front);
camera_metadata_t *camera_default_request(const struct dbx_camera_info *c, int template);
/* What a request's picture reports: the request's own settings, and the state of the camera. */
camera_metadata_t *camera_result(const camera_metadata_t *settings, int64_t time_ns);
