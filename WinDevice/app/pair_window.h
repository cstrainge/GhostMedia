#pragma once

#include "pairing_store.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ghostmedia::win {

// The controls that the tests use.
constexpr int kPairOwnId = 101;
constexpr int kPairOtherId = 102;
constexpr int kPairHint = 103;
constexpr int kPairForget = 104;
constexpr int kPairAccept = IDOK; // Enter chooses it.

// Opens the window in which the user pairs this PC with another computer, or brings it to the
// front. It lives on the calling thread's message loop. Returns null if it could not open.
HWND open_pair_window(HINSTANCE instance, const PairingStore &store, int show = SW_SHOWNORMAL);
void close_pair_window();

// Handles Tab, Enter and Escape in the window. True if the message needs nothing more.
bool pair_window_takes(MSG &message);

}
