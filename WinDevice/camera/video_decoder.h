#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace ghostmedia::win {

// Decodes H.264 in Annex B format to NV12 pictures of one fixed size, using the decoder
// that is part of Windows. The input is untrusted.
class VideoDecoder {
public:
    enum class Result { picture, nothing_yet, failed };

    VideoDecoder(uint32_t width, uint32_t height);
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder &) = delete;
    VideoDecoder &operator=(const VideoDecoder &) = delete;

    // After failed, frames are useless until the next keyframe. Throws if the video has
    // another size. picture receives the pixels without padding.
    Result decode(std::span<const uint8_t> access_unit, std::vector<uint8_t> &picture);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
