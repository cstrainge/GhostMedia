#include "streamer.h"

#include "camera_feeder.h"
#include "membership.h"
#include "mouse_sharing.h"
#include "windows_clipboard.h"
#include "loopback_source.h"
#include "microphone_feeder.h"
#include "pairing_store.h"
#include "server_announcer.h"
#include "virtual_camera.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <algorithm>
#include <windows.h>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <optional>
#include <system_error>
#include <utility>

namespace ghostmedia::win {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr uint16_t kPlayoutTargetMs = 120u; // Rides out ordinary Wi-Fi delays.
// Measured with 14 claps on 2026-12-22: the voice reached an app 111 ms after the picture.
constexpr auto kPictureDelay = milliseconds(110);
constexpr uint16_t kPort = 51837u; // Any other will do if another program has it.
constexpr uint16_t kTrialPort = 51857u;
constexpr uintmax_t kMaxLogBytes = 2'000'000u;

std::string computer_name() {
    wchar_t wide[256]{};
    DWORD size = ARRAYSIZE(wide);
    char name[256]{};
    if (!GetComputerNameExW(ComputerNamePhysicalDnsHostname, wide, &size) ||
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, name, static_cast<int>(sizeof(name)), nullptr, nullptr) == 0 || name[0] == '\0' ||
        std::strlen(name) > GM_GROUP_LABEL_BYTES) {
        return "Windows PC";
    }
    return name;
}

// Offers the camera to Windows from a thread of its own. That can take seconds, and the
// sound must not wait for it.
class CameraInWindows {
public:
    explicit CameraInWindows(std::function<void(const std::string &)> log)
        : log_(std::move(log)), thread_([this] { run(); }) {}
    ~CameraInWindows() {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }
    CameraInWindows(const CameraInWindows &) = delete;
    CameraInWindows &operator=(const CameraInWindows &) = delete;

private:
    void run() {
        try {
            const VirtualCamera camera;
            log_("GhostMedia camera ready");
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return stop_; });
        } catch (const std::exception &error) {
            log_(std::string("continuing without the camera: ") + error.what());
        }
    }

    const std::function<void(const std::string &)> log_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool stop_ = false;
    std::thread thread_;
};

}

LogFile::LogFile(std::filesystem::path path) : path_(std::move(path)) {
    std::filesystem::create_directories(path_.parent_path());
    open();
}

void LogFile::open() {
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path_, error);
    file_.close();
    file_.clear();
    file_.open(path_, !error && size > kMaxLogBytes ? std::ios::trunc : std::ios::app);
}

void LogFile::write(const std::string &message) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char time[32];
    std::snprintf(time, sizeof(time), "%04u-%02u-%02u %02u:%02u:%02u.%03u ", now.wYear, now.wMonth, now.wDay, now.wHour,
                  now.wMinute, now.wSecond, now.wMilliseconds);
    const std::lock_guard lock(mutex_);
    if (file_.tellp() > static_cast<std::streamoff>(kMaxLogBytes)) {
        open();
    }
    file_ << time << message << std::endl;
}

Streamer::Streamer(std::string host, uint16_t port, SaveAddress save_address, OldChoices old, Stops stops, DeskKeeper &desk, LogFile &log)
    : address_{std::move(host), port}, save_address_(std::move(save_address)), desk_(desk), log_(log), old_(std::move(old)),
      sound_stopped_(stops.sound), allow_control_(!stops.control), share_clipboard_(!stops.clipboard), thread_([this] { run(); }) {}

Streamer::~Streamer() {
    quit_ = true;
    thread_.join();
}

Streamer::Status Streamer::status() const {
    const std::lock_guard lock(mutex_);
    return status_;
}

bool Streamer::stop(milliseconds timeout) {
    quit_ = true;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!finished_ && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(milliseconds(20));
    }
    return finished_;
}

ServerAddress Streamer::address() const {
    const std::lock_guard lock(mutex_);
    return address_;
}

std::optional<Membership::View> Streamer::group() const {
    {
        const std::lock_guard lock(member_mutex_);
        if (member_ != nullptr) {
            return member_->view();
        }
    }
    return status().state == State::not_paired ? std::nullopt : std::optional(Membership::View{});
}

