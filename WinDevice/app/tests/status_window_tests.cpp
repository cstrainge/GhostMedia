// Uses the status window as a user would, without showing it. With a file name it saves a picture.

#include "status_window.h"
#include "window_picture.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace ghostmedia::win;

int failures = 0;

void check(bool good, const char *what) {
    if (!good) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

struct Identity {
    Identity() {
        if (gm_runtime_identity_generate(&identity) != GM_OK || gm_runtime_identity_public_key(identity, {key.data(), key.size()}) != GM_OK) {
            throw std::runtime_error("no identity");
        }
    }
    ~Identity() { gm_runtime_identity_destroy(identity); }
    gm_runtime_identity *identity = nullptr;
    MemberKey key{};
};

gm_member_device device(uint64_t id, uint32_t kind, uint32_t part, const char *label, uint32_t state = GM_MEMBER_DEVICE_READY) {
    gm_member_device made{};
    made.id = id;
    made.kind = kind;
    made.part = part;
    made.state = state;
    strcpy_s(made.label, label);
    return made;
}

void run(const char *file) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("ghostmedia-status-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        const std::filesystem::path &path;
        ~Clean() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } const clean{folder};
    const Identity pc, mac;
    const GroupStore store(folder);
    LocalDevices own;
    own.speakers = 11u;
    own.microphone = 12u;
    own.camera = 13u;
    MembershipConfig config;
    config.identity = pc.identity;
    config.label = "STUDIO-PC";
    config.find = [](const std::atomic<bool> &) { return std::vector<ServerAddress>{}; };
    Membership group(config, store, own);
    check(group.change([&](GroupDraft &draft) {
              draft.members.push_back({mac.key, GM_GROUP_MEMBER, "MacBook Pro"});
              draft.routes = {{GM_GROUP_SOUND, pc.key, mac.key, 11u, 21u}, {GM_GROUP_CAMERA, mac.key, pc.key, 23u, 13u}, {GM_GROUP_INPUT, pc.key, mac.key, 0u, 0u}};
          }) == GM_OK, "a group with three connections");

    Streamer::Status status;
    LocalStops stops;
    bool autostart = false;
    int connections = 0, arrangements = 0, pairings = 0, logs = 0;
    StatusWindowActions actions;
    actions.status = [&] { return status; };
    actions.stops = [&] { return stops; };
    actions.view = [&]() -> std::optional<Membership::View> {
        if (status.state == Streamer::State::not_paired) {
            return std::nullopt;
        }
        Membership::View made = group.view();
        made.members[made.group->place_of(mac.key)] = {true, true, {"MacBook Pro", GM_MEMBER_DEVICE_READY, GM_MEMBER_DEVICE_READY,
            {device(21u, GM_GROUP_SOUND, GM_MEMBER_USES, "Speakers"), device(23u, GM_GROUP_CAMERA, GM_MEMBER_PROVIDES, "Camera", GM_MEMBER_DEVICE_STOPPED)}}};
        return made;
    };
    actions.stop = [&](StatusRow row, bool stop) { (row == kSoundRow ? stops.sound : row == kControlRow ? stops.control : stops.clipboard) = stop; };
    actions.autostart = [&] { return autostart; };
    actions.set_autostart = [&](bool wanted) { autostart = wanted; };
    actions.connections = [&] { ++connections; };
    actions.arrange = [&] { ++arrangements; };
    actions.pair = [&] { ++pairings; };
    actions.log = [&] { ++logs; };

    status.state = Streamer::State::not_paired;
    const HWND window = open_status_window(GetModuleHandleW(nullptr), actions, SW_HIDE);
    check(window != nullptr, "the window opens");
    const auto text = [&](int control) {
        wchar_t found[512]{};
        GetDlgItemTextW(window, control, found, 512);
        return std::wstring(found);
    };
    const auto row = [&](StatusRow which) { return text(kStatusText + which); };
    const auto press = [&](int control) { SendMessageW(window, WM_COMMAND, static_cast<WPARAM>(control), 0); };
    const auto tick = [&] { SendMessageW(window, WM_TIMER, 1u, 0); };
    check(text(kStatusHeadline) == L"Not paired with a computer" && row(kSoundRow) == L"Not connected" && row(kPairedRow) == L"No computer yet", "it says that there is no pairing");

    status.state = Streamer::State::streaming;
    status.server = "MacBook Pro";
    tick();
    check(text(kStatusHeadline) == L"Connected to MacBook Pro" && row(kPairedRow) == L"MacBook Pro", "it follows by itself");
    check(row(kSoundRow) == L"To MacBook Pro", "where the sound goes");
    check(row(kMicrophoneRow) == L"Not connected", "what has no connection");
    check(row(kCameraRow) == L"From MacBook Pro (stopped on MacBook Pro)", "what is in the way, and where");
    check(row(kInputRow) == L"Can go to MacBook Pro" && row(kControlRow) == L"Not connected", "the two directions of control");
    check(row(kLostRow).rfind(L"None", 0u) == 0u, "no sound was lost");
    status.lost_frames = 816u;
    status.mouse_away = true;
    tick();
    check(row(kLostRow).rfind(L"17 ms", 0u) == 0u && row(kInputRow) == L"On MacBook Pro now", "lost sound as time, and where the mouse is");
    status.mouse_away = false;

    press(kStatusStop + kSoundRow);
    check(stops.sound && row(kSoundRow) == L"Paused on this PC" && text(kStatusStop + kSoundRow) == L"Start", "the sound is paused");
    check(text(kStatusHeadline) == L"Connected to MacBook Pro, sound paused", "and the headline says so");
    press(kStatusStop + kSoundRow);
    check(!stops.sound && row(kSoundRow) == L"To MacBook Pro" && text(kStatusStop + kSoundRow) == L"Pause", "and started again");
    press(kStatusStop + kControlRow);
    press(kStatusStop + kClipboardRow);
    check(stops.control && stops.clipboard && row(kControlRow) == L"Stopped on this PC" && text(kStatusStop + kClipboardRow) == L"Use again", "the others stop on their own");
    press(kStatusAutostart);
    check(autostart && IsDlgButtonChecked(window, kStatusAutostart) == BST_CHECKED, "it can start at sign-in");
    for (const int control : {kStatusConnections, kStatusArrange, kStatusPair, kStatusLog}) {
        press(control);
    }
    check(connections == 1 && arrangements == 1 && pairings == 1 && logs == 1, "the way to everything else");
    check(open_status_window(GetModuleHandleW(nullptr), actions, SW_HIDE) == window, "there is only one");
    if (file != nullptr) {
        stops = {};
        tick();
        check(save_picture(window, file), "saving a picture");
    }
    press(IDCANCEL);
    check(IsWindow(window) == FALSE, "Escape closes it");
}

}

int main(int count, char **arguments) {
    try {
        run(count > 1 ? arguments[1] : nullptr);
    } catch (const std::exception &error) {
        std::printf("FAIL: %s\n", error.what());
        ++failures;
    }
    if (failures == 0) {
        std::puts("all status window tests passed");
    }
    return failures == 0 ? 0 : 1;
}
