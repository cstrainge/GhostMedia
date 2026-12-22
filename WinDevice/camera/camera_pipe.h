#pragma once

#include "camera_id.h"

#include <cstddef>
#include <cstdint>

// How finished pictures get from the user's GhostMedia app to the camera source, which
// Windows runs as Local Service. The app owns the pipe. The camera source connects while
// an application uses the camera, so the connection itself is the signal to start.
namespace ghostmedia::win {

inline constexpr wchar_t kCameraPipeName[] = L"\\\\.\\pipe\\GhostMediaCamera";

// Precedes every picture on the pipe. The picture is NV12 without padding.
struct CameraPipeHeader {
    uint32_t magic;
    uint32_t width;
    uint32_t height;
    uint32_t bytes;
};
static_assert(sizeof(CameraPipeHeader) == 16u);

inline constexpr uint32_t kCameraPipeMagic = 0x31434d47u; // "GMC1"
inline constexpr size_t kCameraPictureBytes = size_t{kCameraWidth} * kCameraHeight * 3u / 2u;

}
