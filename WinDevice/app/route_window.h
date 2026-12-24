#pragma once

#include "membership.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <optional>
#include <vector>

namespace ghostmedia::win {

// The controls that the tests use.
constexpr int kRouteCanvas = 201;
constexpr int kRouteList = 202;
constexpr int kRouteDisconnect = 203;
constexpr int kRouteFrom = 204;
constexpr int kRouteTo = 205;
constexpr int kRouteConnect = 206;
constexpr int kRoutePair = 207;
constexpr int kRouteArrange = 208;
constexpr int kRouteHint = 209;

struct RouteWindowActions {
    std::function<std::optional<Membership::View>()> view; // Nothing without a pairing.
    // moved are the old routes of a line that was moved, and empty for a new one.
    std::function<gm_status(const SignedGroup::Ptr &seen, const gm_route_edit &edit, const std::vector<gm_group_route> &moved)> apply;
    std::function<gm_status(const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes)> erase;
    std::function<void()> pair;
    std::function<void()> arrange;
};

// Opens the main window, which shows what is connected with what, or brings it to the front. On
// the hub the user changes it there. It lives on the calling thread's message loop.
HWND open_route_window(HINSTANCE instance, RouteWindowActions actions, int show = SW_SHOWNORMAL);
void close_route_window();

// Handles Tab, the arrow keys and Escape in the window. True if the message needs nothing more.
bool route_window_takes(MSG &message);

}
