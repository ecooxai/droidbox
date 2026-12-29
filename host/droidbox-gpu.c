/* droidbox-gpu: allocates the guest's graphics buffers in GPU memory and copies them to and from the shared
 * memory that the guest's CPU sees. The guest's Vulkan (through virglrenderer) imports the same images.
 *
 * usage: droidbox-gpu DIRECTORY   (listens on DIRECTORY/gpu.sock)
 *        droidbox-gpu --check     (Android: whether this phone can do it)
 *
 * On an Android phone, where drivers export no opaque fds, the buffers are the phone's own hardware buffers, and the
 * guest gets tokens for them; see droidbox_gpu.h.
 *
 * Messages come from the guest and are not trusted. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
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
#ifdef __ANDROID__
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/hardware_buffer.h>
#include <libyuv.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include "droidbox_mapfd.h"
#endif
#include <vulkan/vulkan.h>

#include "droidbox_gpu.h"

#define MAX_DIM 16384
#define MAX_BUFFERS 65536 /* for one connection */
#define IMAGE_USAGE (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)
#define OPAQUE VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
#ifdef __ANDROID__
#define SHARED VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID
#else
#define SHARED OPAQUE
#endif

static VkPhysicalDevice g_gpu;
static VkPhysicalDeviceMemoryProperties g_types;
static VkDevice g_dev;
static VkQueue g_queue;
static pthread_mutex_t g_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static VkDeviceSize g_host_align;
#ifdef __ANDROID__
static PFN_vkGetAndroidHardwareBufferPropertiesANDROID g_ahb_properties;
#else
static PFN_vkGetMemoryFdKHR g_get_fd;
#endif
static PFN_vkGetMemoryHostPointerPropertiesEXT g_host_pointer;

struct format {
    VkFormat vk;
    int bytes; /* of a pixel; 0: planar 4:2:0 */
};

static int find_format(uint32_t hal, struct format *f) {
    switch (hal) { /* HAL_PIXEL_FORMAT_* */
    case 1: case 2: *f = (struct format){VK_FORMAT_R8G8B8A8_UNORM, 4}; return 1;
    case 4: *f = (struct format){VK_FORMAT_R5G6B5_UNORM_PACK16, 2}; return 1;
    case 5: *f = (struct format){VK_FORMAT_B8G8R8A8_UNORM, 4}; return 1;
    case 0x16: *f = (struct format){VK_FORMAT_R16G16B16A16_SFLOAT, 8}; return 1;
    case 0x2b: *f = (struct format){VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4}; return 1;
    case 0x38: *f = (struct format){VK_FORMAT_R8_UNORM, 1}; return 1;
    case 0x32315659: *f = (struct format){VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM, 0}; return 1;
    default: return 0;
    }
}

struct buffer {
    uint32_t id;
    uint32_t width, height, stride;
    struct format format;
    VkImage image;
    VkDeviceMemory image_mem;
    void *shared;   /* the guest's memory */
    size_t size;
    VkBuffer linear;
    VkDeviceMemory linear_mem;
    int converted;  /* YV12 for the guest, RGBA for the GPU */
    void *staging;  /* when the driver cannot use the guest's memory directly */
    ino_t memfd, token; /* which buffer of the guest this is */
    uint32_t hal;       /* its format there */
    struct buffer *next;
};

struct client {
    int sock;
    struct buffer *buffers;
    uint32_t count;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
};

static int memory_type(uint32_t bits, VkMemoryPropertyFlags flags) {
    for (uint32_t i = 0; i < g_types.memoryTypeCount; i++)
        if (bits >> i & 1 && (g_types.memoryTypes[i].propertyFlags & flags) == flags) return (int)i;
    return -1;
}

/* REQ is NULL for the image of a hardware buffer, whose requirements only the buffer tells. */
static VkImage make_image(uint32_t w, uint32_t h, VkFormat f, VkMemoryRequirements *req) {
    VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = SHARED};
    VkImageCreateInfo info = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext, .imageType = VK_IMAGE_TYPE_2D, .format = f,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = 1,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = IMAGE_USAGE,
    };
    VkImage image;
    if (vkCreateImage(g_dev, &info, NULL, &image)) return VK_NULL_HANDLE;
    if (req) vkGetImageMemoryRequirements(g_dev, image, req);
    return image;
}

/* --- copying ------------------------------------------------------------------------------- */

