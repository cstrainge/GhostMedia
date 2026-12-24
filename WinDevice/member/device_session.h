#pragma once

#include "audio_source.h"
#include "attached_streams.h"
#include "audio_streams.h"
#include "clipboard_connection.h"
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
    uint64_t speakers = 0u; // What apps play here. Provided.
    std::string speakers_label = "Sound of this computer";
    std::function<std::unique_ptr<AudioSource>()> open_speakers; // For one stream.
    uint64_t microphone = 0u; // The virtual one that apps record from. Used.
    std::string microphone_label = "GhostMedia Microphone";
    MicrophoneSink *microphone_sink = nullptr;
    ClipboardEndpoint *clipboard = nullptr; // One for all sessions.
};

// Runs the sound, microphone and clipboard routes between this computer and one other. A route plays as
// long as the configuration has it. The microphone is only asked for while an app records.
class DeviceSession final : public MemberPeer {
public:
    DeviceSession(const MemberLink &link, const LocalDevices &devices, std::function<void(const std::string &)> log);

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
    void follow_clipboard();
    std::optional<AttachedJob> job(const AttachedRoute &route);
    void list_devices(const gm_member_message &message);

    MemberChannel &channel_;
    const MemberKey own_;
    const MemberKey peer_;
    const LocalDevices &devices_;
    std::map<uint64_t, std::unique_ptr<Speakers>> speakers_; // By the device that plays it.
    std::unique_ptr<Microphone> microphone_;
    uint64_t microphone_from_ = 0u; // The other end's device, or 0 without a route.
    uint64_t recording_ = 0u;       // The one that was asked for.
    bool clipboard_ = false; // The configuration has it for both ends.
    bool sharing_ = false;
    SignedGroup::Ptr followed_;
    AttachedStreams attached_;
    AudioStreams streams_; // Destroyed first: its threads use the sources and the sink.
};

}
