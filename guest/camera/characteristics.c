/* What Android is told about a host camera: an automatic one with fixed focus and without a flash. */
#include <string.h>

#include "camera.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define U8(m, tag, ...) add(m, tag, (const uint8_t[]){__VA_ARGS__}, COUNT(((const uint8_t[]){__VA_ARGS__})))
#define I32(m, tag, ...) add(m, tag, (const int32_t[]){__VA_ARGS__}, COUNT(((const int32_t[]){__VA_ARGS__})))
#define I64(m, tag, ...) add(m, tag, (const int64_t[]){__VA_ARGS__}, COUNT(((const int64_t[]){__VA_ARGS__})))
#define FLOAT(m, tag, ...) add(m, tag, (const float[]){__VA_ARGS__}, COUNT(((const float[]){__VA_ARGS__})))

static const uint32_t usual[][2] = {{1920, 1080}, {1280, 960}, {1280, 720}, {1024, 768}, {800, 600},
                                    {640, 480},   {640, 360},  {352, 288},  {320, 240},  {176, 144}};
#define MAX_SIZES (COUNT(usual) + DBX_CAMERA_MODES)

static void add(camera_metadata_t *m, uint32_t tag, const void *data, size_t n) {
    camera_metadata_entry_t e;
    int r = find_camera_metadata_entry(m, tag, &e) ? add_camera_metadata_entry(m, tag, data, n)
                                                   : update_camera_metadata_entry(m, e.index, data, n, NULL);
    if (r) ALOGE("no room for camera setting %x", tag);
}

/* The host takes the smallest mode that covers the size, best at 30 pictures a second. */
uint32_t camera_fps(const struct dbx_camera_info *c, uint32_t w, uint32_t h) {
    uint32_t best = 0;
    for (uint32_t i = 0; i < c->modes; i++)
        if (c->mode[i].width >= w && c->mode[i].height >= h && c->mode[i].fps > best) best = c->mode[i].fps;
    return best > 30 ? 30 : best;
}

static int sizes(const struct dbx_camera_info *c, uint32_t out[][2]) {
    int n = 0;
    for (uint32_t i = 0; i < c->modes + COUNT(usual); i++) {
        uint32_t w = i < c->modes ? c->mode[i].width : usual[i - c->modes][0],
                 h = i < c->modes ? c->mode[i].height : usual[i - c->modes][1];
        int j = 0;
        while (j < n && (out[j][0] != w || out[j][1] != h)) j++;
        if (j == n && camera_fps(c, w, h)) out[n][0] = w, out[n++][1] = h;
    }
    return n;
}