static void barrier(VkCommandBuffer c, VkImage image, int acquire, VkImageLayout from, VkImageLayout to,
                    VkAccessFlags access) {
    VkImageMemoryBarrier b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = acquire ? 0 : access,
        .dstAccessMask = acquire ? access : 0, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : 0,
        .dstQueueFamilyIndex = acquire ? 0 : VK_QUEUE_FAMILY_EXTERNAL,
        .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    if (from == VK_IMAGE_LAYOUT_UNDEFINED) b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    vkCmdPipelineBarrier(c, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         acquire ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

static int begin(struct client *k) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    return vkResetCommandPool(g_dev, k->pool, 0) || vkBeginCommandBuffer(k->cmd, &bi);
}

static int finish(struct client *k) {
    if (vkEndCommandBuffer(k->cmd)) return -1;
    VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &k->cmd};
    pthread_mutex_lock(&g_queue_lock);
    VkResult r = vkQueueSubmit(g_queue, 1, &s, k->fence);
    pthread_mutex_unlock(&g_queue_lock);
    if (!r) r = vkWaitForFences(g_dev, 1, &k->fence, VK_TRUE, UINT64_MAX);
    if (r == VK_ERROR_DEVICE_LOST) {
        fprintf(stderr, "droidbox-gpu: the GPU was lost\n");
        exit(1);
    }
    return r || vkResetFences(g_dev, 1, &k->fence) ? -1 : 0;
}

static uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static uint32_t regions(uint32_t w, uint32_t h, uint32_t stride, const struct format *f, VkBufferImageCopy *r) {
    memset(r, 0, 3 * sizeof(*r));
    r[0].bufferRowLength = stride;
    r[0].imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r[0].imageExtent = (VkExtent3D){w, h, 1};
    if (f->bytes) return 1;
    /* YV12 in memory: Y, Cr, Cb. The Vulkan format's planes are Y, Cb, Cr. */
    uint32_t cstride = align(stride / 2, 16), ch = h / 2;
    r[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
    for (int i = 1; i < 3; i++) {
        r[i] = r[0];
        r[i].bufferOffset = (VkDeviceSize)stride * h + (i == 1 ? (VkDeviceSize)cstride * ch : 0);
        r[i].bufferRowLength = cstride;
        r[i].imageSubresource.aspectMask = i == 1 ? VK_IMAGE_ASPECT_PLANE_1_BIT : VK_IMAGE_ASPECT_PLANE_2_BIT;
        r[i].imageExtent = (VkExtent3D){w / 2, ch, 1};
    }
    return 3;
}

#ifdef __ANDROID__
static void convert(struct buffer *b) {
    int stride = b->stride, half = align(b->stride / 2, 16);
    const uint8_t *y = b->shared, *cr = y + (size_t)stride * b->height, *cb = cr + (size_t)half * (b->height / 2);
    I420ToABGR(y, stride, cb, half, cr, half, b->staging, b->width * 4, b->width, b->height);
}
#else
static void convert(struct buffer *b) { (void)b; }
#endif

static int copy(struct client *k, struct buffer *b, int to_vram) {
    VkBufferImageCopy r[3];
    uint32_t n = b->converted ? regions(b->width, b->height, b->width, &(struct format){.bytes = 4}, r)
                              : regions(b->width, b->height, b->stride, &b->format, r);
    if (b->converted && !to_vram) return 0; /* nobody but the CPU writes these, and it sees what it wrote */
    if (b->converted) convert(b);
    else if (to_vram && b->staging) memcpy(b->staging, b->shared, b->size);
    if (begin(k)) return -1;
    if (to_vram) {
        barrier(k->cmd, b->image, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdCopyBufferToImage(k->cmd, b->linear, b->image, VK_IMAGE_LAYOUT_GENERAL, n, r);
        barrier(k->cmd, b->image, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT);
    } else {
        barrier(k->cmd, b->image, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdCopyImageToBuffer(k->cmd, b->image, VK_IMAGE_LAYOUT_GENERAL, b->linear, n, r);
        barrier(k->cmd, b->image, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT);
        VkMemoryBarrier m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(k->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, NULL,
                             0, NULL);
    }
    if (finish(k)) return -1;
    if (!to_vram && b->staging) memcpy(b->shared, b->staging, b->size);
    return 0;
}

/* --- requests ------------------------------------------------------------------------------ */

/* A new buffer is black, and shows nothing of whatever used the memory before. */
static int clear(struct client *k, VkImage image, int color) {
    if (begin(k)) return -1;
    barrier(k->cmd, image, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT);
    if (color) {
        VkClearColorValue zero = {0};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(k->cmd, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    }
    barrier(k->cmd, image, 0, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT);
    return finish(k);
}

#ifdef __ANDROID__
/* Buffers that the guest has a token of */
static struct token {
    ino_t file;
    int end;
    AHardwareBuffer *ahb;
    struct buffer *idle; /* Codecs open and close their buffers for each picture, and opening one takes the driver long */
    struct token *next;
} *g_tokens;
static pthread_mutex_t g_tokens_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_watch = -1;

static void destroy(struct buffer *b);

static void *watch_tokens(void *arg) {
    (void)arg;
    for (;;) {
        struct epoll_event e[32];
        int n = epoll_wait(g_watch, e, 32, -1);
        for (int i = 0; i < n; i++) {
            struct token *t = e[i].data.ptr;
            if (!(e[i].events & (EPOLLHUP | EPOLLERR))) continue;
            pthread_mutex_lock(&g_tokens_lock);
            struct token **p = &g_tokens;
            while (*p != t) p = &(*p)->next;
            *p = t->next;
            pthread_mutex_unlock(&g_tokens_lock);
            close(t->end);
            if (t->idle) destroy(t->idle);
            AHardwareBuffer_release(t->ahb);
            free(t);
        }
    }
    return NULL;
}

/* Takes the buffer over when it succeeds */
static int make_token(AHardwareBuffer *ahb) {
    int s[2];
    struct stat st;
    struct token *t = calloc(1, sizeof(*t));
    if (!t || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s)) {
        free(t);
        return -1;
    }
    fstat(s[0], &st);
    *t = (struct token){st.st_ino, s[1], ahb, NULL, NULL};
    struct epoll_event e = {.events = 0, .data.ptr = t}; /* hanging up is always told */
    pthread_mutex_lock(&g_tokens_lock);
    int bad = epoll_ctl(g_watch, EPOLL_CTL_ADD, s[1], &e);
    if (!bad) {
        t->next = g_tokens;
        g_tokens = t;
    }
    pthread_mutex_unlock(&g_tokens_lock);
    if (!bad) return s[0];
    close(s[0]);
    close(s[1]);
    free(t);
    return -1;
}

static AHardwareBuffer *of_token(int fd) {
    struct stat st;
    AHardwareBuffer *b = NULL;
    if (fd < 0 || fstat(fd, &st) || !S_ISSOCK(st.st_mode)) return NULL;
    pthread_mutex_lock(&g_tokens_lock);
    for (struct token *t = g_tokens; t && !b; t = t->next) if (t->file == st.st_ino) b = t->ahb;
    if (b) AHardwareBuffer_acquire(b);
    pthread_mutex_unlock(&g_tokens_lock);
    return b;
}

/* A buffer that the guest opened before, or NULL */
static struct buffer *take_idle(const struct dbx_gpu_request *q, ino_t memfd, ino_t token) {
    struct buffer *b = NULL;
    pthread_mutex_lock(&g_tokens_lock);
    struct token *t = g_tokens;
    while (t && t->file != token) t = t->next;
    if (t && t->idle && t->idle->memfd == memfd && t->idle->size == q->size && t->idle->width == q->width &&
        t->idle->height == q->height && t->idle->stride == q->stride && t->idle->hal == q->format) {
        b = t->idle;
        t->idle = NULL;
    }
    pthread_mutex_unlock(&g_tokens_lock);
    return b;
}

/* Keeps the buffer for take_idle until the guest gives up its last token */
static int put_idle(struct buffer *b) {
    pthread_mutex_lock(&g_tokens_lock);
    struct token *t = g_tokens;
    while (t && t->file != b->token) t = t->next;
    int kept = t && !t->idle;
    if (kept) t->idle = b;
    pthread_mutex_unlock(&g_tokens_lock);
    return kept;
}

static VkFormat stored_as(const struct format *f) { return f->bytes ? f->vk : VK_FORMAT_R8G8B8A8_UNORM; }

static int failed(const char *what, int error) {
    static _Atomic int told;
    if (told++ < 20) fprintf(stderr, "droidbox-gpu: %s: error %d\n", what, error);
    return error;
}

/* An image with the buffer as its memory, which keeps the buffer */
static VkImage image_of(AHardwareBuffer *ahb, uint32_t w, uint32_t h, VkFormat vk, VkDeviceMemory *mem, uint64_t *size) {
    VkAndroidHardwareBufferPropertiesANDROID p = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    int e = g_ahb_properties(g_dev, ahb, &p);
    if (e) return failed("properties of a hardware buffer", e), VK_NULL_HANDLE;
    VkImage image = make_image(w, h, vk, NULL);
    if (!image) return failed("image", -1), VK_NULL_HANDLE;
    int type = memory_type(p.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = memory_type(p.memoryTypeBits, 0);
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
    VkImportAndroidHardwareBufferInfoANDROID im = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, ahb};
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, p.allocationSize, (uint32_t)type};
    *mem = VK_NULL_HANDLE;
    *size = p.allocationSize;
    e = type < 0 ? -1 : vkAllocateMemory(g_dev, &a, NULL, mem);
    if (!e && !(e = vkBindImageMemory(g_dev, image, *mem, 0))) return image;
    failed("memory of a hardware buffer", e);
    vkDestroyImage(g_dev, image, NULL);
    if (*mem) vkFreeMemory(g_dev, *mem, NULL);
    *mem = VK_NULL_HANDLE;
    return VK_NULL_HANDLE;
}

static int allocate(struct client *k, const struct dbx_gpu_request *q, struct dbx_gpu_reply *r) {
    struct format f;
    if (!q->width || !q->height || q->width > MAX_DIM || q->height > MAX_DIM || !find_format(q->format, &f)) return -1;
    /* With opaque alpha or not is up to whoever shows it */
    uint32_t kind = !f.bytes || f.vk == VK_FORMAT_R8G8B8A8_UNORM ? AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM : q->format;
    AHardwareBuffer_Desc d = {.width = q->width, .height = q->height, .layers = 1, .format = kind,
        .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 (f.bytes ? AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY : 0)};
    AHardwareBuffer *ahb;
    if (AHardwareBuffer_allocate(&d, &ahb)) { /* the screen may not take each kind */
        d.usage &= ~AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
        int e = AHardwareBuffer_allocate(&d, &ahb);
        if (e) return failed("hardware buffer", e), -1;
    }
    VkDeviceMemory mem;
    int fd = -1;
    VkImage image = image_of(ahb, q->width, q->height, stored_as(&f), &mem, &r->vram_size);
    if (image && !clear(k, image, 1)) fd = make_token(ahb);
    if (image) {
        vkDestroyImage(g_dev, image, NULL);
        vkFreeMemory(g_dev, mem, NULL);
        if (fd < 0) failed("clearing or a token", errno);
    }
    if (fd < 0) AHardwareBuffer_release(ahb);
    /* Some drivers tell no size (the emulator's). The guest only wants one that fits; the whole buffer is imported. */
    if (!r->vram_size) r->vram_size = ((uint64_t)q->width * q->height * (f.bytes > 4 ? f.bytes : 4) + 4095) & ~4095ull;
    /* The renderer finds the memory type for the import itself. Programs may insist on one of the GPU's own memory (Dawn) */
    int type = memory_type(~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    r->vram_type = (uint32_t)(type < 0 ? 0 : type) | (f.bytes ? 0 : DBX_VRAM_AS_RGBA);
    return fd;
}
#else
static int allocate(struct client *k, const struct dbx_gpu_request *q, struct dbx_gpu_reply *r) {
    struct format f;
    if (!q->width || !q->height || q->width > MAX_DIM || q->height > MAX_DIM || !find_format(q->format, &f)) return -1;
    VkMemoryRequirements req;
    VkImage image = make_image(q->width, q->height, f.vk, &req);
    if (!image) return -1;
    int fd = -1;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    int type = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
    VkExportMemoryAllocateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded, OPAQUE};
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ex, req.size, (uint32_t)type};
    VkMemoryGetFdInfoKHR g = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .handleType = OPAQUE};
    if (type < 0 || vkAllocateMemory(g_dev, &a, NULL, &mem) || vkBindImageMemory(g_dev, image, mem, 0) || clear(k, image, f.bytes))
        goto out;
    g.memory = mem;
    if (g_get_fd(g_dev, &g, &fd)) fd = -1;
    r->vram_size = req.size;
    r->vram_type = (uint32_t)type;
out: /* the memory lives on as long as somebody has the fd */
    vkDestroyImage(g_dev, image, NULL);
    if (mem) vkFreeMemory(g_dev, mem, NULL);
    return fd;
}
#endif

