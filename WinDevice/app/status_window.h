#pragma once

#include "streamer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <functional>
#include <optional>
#include <string>

namespace ghostmedia::win {

// The controls that the tests use.
constexpr int kStatusHeadline = 301;
constexpr int kStatusAutostart = 302;
constexpr int kStatusConnections = 303;
constexpr int kStatusArrange = 304;
constexpr int kStatusPair = 305;
constexpr int kStatusLog = 306;
constexpr int kStatusText = 310; // One for each row, followed by its button.
constexpr int kStatusStop = 330;

enum StatusRow { kSoundRow, kMicrophoneRow, kCameraRow, kInputRow, kControlRow, kClipboardRow, kLostRow, kPairedRow, kStatusRows };

// What the user of this PC has stopped here. Each has a button in its row.
struct LocalStops {
    bool sound = false;
    bool control = false;
    bool clipboard = false;
};

// In one line, for the menu, the icon and the top of the window.
std::wstring status_headline(const Streamer::Status &status, const LocalStops &stops);
// The rows of the window.
std::array<std::wstring, kStatusRows> status_rows(const Streamer::Status &status, const LocalStops &stops, const std::optional<Membership::View> &view);

struct StatusWindowActions {
    std::function<Streamer::Status()> status;
    std::function<LocalStops()> stops;
    std::function<std::optional<Membership::View>()> view;
    std::function<void(StatusRow row, bool stop)> stop; // The sound, the control or the clipboard.
    std::function<bool()> autostart;                    // Without it, the window does not offer that.
    std::function<void(bool)> set_autostart;
    std::function<void()> connections;
    std::function<void()> arrange;
    std::function<void()> pair;
    std::function<void()> log;
};

// Opens the window with what GhostMedia is doing now, or brings it to the front. It lives on the
// calling thread's message loop.
HWND open_status_window(HINSTANCE instance, StatusWindowActions actions, int show = SW_SHOWNORMAL);
void close_status_window();

// Handles Tab, Enter and Escape in the window. True if the message needs nothing more.
bool status_window_takes(MSG &message);

}
