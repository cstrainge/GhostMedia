#pragma once

#include <guiddef.h>

namespace ghostmedia::win {

// The COM class of the camera source. Install-Camera.ps1 registers the same value.
inline constexpr GUID kCameraSourceId = {0x6b0f3c52, 0x9d1e, 0x4c7a, {0xa8, 0x35, 0x2e, 0x71, 0xd4, 0x09, 0xbf, 0x16}};
inline constexpr wchar_t kCameraSourceIdText[] = L"{6B0F3C52-9D1E-4C7A-A835-2E71D409BF16}";
inline constexpr wchar_t kCameraName[] = L"GhostMedia";

inline constexpr unsigned kCameraWidth = 1280u;
inline constexpr unsigned kCameraHeight = 720u;
inline constexpr unsigned kCameraFramesPerSecond = 30u;

}
