#pragma once

#include <cstdint>

namespace ghostmedia::win {

// A physical key as USB HID names it, whatever the keyboard layout says it types.
struct KeyUsage {
    uint32_t page = 0u; // 0x07 keyboard, 0x0C media, or 0 for a key that has no usage here.
    uint32_t usage = 0u;
    bool operator==(const KeyUsage &) const = default;
};

// From what Windows reports with each key: its virtual key, scan code and extended flag.
KeyUsage key_usage(uint32_t virtual_key, uint32_t scan_code, bool extended);

}
