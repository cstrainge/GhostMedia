#pragma once

#include <cstdint>
#include <span>

namespace ghostmedia::win {

// Where a session delivers the Mac's camera.
class CameraSink {
public:
    virtual ~CameraSink() = default;
    // Identifies the current use of the camera by local apps, or 0 if there is none.
    virtual uint64_t in_use() const = 0;
    // The rest is called by one thread at a time. begin() precedes the first frame of
    // each connection, which is a keyframe.
    virtual void begin() = 0;
    // Returns false if the frame could not be decoded, so that a keyframe is needed.
    // Throws if the video is not what was agreed.
    virtual bool frame(std::span<const uint8_t> access_unit) = 0;
    virtual void end() = 0;
};

}
