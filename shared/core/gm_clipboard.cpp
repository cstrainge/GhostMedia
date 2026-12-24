// The clipboard connection: how it attaches to a session, its message headers, and checks
// of what the other computer sent (docs/12 section 8).

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr uint8_t kAttachMagic[4] = {'G', 'M', 'C', '1'};
constexpr uint8_t kPngStart[16] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};

void write_u32(uint8_t *output, uint32_t value) {
    for (int index = 0; index < 4; ++index) {
        output[index] = static_cast<uint8_t>(value >> (24 - 8 * index));
    }
}

uint32_t read_u32(const uint8_t *input) {
    return static_cast<uint32_t>(input[0]) << 24u | static_cast<uint32_t>(input[1]) << 16u | static_cast<uint32_t>(input[2]) << 8u | input[3];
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

bool known_format(uint32_t format) {
    return format == GM_CLIPBOARD_TEXT || format == GM_CLIPBOARD_PNG;
}

bool valid_header(const gm_clipboard_header &h) {
    // Only a computer that has not copied anything yet says 0, and it has nothing to offer.
    if (h.change == 0u && (h.type != GM_CLIPBOARD_OFFER || h.length != 0u)) {
        return false;
    }
    bool format = known_format(h.format);
    bool length = h.length == 0u;
    bool flags = h.flags == 0u;
    bool reason = h.reason == 0u;
    bool seen = h.seen == 0u;
    switch (h.type) {
    case GM_CLIPBOARD_OFFER:
        format = h.format == 0u;
        length = h.length <= GM_CLIPBOARD_FORMATS;
        seen = true;
        break;
    case GM_CLIPBOARD_REQUEST:
        flags = h.flags == 0u || (h.flags == GM_CLIPBOARD_ONLY_IF_SMALL && h.format == GM_CLIPBOARD_TEXT);
        break;
    case GM_CLIPBOARD_CANCEL:
        break;
    case GM_CLIPBOARD_DATA:
        // Only a whole empty text has no bytes.
        length = h.length <= GM_CLIPBOARD_MAX_PART_BYTES && (h.length != 0u || (h.format == GM_CLIPBOARD_TEXT && h.flags == GM_CLIPBOARD_LAST));
        flags = h.flags == 0u || h.flags == GM_CLIPBOARD_LAST;
        break;
    case GM_CLIPBOARD_REFUSE:
        reason = h.reason >= GM_CLIPBOARD_REFUSED_CHANGED && h.reason <= GM_CLIPBOARD_REFUSED_NOT_SMALL;
        break;
    default:
        return false;
    }
    return format && length && flags && reason && seen;
}

// The length of the UTF-8 sequence at the start of the input, or 0 if it is not valid.
size_t sequence_length(const uint8_t *input, size_t size) {
    const uint8_t first = input[0];
    if (first < 0x80u) {
        return 1u;
    }
    const size_t length = first >= 0xC2u && first <= 0xDFu ? 2u : (first & 0xF0u) == 0xE0u ? 3u : first >= 0xF0u && first <= 0xF4u ? 4u : 0u;
    if (length == 0u || length > size) {
        return 0u;
    }
    // The second byte rules out overlong forms, surrogates and what is above U+10FFFF.
    const uint8_t low = first == 0xE0u ? 0xA0u : first == 0xF0u ? 0x90u : 0x80u;
    const uint8_t high = first == 0xEDu ? 0x9Fu : first == 0xF4u ? 0x8Fu : 0xBFu;
    if (input[1] < low || input[1] > high) {
        return 0u;
    }
    return std::all_of(input + 2, input + length, [](uint8_t byte) { return (byte & 0xC0u) == 0x80u; }) || length == 2u ? length : 0u;
}
}

