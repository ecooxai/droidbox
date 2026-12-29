// In place of DepthPhotoProcessor.cpp, which needs a library that no image has: this guest's cameras see no depth
#include <cstddef>
#include "common/DepthPhotoProcessor.h"
#include <utils/Errors.h>
namespace android { namespace camera3 {
int processDepthPhotoFrame(DepthPhotoInputFrame, size_t, void *, size_t *) { return INVALID_OPERATION; }
}}
