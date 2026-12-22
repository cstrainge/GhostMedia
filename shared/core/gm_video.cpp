// The camera's own connection: how it attaches to a session, and the header of each frame.

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr uint8_t kAttachMagic[4] = {'G', 'M', 'V', '1'};
constexpr uint8_t kFrameMagic[4] = {'G', 'M', 'V', 'F'};

void write_u32(uint8_t *output, uint32_t value) {
    for (int index = 3; index >= 0; --index) {
        output[index] = static_cast<uint8_t>(value);
        value >>= 8u;
    }
}

uint32_t read_u32(const uint8_t *input) {
    uint32_t value = 0u;
    for (int index = 0; index < 4; ++index) {
        value = value << 8u | input[index];
    }
    return value;
}

template <typename T> bool valid(const T *value) {
    return value != nullptr && value->struct_size >= sizeof(T);
}

template <typename T> void clear(T *value) {
    const size_t caller_size = value->struct_size;
    std::memset(value, 0, sizeof(T));
    value->struct_size = caller_size;
    value->abi_version = GM_ABI_VERSION;
}

bool valid_frame(uint32_t flags, uint32_t length) {
    return (flags & ~GM_VIDEO_FRAME_KEYFRAME) == 0u && length != 0u && length <= GM_VIDEO_MAX_FRAME_BYTES;
}
}

gm_status gm_video_profile_validate(const gm_video_profile *profile) {
    if (profile == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    const bool hd = profile->width == 1280u && profile->height == 720u;
    const bool full_hd = profile->width == 1920u && profile->height == 1080u;
    return profile->codec == GM_VIDEO_CODEC_H264 && (hd || full_hd) && profile->frames_per_second == 30u ? GM_OK
                                                                                                      : GM_BAD_MESSAGE;
}

gm_status gm_video_encode_attach(const gm_video_attach *attach, gm_mut_bytes output) {
    if (!valid(attach) || attach->abi_version != GM_ABI_VERSION || attach->stream_id == 0u || output.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_VIDEO_ATTACH_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    std::memcpy(output.data, kAttachMagic, sizeof(kAttachMagic));
    std::memcpy(output.data + 4u, attach->session_id, sizeof(attach->session_id));
    write_u32(output.data + 20u, attach->stream_id);
    std::memcpy(output.data + 24u, attach->token, sizeof(attach->token));
    return GM_OK;
}

gm_status gm_video_decode_attach(gm_bytes input, gm_video_attach *out_attach) {
    if (!valid(out_attach) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_attach);
    if (input.size != GM_VIDEO_ATTACH_BYTES || !std::equal(kAttachMagic, kAttachMagic + 4, input.data) ||
        read_u32(input.data + 20u) == 0u) {
        return GM_BAD_MESSAGE;
    }
    std::memcpy(out_attach->session_id, input.data + 4u, sizeof(out_attach->session_id));
    out_attach->stream_id = read_u32(input.data + 20u);
    std::memcpy(out_attach->token, input.data + 24u, sizeof(out_attach->token));
    return GM_OK;
}

gm_status gm_video_encode_frame_header(const gm_video_frame_header *header, gm_mut_bytes output) {
    if (!valid(header) || header->abi_version != GM_ABI_VERSION || output.data == nullptr ||
        !valid_frame(header->flags, header->payload_length)) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_VIDEO_FRAME_HEADER_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    std::memcpy(output.data, kFrameMagic, sizeof(kFrameMagic));
    write_u32(output.data + 4u, header->flags);
    write_u32(output.data + 8u, header->payload_length);
    write_u32(output.data + 12u, 0u);
    write_u32(output.data + 16u, static_cast<uint32_t>(header->capture_time_us >> 32u));
    write_u32(output.data + 20u, static_cast<uint32_t>(header->capture_time_us));
    return GM_OK;
}

gm_status gm_video_decode_frame_header(gm_bytes input, uint8_t keyframe_required, gm_video_frame_header *out_header) {
    if (!valid(out_header) || input.data == nullptr || keyframe_required > 1u) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_header);
    if (input.size != GM_VIDEO_FRAME_HEADER_BYTES || !std::equal(kFrameMagic, kFrameMagic + 4, input.data)) {
        return GM_BAD_MESSAGE;
    }
    const uint32_t flags = read_u32(input.data + 4u);
    const uint32_t length = read_u32(input.data + 8u);
    if (!valid_frame(flags, length) || read_u32(input.data + 12u) != 0u ||
        (keyframe_required != 0u && (flags & GM_VIDEO_FRAME_KEYFRAME) == 0u)) {
        return GM_BAD_MESSAGE;
    }
    out_header->flags = flags;
    out_header->payload_length = length;
    out_header->capture_time_us =
        static_cast<uint64_t>(read_u32(input.data + 16u)) << 32u | read_u32(input.data + 20u);
    return GM_OK;
}