gm_status gm_clipboard_encode_attach(const gm_clipboard_attach *attach, gm_mut_bytes output) {
    if (!valid(attach) || attach->abi_version != GM_ABI_VERSION || attach->stream_id == 0u || output.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_CLIPBOARD_ATTACH_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    std::memcpy(output.data, kAttachMagic, sizeof(kAttachMagic));
    std::memcpy(output.data + 4u, attach->session_id, sizeof(attach->session_id));
    write_u32(output.data + 20u, attach->stream_id);
    std::memcpy(output.data + 24u, attach->token, sizeof(attach->token));
    return GM_OK;
}

gm_status gm_clipboard_decode_attach(gm_bytes input, gm_clipboard_attach *out_attach) {
    if (!valid(out_attach) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_attach);
    if (input.size != GM_CLIPBOARD_ATTACH_BYTES || !std::equal(kAttachMagic, kAttachMagic + 4, input.data) ||
        read_u32(input.data + 20u) == 0u) {
        return GM_BAD_MESSAGE;
    }
    std::memcpy(out_attach->session_id, input.data + 4u, sizeof(out_attach->session_id));
    out_attach->stream_id = read_u32(input.data + 20u);
    std::memcpy(out_attach->token, input.data + 24u, sizeof(out_attach->token));
    return GM_OK;
}

gm_status gm_clipboard_encode_header(const gm_clipboard_header *header, gm_mut_bytes output) {
    if (!valid(header) || header->abi_version != GM_ABI_VERSION || output.data == nullptr || !valid_header(*header)) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_CLIPBOARD_HEADER_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    output.data[0] = static_cast<uint8_t>(header->type);
    output.data[1] = static_cast<uint8_t>(header->format);
    output.data[2] = static_cast<uint8_t>(header->flags);
    output.data[3] = static_cast<uint8_t>(header->reason);
    write_u32(output.data + 4u, header->change);
    write_u32(output.data + 8u, header->seen);
    write_u32(output.data + 12u, header->length);
    return GM_OK;
}

gm_status gm_clipboard_decode_header(gm_bytes input, gm_clipboard_header *out_header) {
    if (!valid(out_header) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_header);
    if (input.size != GM_CLIPBOARD_HEADER_BYTES) {
        return GM_BAD_MESSAGE;
    }
    gm_clipboard_header header = *out_header;
    header.type = input.data[0];
    header.format = input.data[1];
    header.flags = input.data[2];
    header.reason = input.data[3];
    header.change = read_u32(input.data + 4u);
    header.seen = read_u32(input.data + 8u);
    header.length = read_u32(input.data + 12u);
    if (!valid_header(header)) {
        return GM_BAD_MESSAGE;
    }
    *out_header = header;
    return GM_OK;
}

gm_status gm_clipboard_decode_formats(gm_bytes payload, uint32_t *out_formats) {
    if (out_formats == nullptr || (payload.data == nullptr && payload.size != 0u)) {
        return GM_BAD_ARGUMENT;
    }
    *out_formats = 0u;
    uint32_t formats = 0u;
    for (size_t index = 0u; index < payload.size; ++index) {
        const uint32_t format = payload.data[index];
        if (!known_format(format) || (formats & 1u << format) != 0u) {
            return GM_BAD_MESSAGE;
        }
        formats |= 1u << format;
    }
    *out_formats = formats;
    return GM_OK;
}

gm_status gm_clipboard_validate_text(gm_bytes text) {
    if (text.data == nullptr && text.size != 0u) {
        return GM_BAD_ARGUMENT;
    }
    if (text.size > GM_CLIPBOARD_MAX_TEXT_BYTES) {
        return GM_BAD_MESSAGE;
    }
    for (size_t at = 0u; at < text.size;) {
        const size_t length = sequence_length(text.data + at, text.size - at);
        if (length == 0u || text.data[at] == 0u || text.data[at] == '\r') {
            return GM_BAD_MESSAGE;
        }
        at += length;
    }
    return GM_OK;
}

gm_status gm_clipboard_png_size(gm_bytes png, uint32_t *out_width, uint32_t *out_height) {
    if (png.data == nullptr || out_width == nullptr || out_height == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    *out_width = 0u;
    *out_height = 0u;
    if (png.size < GM_CLIPBOARD_PNG_START_BYTES || png.size > GM_CLIPBOARD_MAX_PNG_BYTES ||
        !std::equal(kPngStart, kPngStart + sizeof(kPngStart), png.data)) {
        return GM_BAD_MESSAGE;
    }
    const uint32_t width = read_u32(png.data + 16u), height = read_u32(png.data + 20u);
    if (width == 0u || height == 0u || width > GM_CLIPBOARD_MAX_SIDE || height > GM_CLIPBOARD_MAX_SIDE ||
        static_cast<uint64_t>(width) * height > GM_CLIPBOARD_MAX_PIXELS) {
        return GM_BAD_MESSAGE;
    }
    *out_width = width;
    *out_height = height;
    return GM_OK;
}