static void destroy(struct buffer *b) {
    if (b->linear) vkDestroyBuffer(g_dev, b->linear, NULL);
    if (b->linear_mem) vkFreeMemory(g_dev, b->linear_mem, NULL);
    if (b->image) vkDestroyImage(g_dev, b->image, NULL);
    if (b->image_mem) vkFreeMemory(g_dev, b->image_mem, NULL);
    if (b->shared) munmap(b->shared, b->size);
    free(b);
}

static int use_shared_memory(struct buffer *b) {
    VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkExternalMemoryHandleTypeFlagBits kind = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    if (!g_host_pointer || b->size % g_host_align || g_host_pointer(g_dev, kind, b->shared, &hp)) return -1;
    VkExternalMemoryBufferCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = kind};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &ext, .size = b->size,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vkCreateBuffer(g_dev, &bi, NULL, &b->linear)) return -1;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_dev, b->linear, &req);
    int type = memory_type(req.memoryTypeBits & hp.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkImportMemoryHostPointerInfoEXT im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = kind,
                                           .pHostPointer = b->shared};
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, b->size, (uint32_t)type};
    if (type >= 0 && req.size <= b->size && !vkAllocateMemory(g_dev, &a, NULL, &b->linear_mem) &&
        !vkBindBufferMemory(g_dev, b->linear, b->linear_mem, 0))
        return 0;
    vkDestroyBuffer(g_dev, b->linear, NULL);
    if (b->linear_mem) vkFreeMemory(g_dev, b->linear_mem, NULL);
    b->linear = VK_NULL_HANDLE;
    b->linear_mem = VK_NULL_HANDLE;
    return -1;
}

