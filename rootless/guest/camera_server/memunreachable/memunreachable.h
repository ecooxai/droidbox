/* What the camera server uses of libmemunreachable, for `dumpsys media.camera --unreachable`: it finds nothing */
#pragma once
#include <string>
namespace android {
struct UnreachableMemoryInfo { std::string ToString(bool) const { return ""; } };
inline bool GetUnreachableMemory(UnreachableMemoryInfo &, size_t = 100) { return false; }
inline std::string GetUnreachableMemoryString(bool = false, size_t = 100) { return ""; }
}
