// Camera pictures for the video encoder when an app records with Android's older camera interface and MediaRecorder.
// Android 11 leaves this one step out of its 64-bit libraries, since its own media server has always been a 32-bit program:
// "GraphicMetadataBuffer does not work on 64-bit arch". The media server gets this library before the others, whose tables
// then point here.
#define LOG_TAG "droidbox-frames"
#include <media/stagefright/foundation/AMessage.h>

#include <C2AllocatorGralloc.h>
#include <C2BlockInternal.h>
#include <C2PlatformSupport.h>
#include <Codec2Buffer.h>
#include <log/log.h>
#include <media/hardware/HardwareAPI.h>
#include <system/window.h>
#include <ui/Fence.h>

namespace android {

std::shared_ptr<C2Buffer> GraphicMetadataBuffer::asC2Buffer() {
    auto *meta = (VideoNativeMetadata *)base();
    auto *buffer = (ANativeWindowBuffer *)meta->pBuffer;
    if (!buffer) return nullptr;
    C2Handle *handle = WrapNativeCodec2GrallocHandle(buffer->handle, buffer->width, buffer->height, buffer->format, buffer->usage, buffer->stride);
    std::shared_ptr<C2GraphicAllocation> memory;
    if (mAlloc->priorGraphicAllocation(handle, &memory) != C2_OK) {
        ALOGE("the encoder cannot use a picture of %dx%d", buffer->width, buffer->height);
        return nullptr;
    }
    std::shared_ptr<C2GraphicBlock> block = _C2BlockFactory::CreateGraphicBlock(memory);
    meta->pBuffer = nullptr;
    if (meta->nFenceFd >= 0) {
        sp<Fence> ready(new Fence(meta->nFenceFd));
        meta->nFenceFd = -1;
        ready->waitForever(LOG_TAG);
    }
    return C2Buffer::CreateGraphicBuffer(block->share(C2Rect(buffer->width, buffer->height), C2Fence()));
}

}  // namespace android