static int use_staging(struct buffer *b) {
    static int told;
    if (!told++) fprintf(stderr, "droidbox-gpu: shared memory cannot be used directly, copying twice\n");
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = b->converted ? (VkDeviceSize)b->width * b->height * 4 : b->size,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vkCreateBuffer(g_dev, &bi, NULL, &b->linear)) return -1;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_dev, b->linear, &req);
    VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int type = memory_type(req.memoryTypeBits, want | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type < 0) type = memory_type(req.memoryTypeBits, want);
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)type};
    return type < 0 || vkAllocateMemory(g_dev, &a, NULL, &b->linear_mem) ||
           vkBindBufferMemory(g_dev, b->linear, b->linear_mem, 0) ||
           vkMapMemory(g_dev, b->linear_mem, 0, VK_WHOLE_SIZE, 0, &b->staging);
}

/* Takes vram_fd over when it succeeds, or sets it to -1 as soon as the driver has it. */
static struct buffer *import(const struct dbx_gpu_request *q, int memfd, int *vram_fd) {
    struct format f;
    struct stat st;
    if (!q->width || !q->height || q->width > MAX_DIM || q->height > MAX_DIM || !find_format(q->format, &f) ||
        q->stride < q->width || q->stride > MAX_DIM + 64 || (!f.bytes && (q->width | q->height) & 1))
        return NULL;
    uint64_t need = f.bytes ? (uint64_t)q->stride * f.bytes * q->height
                            : (uint64_t)q->stride * q->height + 2ull * align(q->stride / 2, 16) * (q->height / 2);
    /* Without the seal the guest could truncate the file and make a read here fault. */
    int seals = fcntl(memfd, F_GET_SEALS);
    if (need > q->size || q->size > INT32_MAX || seals < 0 || !(seals & F_SEAL_SHRINK) || fstat(memfd, &st) ||
        st.st_size < (off_t)q->size)
        return NULL;
    struct buffer *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->width = q->width; b->height = q->height; b->stride = q->stride; b->format = f; b->size = q->size;
    void *p = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (p == MAP_FAILED) goto fail;
    b->shared = p;
#ifdef __ANDROID__
    AHardwareBuffer *ahb = of_token(*vram_fd);
    if (!ahb) goto fail;
    AHardwareBuffer_Desc d;
    AHardwareBuffer_describe(ahb, &d);
    uint64_t size;
    if (d.width == b->width && d.height == b->height) b->image = image_of(ahb, b->width, b->height, stored_as(&f), &b->image_mem, &size);
    AHardwareBuffer_release(ahb);
    b->converted = !f.bytes;
    if (!b->image) goto fail;
    if ((b->converted || use_shared_memory(b)) && use_staging(b)) goto fail;
    return b;
#else
    VkMemoryRequirements req;
    b->image = make_image(b->width, b->height, f.vk, &req);
    if (!b->image || req.size != q->vram_size || q->vram_type >= g_types.memoryTypeCount ||
        !(req.memoryTypeBits >> q->vram_type & 1))
        goto fail;
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = b->image};
    VkImportMemoryFdInfoKHR im = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &ded, OPAQUE, *vram_fd};
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &im, req.size, q->vram_type};
    if (vkAllocateMemory(g_dev, &a, NULL, &b->image_mem)) goto fail;
    *vram_fd = -1;
    if (vkBindImageMemory(g_dev, b->image, b->image_mem, 0)) goto fail;
    if (use_shared_memory(b) && use_staging(b)) goto fail;
    return b;
