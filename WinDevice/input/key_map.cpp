#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "key_map.h"

#include <windows.h>

#include <array>
#include <initializer_list>

namespace ghostmedia::win {
namespace {

constexpr uint32_t kKeyboard = 0x07u;
constexpr uint32_t kMedia = 0x0Cu;

// Indexed by scan code; 0 has no usage.
constexpr std::array<uint8_t, 0x80> kPlain = [] {
    std::array<uint8_t, 0x80> map{};
    const auto row = [&map](size_t first, std::initializer_list<uint8_t> usages) {
        for (const uint8_t usage : usages) {
            map[first++] = usage;
        }
    };
    row(0x01, {0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A}); // Escape, 1 to 0, - = Backspace
    row(0x0F, {0x2B, 0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, 0x12, 0x13, 0x2F, 0x30, 0x28}); // Tab, Q to P, [ ] Enter
    row(0x1D, {0xE0, 0x04, 0x16, 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, 0x34, 0x35});       // Control, A to L, ; ' `
    row(0x2A, {0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19, 0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5});       // Shift, \, Z to M, , . / Shift
    row(0x37, {0x55, 0xE2, 0x2C, 0x39});                                                             // Keypad *, Alt, Space, Caps Lock
    row(0x3B, {0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43});                         // F1 to F10
    row(0x45, {0x53, 0x47});                                                                         // Num Lock, Scroll Lock
    row(0x47, {0x5F, 0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59, 0x5A, 0x5B, 0x62, 0x63, 0x46}); // Keypad, Alt+Print Screen
    row(0x56, {0x64, 0x44, 0x45, 0x67});                                                             // Extra key by left Shift, F11, F12, keypad =
    row(0x64, {0x68, 0x69, 0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72});                   // F13 to F23
    row(0x76, {0x73});                                                                               // F24
    map[0x70] = 0x88; map[0x73] = 0x87; map[0x79] = 0x8A; map[0x7B] = 0x8B; map[0x7D] = 0x89; map[0x7E] = 0x85; // Japanese and Brazilian keys
    return map;
}();

uint32_t extended_usage(uint32_t scan_code) {
    switch (scan_code) {
    case 0x1C: return 0x58; // Keypad Enter
    case 0x1D: return 0xE4; // Right Control
    case 0x35: return 0x54; // Keypad /
    case 0x37: return 0x46; // Print Screen
    case 0x38: return 0xE6; // Right Alt
    case 0x47: return 0x4A; // Home
    case 0x48: return 0x52; // Up
    case 0x49: return 0x4B; // Page Up
    case 0x4B: return 0x50; // Left
    case 0x4D: return 0x4F; // Right
    case 0x4F: return 0x4D; // End
    case 0x50: return 0x51; // Down
    case 0x51: return 0x4E; // Page Down
    case 0x52: return 0x49; // Insert
    case 0x53: return 0x4C; // Delete
    case 0x5B: return 0xE3; // Left Windows
    case 0x5C: return 0xE7; // Right Windows
    case 0x5D: return 0x65; // Menu
    default: return 0u;
    }
}

}

KeyUsage key_usage(uint32_t virtual_key, uint32_t scan_code, bool extended) {
    // Longer codes are the Control and Shift that Windows invents for AltGr and the keypad,
    // and VK_PACKET carries a character instead of a key.
    if (scan_code > 0xFFu || virtual_key == VK_PACKET) {
        return {};
    }
    // These have no scan code of their own, or one that Windows reports in an unusual way.
    switch (virtual_key) {
    case VK_VOLUME_MUTE: return {kMedia, 0xE2u};
    case VK_VOLUME_UP: return {kMedia, 0xE9u};
    case VK_VOLUME_DOWN: return {kMedia, 0xEAu};
    case VK_MEDIA_NEXT_TRACK: return {kMedia, 0xB5u};
    case VK_MEDIA_PREV_TRACK: return {kMedia, 0xB6u};
    case VK_MEDIA_STOP: return {kMedia, 0xB7u};
    case VK_MEDIA_PLAY_PAUSE: return {kMedia, 0xCDu};
    case VK_PAUSE:
    case VK_CANCEL: return {kKeyboard, 0x48u};
    case VK_NUMLOCK: return {kKeyboard, 0x53u};
    case VK_SNAPSHOT: return {kKeyboard, 0x46u};
    case VK_RSHIFT: return {kKeyboard, 0xE5u};
    default: break;
    }
    const uint32_t usage = extended                      ? extended_usage(scan_code)
                           : scan_code < kPlain.size() ? kPlain[scan_code]
                                                       : 0u;
    return usage != 0u ? KeyUsage{kKeyboard, usage} : KeyUsage{};
}

std::optional<KeyPress> key_press(KeyUsage key) {
    if (key.page == kMedia) {
        for (uint16_t virtual_key = VK_VOLUME_MUTE; virtual_key <= VK_MEDIA_PLAY_PAUSE; ++virtual_key) {
            if (key_usage(virtual_key, 0u, true) == key) {
                return KeyPress{virtual_key, 0u, true};
            }
        }
        return std::nullopt;
    }
    if (key.page != kKeyboard || key.usage == 0u) {
        return std::nullopt;
    }
    switch (key.usage) { // Their scan codes alone mean something else.
    case 0x46: return KeyPress{VK_SNAPSHOT, 0x37u, true};
    case 0x48: return KeyPress{VK_PAUSE, 0x45u, false};
    case 0x53: return KeyPress{VK_NUMLOCK, 0x45u, true};
    default: break;
    }
    for (uint16_t scan = 1u; scan < kPlain.size(); ++scan) {
        if (kPlain[scan] == key.usage) {
            return KeyPress{0u, scan, false};
        }
        if (extended_usage(scan) == key.usage) {
            return KeyPress{0u, scan, true};
        }
    }
    return std::nullopt;
}

}
