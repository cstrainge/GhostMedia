#pragma once

#include "audio_source.h"
#include "attached_streams.h"
#include "camera_sink.h"
#include "audio_streams.h"
#include "clipboard_connection.h"
#include "input_connection.h"
#include "member_network.h"
#include "microphone_feeder.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ghostmedia::win {

// What this computer has. An ID of 0 means that it is not there.
struct LocalDevices {
    std::string name = "Windows PC"; // This computer's own.
    uint64_t speakers = 0u; // What apps play here. Provided.
    std::string speakers_label = "Sound of this computer";
    std::function<std::unique_ptr<AudioSource>()> open_speakers; // For one stream.
    const std::atomic<bool> *speakers_stopped = nullptr; // By the user of this computer, whatever the routes say.
    uint64_t microphone = 0u; // The virtual one that apps record from. Used.
    std::string microphone_label = "GhostMedia Microphone";
    MicrophoneSink *microphone_sink = nullptr;
    uint64_t camera = 0u; // The virtual one that apps look through. Used.
    std::string camera_label = "GhostMedia Camera";
    CameraSink *camera_sink = nullptr;
    ClipboardEndpoint *clipboard = nullptr; // One for all sessions.

    InputEndpoint *input = nullptr; // One for all sessions, but it serves only one at a time.

    // When a route moves, the session that had the device can end after the next one has begun.
    struct Turn {
        std::mutex mutex;
        const void *owner = nullptr;
    };
    mutable Turn microphone_turn;
    mutable std::mutex camera_turn; // Held as long as video arrives.
    mutable std::mutex input_turn;  // Held as long as the endpoint is connected.
};

// What a computer says that it has.
struct MemberDevices {
    std::string name; // The computer's own.
    uint32_t input_state = GM_MEMBER_DEVICE_READY;
    uint32_t clipboard_state = GM_MEMBER_DEVICE_READY;
    std::vector<gm_member_device> devices; // In the order of their IDs.
};
MemberDevices devices_of(const LocalDevices &devices);

// Runs the sound, microphone, camera, clipboard and input routes between this computer and one
// other.
// Sound plays as long as the configuration has the route. The microphone and camera are only
// asked for while an app uses them.
class DeviceSession final : public MemberPeer {
public:
    using Listed = std::function<void(const MemberDevices &)>;

    // listed gets the other end's devices, at the start and after every change of them.
    DeviceSession(const MemberLink &link, const LocalDevices &devices, std::function<void(const std::string &)> log, Listed listed = {});

    ~DeviceSession() override;

    void poll() override;
    void request(const gm_member_message &message) override;
    void event(const gm_member_message &message) override;
    void ended(const std::vector<gm_session_stream> &streams) override;
    void group_changed() override;

    AudioStreams &streams() { return streams_; }

private:
    class Speakers;
    class Microphone;

    void follow_routes();
    void follow_microphone();
    void follow_camera();
    void follow_shared();
    void share(uint32_t kind, bool wanted, bool &shared);
    std::optional<AttachedJob> job(const AttachedRoute &route);
    void list_devices(const gm_member_message &message);
    void follow_devices();
    void report();
    void read_devices(uint64_t after);

    MemberChannel &channel_;
    const MemberKey own_;
    const MemberKey peer_;
    const LocalDevices &devices_;
    std::map<uint64_t, std::unique_ptr<Speakers>> speakers_; // By the device that plays it.
    std::unique_ptr<Microphone> microphone_;
    uint64_t microphone_from_ = 0u; // The other end's device, or 0 without a route.
    uint64_t recording_ = 0u;       // The one that was asked for.
    uint64_t camera_from_ = 0u;
    uint64_t looking_ = 0u; // The camera that was asked for.
    std::shared_ptr<std::atomic<bool>> needs_keyframe_;
    std::chrono::steady_clock::time_point next_keyframe_{};
    bool clipboard_ = false; // The configuration has it for both ends.
    bool clipboard_shared_ = false;
    const std::shared_ptr<InputRoutes> input_routes_ = std::make_shared<InputRoutes>();
    bool input_shared_ = false;
    SignedGroup::Ptr followed_;
    const std::function<void(const std::string &)> log_;
    const Listed listed_;
    std::chrono::steady_clock::time_point next_report_ = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    std::vector<std::pair<AudioRoute, AudioStreamStats>> reported_;
    uint32_t told_input_state_ = 0u;     // What the other end can know.
    uint32_t told_clipboard_state_ = 0u;
    bool told_speakers_stopped_ = false;
    bool speakers_stopped_ = false; // As the routes were followed last.
    MemberDevices list_; // As far as it has arrived.
    bool list_due_ = true;
    bool reading_ = false;
    std::chrono::steady_clock::time_point next_list_{};
    AttachedStreams attached_;
    AudioStreams streams_; // Destroyed first: its threads use the sources and the sink.
};

}