#endif
fail:
    destroy(b);
    return NULL;
}

static void done_with(struct buffer *b) {
#ifdef __ANDROID__
    if (put_idle(b)) return;
#endif
    destroy(b);
}

static struct buffer **find(struct client *k, uint32_t id) {
    struct buffer **p = &k->buffers;
    while (*p && (*p)->id != id) p = &(*p)->next;
    return p;
}

static int handle(struct client *k, const struct dbx_gpu_request *q, int *fds, struct dbx_gpu_reply *r) {
    static _Atomic uint32_t next_id;
    r->status = DBX_GPU_FAILED;
    if (q->op == DBX_GPU_ALLOC) {
        int fd = allocate(k, q, r);
        if (fd >= 0) r->status = DBX_GPU_OK;
        return fd;
    }
    if (q->op == DBX_GPU_REGISTER) {
        if (fds[0] < 0 || fds[1] < 0 || k->count >= MAX_BUFFERS) return -1;
        struct buffer *b = NULL;
#ifdef __ANDROID__
        struct stat m, t;
        if (fstat(fds[0], &m) || fstat(fds[1], &t)) return -1;
        b = take_idle(q, m.st_ino, t.st_ino);
#endif
        if (!b && !(b = import(q, fds[0], &fds[1]))) return -1;
#ifdef __ANDROID__
        b->memfd = m.st_ino;
        b->token = t.st_ino;
        b->hal = q->format;
#endif
        do b->id = ++next_id & INT32_MAX; while (!b->id);
        b->next = k->buffers;
        k->buffers = b;
        k->count++;
        r->id = b->id;
        r->status = DBX_GPU_OK;
        return -1;
    }
    struct buffer **p = find(k, q->id), *b = *p;
    if (!b) {
        r->status = DBX_GPU_UNKNOWN_ID;
        return -1;
    }
    if (q->op == DBX_GPU_UNREGISTER) {
        *p = b->next;
        k->count--;
        done_with(b);
        r->status = DBX_GPU_OK;
    } else if (q->op == DBX_GPU_READ || q->op == DBX_GPU_WRITE) {
        if (!copy(k, b, q->op == DBX_GPU_WRITE)) r->status = DBX_GPU_OK;
    }
    return -1;
}

static void *serve(void *arg) {
    struct client *k = arg;
    VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT};
    VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1};
    if (vkCreateCommandPool(g_dev, &pc, NULL, &k->pool)) goto out;
    ca.commandPool = k->pool;
    if (vkAllocateCommandBuffers(g_dev, &ca, &k->cmd) || vkCreateFence(g_dev, &fc, NULL, &k->fence)) goto out;
    for (;;) {
        struct dbx_gpu_request q;
        struct dbx_gpu_reply r = {0};
        union { char buf[CMSG_SPACE(2 * sizeof(int))]; struct cmsghdr h; } u;
        struct iovec io = {&q, sizeof(q)};
        struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf)};
        ssize_t n = TEMP_FAILURE_RETRY(recvmsg(k->sock, &m, MSG_CMSG_CLOEXEC));
        if (n <= 0) break;
        int fds[2] = {-1, -1};
        for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
            if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                memcpy(fds, CMSG_DATA(h), h->cmsg_len - CMSG_LEN(0));
        int out = -1;
        int good = n == sizeof(q) && q.magic == DBX_GPU_MAGIC;
#ifdef __ANDROID__
        AHardwareBuffer *ahb = good && q.op == DBX_GPU_AHB ? of_token(fds[0]) : NULL;
        if (good && q.op == DBX_GPU_AHB) r.status = ahb ? DBX_GPU_OK : DBX_GPU_FAILED;
        else
