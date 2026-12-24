#pragma once

#include "desk_keeper.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ghostmedia::win {

// Opens the screen on which the user arranges the two computers, or brings it to the front.
// It lives on the calling thread's message loop. The keeper must outlive it.
void open_desk_window(HINSTANCE instance, DeskKeeper &keeper);
void close_desk_window();

}
