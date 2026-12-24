#pragma once

#include <ghostmedia/gm_core.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace ghostmedia {
// A name that is shown to people: UTF-8 without control characters or marks that turn the text.
inline bool valid_label(const uint8_t *text, size_t size) {
    if (size == 0u || size > GM_GROUP_LABEL_BYTES) {
        return false;
    }
    for (size_t index = 0u; index < size;) {
        const uint8_t lead = text[index];
        const size_t length = lead < 0x80u ? 1u : (lead & 0xE0u) == 0xC0u ? 2u : (lead & 0xF0u) == 0xE0u ? 3u : (lead & 0xF8u) == 0xF0u ? 4u : 0u;
        if (length == 0u || length > size - index) {
            return false;
        }
        uint32_t point = length == 1u ? lead : lead & (0x7Fu >> length);
        for (size_t next = 1u; next < length; ++next) {
            const uint8_t byte = text[index + next];
            if ((byte & 0xC0u) != 0x80u) {
                return false;
            }
            point = point << 6u | (byte & 0x3Fu);
        }
        constexpr std::array<uint32_t, 5> kSmallest{0u, 0u, 0x80u, 0x800u, 0x10000u};
        const bool control = point < 0x20u || (point >= 0x7Fu && point < 0xA0u) || point == 0x2028u || point == 0x2029u;
        const bool turns_text = point == 0x061Cu || point == 0x200Eu || point == 0x200Fu ||
                                (point >= 0x202Au && point <= 0x202Eu) || (point >= 0x2066u && point <= 0x2069u);
        if (point < kSmallest[length] || point > 0x10FFFFu || (point >= 0xD800u && point <= 0xDFFFu) || control || turns_text) {
            return false;
        }
        index += length;
    }
    return true;
}
}