camera_metadata_t *camera_characteristics(const struct dbx_camera_info *c, int front) {
    static const int32_t formats[] = {FORMAT_PRIVATE, FORMAT_YUV, FORMAT_BLOB};
    static const int32_t request_keys[] = {
        ANDROID_COLOR_CORRECTION_ABERRATION_MODE, ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_CAPTURE_INTENT, ANDROID_CONTROL_EFFECT_MODE, ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_SCENE_MODE, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, ANDROID_FLASH_MODE,
        ANDROID_JPEG_ORIENTATION, ANDROID_JPEG_QUALITY, ANDROID_JPEG_THUMBNAIL_QUALITY,
        ANDROID_JPEG_THUMBNAIL_SIZE, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_SCALER_CROP_REGION, ANDROID_STATISTICS_FACE_DETECT_MODE};
    static const int32_t state_keys[] = {
        ANDROID_CONTROL_AE_STATE, ANDROID_CONTROL_AF_STATE, ANDROID_CONTROL_AWB_STATE, ANDROID_FLASH_STATE,
        ANDROID_LENS_FOCAL_LENGTH, ANDROID_LENS_STATE, ANDROID_REQUEST_PIPELINE_DEPTH, ANDROID_SENSOR_TIMESTAMP,
        ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
        ANDROID_STATISTICS_SCENE_FLICKER};
    camera_metadata_t *m = allocate_camera_metadata(120, 24576);
    if (!m) return NULL;

    uint32_t size[MAX_SIZES][2];
    int n = sizes(c, size);
    int32_t streams[MAX_SIZES * 3 * 4];
    int64_t frames[MAX_SIZES * 3 * 4], stalls[MAX_SIZES * 3 * 4], longest = 0;
    uint32_t w = c->mode[0].width, h = c->mode[0].height;
    int k = 0;
    for (size_t f = 0; f < COUNT(formats); f++)
        for (int i = 0; i < n; i++, k += 4) {
            int64_t ns = 1000000000LL / camera_fps(c, size[i][0], size[i][1]);
            if (ns > longest) longest = ns;
            memcpy(&streams[k], ((int32_t[]){formats[f], size[i][0], size[i][1],
                                             ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT}), 16);
            memcpy(&frames[k], ((int64_t[]){formats[f], size[i][0], size[i][1], ns}), 32);
            memcpy(&stalls[k], ((int64_t[]){formats[f], size[i][0], size[i][1], formats[f] == FORMAT_BLOB ? ns : 0}), 32);
        }
    add(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streams, k);
    add(m, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, frames, k);
    add(m, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls, k);
    FLOAT(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 4);
    U8(m, ANDROID_SCALER_CROPPING_TYPE, ANDROID_SCALER_CROPPING_TYPE_FREEFORM);

    U8(m, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED);
    U8(m, ANDROID_LENS_FACING, front ? ANDROID_LENS_FACING_FRONT : ANDROID_LENS_FACING_BACK);
    FLOAT(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, 3.6f);
    FLOAT(m, ANDROID_LENS_INFO_AVAILABLE_APERTURES, 2.0f);
    FLOAT(m, ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES, 0);
    FLOAT(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, 0);
    FLOAT(m, ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, 0);
    U8(m, ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF);
    U8(m, ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED);

    I32(m, ANDROID_SENSOR_ORIENTATION, c->orientation % 360);
    I32(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, 0, 0, w, h);
    I32(m, ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, 0, 0, w, h);
    I32(m, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, w, h);
    FLOAT(m, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, 4.8f, 4.8f * h / w);
    U8(m, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN);
    I64(m, ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, longest > 200000000 ? longest : 200000000);
    I32(m, ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, ANDROID_SENSOR_TEST_PATTERN_MODE_OFF);

    U8(m, ANDROID_FLASH_INFO_AVAILABLE, ANDROID_FLASH_INFO_AVAILABLE_FALSE);
    U8(m, ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF);
    U8(m, ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, ANDROID_NOISE_REDUCTION_MODE_OFF);
    U8(m, ANDROID_EDGE_AVAILABLE_EDGE_MODES, ANDROID_EDGE_MODE_OFF);
    U8(m, ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES, ANDROID_HOT_PIXEL_MODE_OFF);
    U8(m, ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, ANDROID_STATISTICS_FACE_DETECT_MODE_OFF);
    U8(m, ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF);
    U8(m, ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    I32(m, ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, 0);

    int32_t fps = camera_fps(c, 640, 480);
    if (!fps) fps = camera_fps(c, 2, 2);
    U8(m, ANDROID_CONTROL_AVAILABLE_MODES, ANDROID_CONTROL_MODE_AUTO);
    U8(m, ANDROID_CONTROL_AVAILABLE_SCENE_MODES, ANDROID_CONTROL_SCENE_MODE_DISABLED);
    U8(m, ANDROID_CONTROL_AVAILABLE_EFFECTS, ANDROID_CONTROL_EFFECT_MODE_OFF);
    U8(m, ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    U8(m, ANDROID_CONTROL_AE_AVAILABLE_MODES, ANDROID_CONTROL_AE_MODE_ON);
    U8(m, ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    I32(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fps > 1 ? fps / 2 : 1, fps, fps, fps);
    I32(m, ANDROID_CONTROL_AE_COMPENSATION_RANGE, 0, 0);
    add(m, ANDROID_CONTROL_AE_COMPENSATION_STEP, &(camera_metadata_rational_t){0, 1}, 1);
    U8(m, ANDROID_CONTROL_AE_LOCK_AVAILABLE, ANDROID_CONTROL_AE_LOCK_AVAILABLE_FALSE);
    U8(m, ANDROID_CONTROL_AF_AVAILABLE_MODES, ANDROID_CONTROL_AF_MODE_OFF);
    U8(m, ANDROID_CONTROL_AWB_AVAILABLE_MODES, ANDROID_CONTROL_AWB_MODE_AUTO);
    U8(m, ANDROID_CONTROL_AWB_LOCK_AVAILABLE, ANDROID_CONTROL_AWB_LOCK_AVAILABLE_FALSE);
    I32(m, ANDROID_CONTROL_MAX_REGIONS, 0, 0, 0);

    I32(m, ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, 0, 0, 160, 120, 240, 180, 256, 144, 320, 180, 320, 240);
    I32(m, ANDROID_JPEG_MAX_SIZE, w * h * 3 / 2 + 131072);

    I32(m, ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, 0, 3, 1);
    I32(m, ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, 0);
    I32(m, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, 1);
    U8(m, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, 4);
    U8(m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE);
    I32(m, ANDROID_SYNC_MAX_LATENCY, ANDROID_SYNC_MAX_LATENCY_UNKNOWN);

    int32_t keys[128];
    add(m, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, request_keys, COUNT(request_keys));
    memcpy(keys, request_keys, sizeof(request_keys));
    memcpy(keys + COUNT(request_keys), state_keys, sizeof(state_keys));
    add(m, ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, keys, COUNT(request_keys) + COUNT(state_keys));
    size_t count = get_camera_metadata_entry_count(m);
    for (size_t i = 0; i < count; i++) {
        camera_metadata_ro_entry_t e;
        get_camera_metadata_ro_entry(m, i, &e);
        keys[i] = e.tag;
    }
    keys[count] = ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS;
    add(m, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, keys, count + 1);
    sort_camera_metadata(m);
    return m;
}

camera_metadata_t *camera_default_request(const struct dbx_camera_info *c, int template) {
    /* PREVIEW, STILL_CAPTURE, VIDEO_RECORD, VIDEO_SNAPSHOT have the numbers of the matching intents. */
    if (template < 1 || template > 4) return NULL;
    camera_metadata_t *m = allocate_camera_metadata(48, 512);
    if (!m) return NULL;
    int32_t fps = camera_fps(c, 640, 480);
    if (!fps) fps = camera_fps(c, 2, 2);
    U8(m, ANDROID_COLOR_CORRECTION_ABERRATION_MODE, ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF);
    U8(m, ANDROID_CONTROL_CAPTURE_INTENT, template);
    U8(m, ANDROID_CONTROL_MODE, ANDROID_CONTROL_MODE_AUTO);
    U8(m, ANDROID_CONTROL_SCENE_MODE, ANDROID_CONTROL_SCENE_MODE_DISABLED);
    U8(m, ANDROID_CONTROL_EFFECT_MODE, ANDROID_CONTROL_EFFECT_MODE_OFF);
    U8(m, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    U8(m, ANDROID_CONTROL_AE_MODE, ANDROID_CONTROL_AE_MODE_ON);
    U8(m, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_LOCK_OFF);
    U8(m, ANDROID_CONTROL_AE_ANTIBANDING_MODE, ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    U8(m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    I32(m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, 0);
    I32(m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, template == 3 || fps < 2 ? fps : fps / 2, fps);
    U8(m, ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_OFF);
    U8(m, ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE);
    U8(m, ANDROID_CONTROL_AWB_MODE, ANDROID_CONTROL_AWB_MODE_AUTO);
    U8(m, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_LOCK_OFF);
    U8(m, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
    U8(m, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF);
    U8(m, ANDROID_NOISE_REDUCTION_MODE, ANDROID_NOISE_REDUCTION_MODE_OFF);
    U8(m, ANDROID_STATISTICS_FACE_DETECT_MODE, ANDROID_STATISTICS_FACE_DETECT_MODE_OFF);
    I32(m, ANDROID_SCALER_CROP_REGION, 0, 0, c->mode[0].width, c->mode[0].height);
    I32(m, ANDROID_JPEG_ORIENTATION, 0);
    U8(m, ANDROID_JPEG_QUALITY, 92);
    U8(m, ANDROID_JPEG_THUMBNAIL_QUALITY, 85);
    I32(m, ANDROID_JPEG_THUMBNAIL_SIZE, 320, 240);
    sort_camera_metadata(m);
    return m;
}

camera_metadata_t *camera_result(const camera_metadata_t *settings, int64_t time_ns) {
    camera_metadata_t *m = allocate_camera_metadata(get_camera_metadata_entry_count(settings) + 16,
                                                    get_camera_metadata_data_count(settings) + 256);
    if (!m || append_camera_metadata(m, settings)) {
        free_camera_metadata(m);
        return NULL;
    }
    I64(m, ANDROID_SENSOR_TIMESTAMP, time_ns);
    U8(m, ANDROID_CONTROL_AE_STATE, ANDROID_CONTROL_AE_STATE_CONVERGED);
    U8(m, ANDROID_CONTROL_AF_STATE, ANDROID_CONTROL_AF_STATE_INACTIVE);
    U8(m, ANDROID_CONTROL_AWB_STATE, ANDROID_CONTROL_AWB_STATE_CONVERGED);
    U8(m, ANDROID_FLASH_STATE, ANDROID_FLASH_STATE_UNAVAILABLE);
    U8(m, ANDROID_LENS_STATE, ANDROID_LENS_STATE_STATIONARY);
    FLOAT(m, ANDROID_LENS_FOCAL_LENGTH, 3.6f);
    U8(m, ANDROID_REQUEST_PIPELINE_DEPTH, 2);
    U8(m, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF);
    U8(m, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    U8(m, ANDROID_STATISTICS_SCENE_FLICKER, ANDROID_STATISTICS_SCENE_FLICKER_NONE);
    sort_camera_metadata(m);
    return m;
}
