#pragma once

#include <cstdint>
#include <optional>

namespace ghostmedia::win {

// A physical key as USB HID names it, whatever the keyboard layout says it types.
struct KeyUsage {
    uint32_t page = 0u; // 0x07 keyboard, 0x0C media, or 0 for a key that has no usage here.
    uint32_t usage = 0u;
    bool operator==(const KeyUsage &) const = default;
};

// From what Windows reports with each key: its virtual key, scan code and extended flag.
KeyUsage key_usage(uint32_t virtual_key, uint32_t scan_code, bool extended);

// How to press a key here: by its scan code, so that the user's layout decides what it types,
// or by its virtual key if that is not 0.
struct KeyPress {
    uint16_t virtual_key = 0u;
    uint16_t scan_code = 0u;
    bool extended = false;
};
std::optional<KeyPress> key_press(KeyUsage key);

}
