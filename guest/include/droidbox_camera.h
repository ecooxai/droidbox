/* Pictures between Android's camera provider and droidbox-camera on the host (camera.sock, SOCK_SEQPACKET).
 *
 * A connection starts with struct dbx_camera_hello and is then one of two things:
 *   LIST: the host sends struct dbx_camera_list, and again each time a camera is plugged in or removed.
 *   OPEN: the host's camera is in use until the connection ends. The host answers with a uint32 (0: fine).
 *         Each struct dbx_camera_frame, with the memfds of its targets as SCM_RIGHTS, asks for one picture;
 *         struct dbx_camera_frame_done says that it was written into all targets. The camera sets the pace. */
#pragma once
#include <stdint.h>

#define DBX_CAMERA_SOCKET "camera.sock"
#define DBX_CAMERA_MAGIC 0x31435844 /* DXC1 */
#define DBX_CAMERA_MAX 4
#define DBX_CAMERA_MODES 24
#define DBX_CAMERA_TARGETS 4
#define DBX_CAMERA_CROP_ONE 65536

enum { DBX_CAMERA_LIST, DBX_CAMERA_OPEN };

struct dbx_camera_hello {
    uint32_t magic, what;
    uint32_t id, width, height; /* OPEN: the largest picture that will be asked for */
};

struct dbx_camera_mode {
    uint32_t width, height, fps;
};

enum { DBX_CAMERA_ANY, DBX_CAMERA_BACK, DBX_CAMERA_FRONT };

struct dbx_camera_list {
    uint32_t count;
    struct dbx_camera_info {
        uint32_t id, modes;
        uint32_t orientation, facing; /* how a phone's camera is built in; 0 for others */
        struct dbx_camera_mode mode[DBX_CAMERA_MODES]; /* largest first */
    } camera[DBX_CAMERA_MAX];
};

enum { DBX_CAMERA_YV12, DBX_CAMERA_JPEG };

struct dbx_camera_target {
    uint32_t format, width, height;
    uint32_t stride;       /* YV12: bytes in a line of Y; chroma lines are half, rounded up to 16 */
    uint32_t size;         /* bytes that may be written */
    uint32_t full_range;   /* YV12: 0 to 255 as in JPEG files, not 16 to 235 */
    uint32_t bt709;        /* YV12: the colours of HD video, not BT.601 */
    uint32_t quality;      /* the rest is for JPEG */
    uint32_t rotation;     /* degrees clockwise that make it upright, noted in the file */
    uint32_t thumb_width, thumb_height, thumb_quality;
};

struct dbx_camera_frame {
    uint32_t magic, count;
    uint32_t crop_x, crop_y, crop_width, crop_height; /* 1/DBX_CAMERA_CROP_ONE of the camera's picture */
    struct dbx_camera_target target[DBX_CAMERA_TARGETS];
};

enum { DBX_CAMERA_FINE, DBX_CAMERA_FAILED, DBX_CAMERA_GONE };

struct dbx_camera_frame_done {
    uint32_t status;
    uint32_t reserved;
    int64_t time_ns; /* CLOCK_MONOTONIC */
    uint32_t bytes[DBX_CAMERA_TARGETS]; /* size of each JPEG file */
};