#endif
        if (good) out = handle(k, &q, fds, &r);
        for (int i = 0; i < 2; i++) if (fds[i] >= 0) close(fds[i]);
        if (!good) break;
        io = (struct iovec){&r, sizeof(r)};
        m = (struct msghdr){.msg_iov = &io, .msg_iovlen = 1};
        if (out >= 0) {
            memset(&u, 0, sizeof(u));
            m.msg_control = u.buf;
            m.msg_controllen = CMSG_SPACE(sizeof(int));
            struct cmsghdr *h = CMSG_FIRSTHDR(&m);
            h->cmsg_level = SOL_SOCKET;
            h->cmsg_type = SCM_RIGHTS;
            h->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(h), &out, sizeof(int));
        }
        n = TEMP_FAILURE_RETRY(sendmsg(k->sock, &m, MSG_NOSIGNAL));
        if (out >= 0) close(out);
#ifdef __ANDROID__
        if (ahb) {
            if (n == sizeof(r) && AHardwareBuffer_sendHandleToUnixSocket(ahb, k->sock)) n = -1;
            AHardwareBuffer_release(ahb);
        }
#endif
        if (n != sizeof(r)) break;
    }
out:
    while (k->buffers) {
        struct buffer *b = k->buffers;
        k->buffers = b->next;
        done_with(b);
    }
    if (k->fence) vkDestroyFence(g_dev, k->fence, NULL);
    if (k->pool) vkDestroyCommandPool(g_dev, k->pool, NULL);
    close(k->sock);
    free(k);
    return NULL;
}

/* --- start --------------------------------------------------------------------------------- */

static int start_vulkan(void) {
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "droidbox-gpu",
                            .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance inst;
    if (vkCreateInstance(&ii, NULL, &inst)) return -1;
    VkPhysicalDevice all[16];
    uint32_t n = 16;
    if (vkEnumeratePhysicalDevices(inst, &n, all) < 0 || !n) return -1;
    /* A real GPU before a software one; the guest's driver lists them in the same order. */
    VkPhysicalDeviceProperties props = {0};
    for (int pass = 0; pass < 2 && !g_gpu; pass++)
        for (uint32_t i = 0; i < n && !g_gpu; i++) {
            vkGetPhysicalDeviceProperties(all[i], &props);
            if (pass || props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) g_gpu = all[i];
        }
    vkGetPhysicalDeviceMemoryProperties(g_gpu, &g_types);
    VkExtensionProperties ext[512];
    n = 512;
    vkEnumerateDeviceExtensionProperties(g_gpu, NULL, &n, ext);
#ifdef __ANDROID__
    const char *use[3] = {VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
    const uint32_t needed = 2;
#else
    const char *use[2] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME};
    const uint32_t needed = 1;
#endif
    uint32_t used = needed;
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(ext[i].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME))
            use[used++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    float priority = 1;
    VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                 .pQueuePriorities = &priority};
    VkPhysicalDeviceSamplerYcbcrConversionFeatures yuv = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES, .samplerYcbcrConversion = VK_TRUE};
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &yuv, .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &q, .enabledExtensionCount = used, .ppEnabledExtensionNames = use};
    if (vkCreateDevice(g_gpu, &di, NULL, &g_dev)) return -1;
    vkGetDeviceQueue(g_dev, 0, 0, &g_queue);
#ifdef __ANDROID__
    g_ahb_properties = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
        vkGetDeviceProcAddr(g_dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
#else
    g_get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(g_dev, "vkGetMemoryFdKHR");
#endif
    if (used > needed) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp};
        vkGetPhysicalDeviceProperties2(g_gpu, &p2);
        g_host_align = hp.minImportedHostPointerAlignment;
        g_host_pointer = (PFN_vkGetMemoryHostPointerPropertiesEXT)
            vkGetDeviceProcAddr(g_dev, "vkGetMemoryHostPointerPropertiesEXT");
    }
    fprintf(stderr, "droidbox-gpu: %s\n", props.deviceName);
    return 0;
}