gm_status Streamer::edit(const std::function<gm_status(Membership &)> &change) {
    const std::lock_guard lock(member_mutex_);
    try {
        return member_ == nullptr ? GM_STATE_CONFLICT : change(*member_);
    } catch (const std::exception &error) {
        log_.write(std::string("the connections could not be changed: ") + error.what());
        return GM_INTERNAL;
    }
}

gm_status Streamer::apply(const SignedGroup::Ptr &seen, const gm_route_edit &wanted, const std::vector<gm_group_route> &moved) {
    return edit([&](Membership &member) { return member.apply(seen, wanted, moved); });
}

gm_status Streamer::erase(const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes) {
    return edit([&](Membership &member) { return member.erase(seen, routes); });
}

void Streamer::set_state(State state) {
    const std::lock_guard lock(mutex_);
    status_.state = state;
}

void Streamer::pause(milliseconds length) const {
    const auto end = std::chrono::steady_clock::now() + length;
    while (!quit_ && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(milliseconds(50));
    }
}

void Streamer::run() {
    std::string last_problem;
    while (!quit_) {
        try {
            stream_while_paired();
            last_problem.clear();
        } catch (const std::exception &error) {
            set_state(State::failed);
            if (error.what() != last_problem) {
                last_problem = error.what();
                log_.write("error: " + last_problem);
            }
            pause(seconds(5));
        }
    }
    finished_ = true;
}

