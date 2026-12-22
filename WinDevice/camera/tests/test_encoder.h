#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace ghostmedia::win {

// Encodes NV12 pictures as the Mac does: H.264, Annex B, no B-frames, one access unit per
// picture. The first one is a keyframe.
class TestEncoder {
public:
    TestEncoder(uint32_t width, uint32_t height);
    ~TestEncoder();
    std::vector<uint8_t> encode(const std::vector<uint8_t> &picture);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::vector<uint8_t> make_test_picture(uint64_t number, uint32_t width, uint32_t height);

}