#ifdef __ANDROID__
/* Does another process see the memory at V in the file FD, and the other way round? Closes FD. */
static int shared_with_child(volatile uint32_t *v, int fd, uint64_t at, size_t size) {
    int state = -1;
    v[0] = 0x12345678;
    pid_t child = fork();
    if (!child) {
        uint64_t delta = at & (sysconf(_SC_PAGESIZE) - 1);
        char *m = mmap(NULL, size + delta, PROT_READ | PROT_WRITE, MAP_SHARED, fd, at - delta);
        if (m == MAP_FAILED || *(volatile uint32_t *)(m + delta) != 0x12345678) _exit(1);
        *(volatile uint32_t *)(m + delta) = 0x9abcdef0;
        _exit(0);
    }
    close(fd);
    return child > 0 && waitpid(child, &state, 0) == child && !state && v[0] == 0x9abcdef0;
}

/* Can guest programs map the memory that the renderer gives them? It takes the same two ways: see droidbox_mapfd.h. */
static int can_share(void) {
    VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const size_t size = 1 << 20;
    int type = memory_type(~0u, want), fd;
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, (uint32_t)type};
    VkDeviceMemory mem;
    void *p;
    uint64_t at;
    if (type < 0 || vkAllocateMemory(g_dev, &a, NULL, &mem) || vkMapMemory(g_dev, mem, 0, VK_WHOLE_SIZE, 0, &p)) return 0;
    if ((fd = dbx_fd_of_memory(p, size, &at)) >= 0) return shared_with_child(p, fd, at, size);

    AHardwareBuffer *b = dbx_buffer_for_memory(size);
    VkAndroidHardwareBufferPropertiesANDROID has = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(g_dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
    if (!b || !get || get(g_dev, b, &has) || (type = memory_type(has.memoryTypeBits, want)) < 0) return 0;
    VkImportAndroidHardwareBufferInfoANDROID from = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, NULL, b};
    a = (VkMemoryAllocateInfo){VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &from, has.allocationSize, (uint32_t)type};
    if (vkAllocateMemory(g_dev, &a, NULL, &mem) || vkMapMemory(g_dev, mem, 0, VK_WHOLE_SIZE, 0, &p)) return 0;
    return (fd = dbx_fd_of_buffer(b, size)) >= 0 && shared_with_child(p, fd, 0, size);
}

static int check(void) {
    struct client k = {0};
    VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1};
    if (vkCreateCommandPool(g_dev, &pc, NULL, &k.pool)) return 1;
    ca.commandPool = k.pool;
    if (vkAllocateCommandBuffers(g_dev, &ca, &k.cmd) || vkCreateFence(g_dev, &fc, NULL, &k.fence)) return 1;
    struct dbx_gpu_request q = {.width = 64, .height = 64, .format = 1};
    struct dbx_gpu_reply r;
    int image = allocate(&k, &q, &r) >= 0, memory = can_share();
    fprintf(stderr, "droidbox-gpu: images of hardware buffers: %s, memory for the guest: %s\n", image ? "yes" : "no", memory ? "yes" : "no");
    return !image || !memory;
}
#endif

int main(int argc, char **argv) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (argc != 2 || snprintf(a.sun_path, sizeof(a.sun_path), "%s/" DBX_GPU_SOCKET, argv[1]) >= (int)sizeof(a.sun_path)) {
        fprintf(stderr, "usage: droidbox-gpu DIRECTORY\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    if (start_vulkan()) {
        fprintf(stderr, "droidbox-gpu: no usable Vulkan GPU\n");
        return 1;
    }
#ifdef __ANDROID__
    pthread_t w;
    g_watch = epoll_create1(EPOLL_CLOEXEC);
    if (g_watch < 0 || pthread_create(&w, NULL, watch_tokens, NULL)) return 1;
    if (!strcmp(argv[1], "--check")) return check();
    struct rlimit files; /* a few for each buffer */
    if (!getrlimit(RLIMIT_NOFILE, &files)) {
        files.rlim_cur = files.rlim_max;
        setrlimit(RLIMIT_NOFILE, &files);
    }
#endif
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    unlink(a.sun_path);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || chmod(a.sun_path, 0666) || listen(s, 128)) {
        perror("droidbox-gpu: socket");
        return 1;
    }
    for (;;) {
        int c = accept4(s, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno == EMFILE || errno == ENFILE) usleep(100000);
            continue;
        }
        struct client *k = calloc(1, sizeof(*k));
        pthread_t t;
        if (k) k->sock = c;
        if (!k || pthread_create(&t, NULL, serve, k)) {
            close(c);
            free(k);
            continue;
        }
        pthread_detach(t);
    }
}