// Returns when asked to quit, or when the pairing is missing or was removed.
void Streamer::stream_while_paired() {
    const PairingStore store = PairingStore::for_current_user();
    const std::optional<PairedServer> server = store.server();
    const GroupStore groups = GroupStore::for_current_user();
    if (!server || !store.may_connect(server->digest)) {
        if (groups.load().empty()) { // So that a later pairing is not taken for one of 0.2.
            groups.save({new_group(store.load_or_create_identity().get(), computer_name())});
        }
        set_state(State::not_paired);
        desk_.close();
        pause(seconds(1));
        return;
    }
    // The name that it gives itself, once it has been here. The pairing has only a placeholder.
    const auto name_in = [&](const SignedGroup::Ptr &group) {
        if (group) {
            for (const GroupDraft::Member &each : GroupDraft(*group).members) {
                if (key_digest(each.key) == server->digest) {
                    return each.label;
                }
            }
        }
        return server->label;
    };
    const std::vector<SignedGroup::Ptr> saved = groups.load();
    const std::string name = name_in(saved.empty() ? nullptr : saved.back());
    {
        const std::lock_guard lock(mutex_);
        status_ = {State::connecting, name, false, false, false, false, 0u};
    }

    desk_.open(encode_peer_id(server->digest), name);

    const RuntimeIdentity identity = store.load_or_create_identity();
    const auto log = [this](const std::string &message) { log_.write(message); };

    // Everything that the sessions use has to outlive the hub.
    LocalDevices devices;
    devices.name = computer_name();
    LoopbackSource sound(log);
    devices.speakers = groups.device_id("speakers");
    devices.open_speakers = [&sound] { return sound.tap(); };
    devices.speakers_stopped = &sound_stopped_;
    MicrophoneFeeder microphone([] { return std::make_unique<MicrophoneDevice>(); }, kPlayoutTargetMs, log);
    devices.microphone = groups.device_id("microphone");
    devices.microphone_sink = &microphone;
    MouseSharing mouse(allow_control_, desk_, log);
    devices.input = &mouse;
    std::unique_ptr<WindowsClipboard> clipboard;
    try {
        ClipboardKey own{};
        if (gm_runtime_identity_public_key(identity.get(), {own.data(), own.size()}) != GM_OK) {
            throw std::runtime_error("this computer's key could not be read");
        }
        clipboard = std::make_unique<WindowsClipboard>(share_clipboard_, own, log);
        devices.clipboard = clipboard.get();
    } catch (const std::exception &error) {
        log(std::string("continuing without the clipboard: ") + error.what());
    }
    // The sound works without the camera, for example before it is installed.
    std::unique_ptr<CameraFeeder> camera;
    std::unique_ptr<CameraInWindows> camera_in_windows;
    devices.camera = groups.device_id("camera"); // Keeps its route while it does not work.
    try {
        // Windows has one GhostMedia camera, which the installed version may be using.
        if (const HANDLE installed = trial() ? OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\GhostMediaApp") : nullptr; installed != nullptr) {
            CloseHandle(installed);
            throw std::runtime_error("the installed version has it");
        }
        camera = std::make_unique<CameraFeeder>(kPictureDelay, log);
        camera_in_windows = std::make_unique<CameraInWindows>(log);
        devices.camera_sink = camera.get();
    } catch (const std::exception &error) {
        log(std::string("continuing without the camera: ") + error.what());
    }

    MembershipConfig config;
    config.identity = identity.get();
    config.label = devices.name;
    config.port = trial() ? kTrialPort : kPort;
    config.log = log;
    // The last address needs no search. Every other time, look whether there is a new one.
    config.find = [this, search = false](const std::atomic<bool> &stop) mutable {
        const ServerAddress last = address();
        std::vector<ServerAddress> all;
        if (!last.host.empty()) {
            all.push_back(last);
        }
        if (std::exchange(search, !search) || all.empty()) {
            for (const ServerAddress &each : find_members(seconds(2), stop)) {
                if (each != last) {
                    all.push_back(each);
                }
            }
        }
        return all;
    };
    config.reached = [this](const ServerAddress &now) {
        {
            const std::lock_guard lock(mutex_);
            if (now == address_) {
                return;
            }
            address_ = now;
        }
        save_address_(now.host, now.port);
        log_.write("the other computer's address is now " + now.host + ":" + std::to_string(now.port));
    };
    // Only the first start after 0.2 has no group beside its pairing.
    Approval approval{server->digest, server->label, groups.load().empty()};
    approval.control_other = old_.share_mouse && approval.upgrade;
    approval.controlled = old_.allow_control && approval.upgrade;
    approval.clipboard = old_.share_clipboard && approval.upgrade;
    for (const Approval &each : groups.approvals()) { // From before a restart.
        if (each.digest == server->digest) {
            approval = each;
        }
    }
    std::unique_ptr<Membership> hub;
    try {
        hub = std::make_unique<Membership>(config, groups, devices);
    } catch (const std::exception &error) {
        log(std::string("trying another port: ") + error.what());
        config.port = 0u;
        hub = std::make_unique<Membership>(config, groups, devices);
    }
    const std::vector<GroupDraft::Member> members = GroupDraft(*hub->group()).members;
    if (std::none_of(members.begin(), members.end(), [&](const GroupDraft::Member &each) { return key_digest(each.key) == server->digest; })) {
        hub->approve(approval);
    }
    if (old_.any) { // Saved in the approval now, or too old to matter.
        old_.forget();
    }
    struct Shown { // To the routing screen, until the hub ends.
        Shown(Streamer &streamer, Membership &member) : streamer_(streamer) { set(&member); }
        ~Shown() { set(nullptr); }
        void set(Membership *member) {
            const std::lock_guard lock(streamer_.member_mutex_);
            streamer_.member_ = member;
        }
        Streamer &streamer_;
    } const shown(*this, *hub);
    std::unique_ptr<ServerAnnouncer> announcer;
    try {
        announcer = std::make_unique<ServerAnnouncer>(hub->port());
    } catch (const std::exception &error) {
        log(std::string("other computers cannot find this one: ") + error.what()); // This one can find them.
    }

    uint64_t dropped = sound.tap_frames_dropped();
    for (int step = 1; !quit_; ++step) {
        std::this_thread::sleep_for(milliseconds(50));
        hub->poll();
        if (step % 5 == 0) {
            const bool connected = !hub->connected().empty();
            const std::string now = name_in(hub->group());
            const std::lock_guard lock(mutex_);
            status_.state = connected ? State::streaming : State::connecting;
            status_.server = now;
            status_.microphone_in_use = connected && microphone.recording() != 0u;
            status_.camera_in_use = connected && camera && camera->in_use() != 0u;
            status_.mouse_away = mouse.away();
            status_.controlled = mouse.controlled();
            status_.lost_frames = sound.tap_frames_dropped();
        }
        if (step % 20 == 0) {
            const std::optional<PairedServer> now = store.server();
            if (!now || now->digest != server->digest || !store.may_connect(server->digest)) {
                log("the pairing was removed or replaced");
                (void)hub->remove(server->digest);
                return;
            }
        }
        if (step % 1'200 == 0) {
            const uint64_t now = sound.tap_frames_dropped();
            if (now != dropped) {
                log("last minute: dropped frames " + std::to_string(now - dropped));
            }
            dropped = now;
        }
    }
}

}
