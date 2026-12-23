#pragma once

#include "key_map.h"

#include <cstdint>

namespace ghostmedia::win {

// Marks everything that the other computer does here, so that it is never taken for this
// computer's own mouse and keyboard.
inline constexpr uintptr_t kInjectedTag = 0x474D5433u;

void inject_movement(int32_t x, int32_t y);
void inject_wheel(int32_t vertical, int32_t horizontal);
// Buttons are 1 to GM_INPUT_MAX_BUTTON.
void inject_button(uint32_t button, bool down);
// Returns false if this computer has no such key.
bool inject_key(KeyUsage key, bool down);

}
