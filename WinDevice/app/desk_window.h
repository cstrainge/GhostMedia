#pragma once

#include "desk_keeper.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>

namespace ghostmedia::win {

struct DeskWindowActions {
    std::function<bool()> shares;
    std::function<void(bool)> set_share;
};

// Opens the screen on which the user arranges the two computers, or brings it to the front.
// It lives on the calling thread's message loop. The keeper must outlive it.
void open_desk_window(HINSTANCE instance, DeskKeeper &keeper, DeskWindowActions actions);
void close_desk_window();

}
