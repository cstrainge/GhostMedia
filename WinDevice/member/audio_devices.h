#pragma once

#include "audio_source.h"
#include "audio_streams.h"
#include "member_network.h"
#include "microphone_feeder.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ghostmedia::win {

// What this computer has. An ID of 0 means that it is not there.
struct AudioDevices {
    uint64_t speakers = 0u; // What apps play here. Provided.
    std::string speakers_label = "Sound of this computer";
    std::function<std::unique_ptr<AudioSource>()> open_speakers; // For one stream.
    uint64_t microphone = 0u; // The virtual one that apps record from. Used.
    std::string microphone_label = "GhostMedia Microphone";
    MicrophoneSink *microphone_sink = nullptr;
};

// Runs the sound and microphone routes between this computer and one other. A route plays as
// long as the configuration has it. The microphone is only asked for while an app records.
class AudioSession final : public MemberPeer {
public:
    AudioSession(const MemberLink &link, const AudioDevices &devices, std::function<void(const std::string &)> log);

    ~AudioSession() override;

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
    void list_devices(const gm_member_message &message);

    MemberChannel &channel_;
    const MemberKey peer_;
    const AudioDevices &devices_;
    std::map<uint64_t, std::unique_ptr<Speakers>> speakers_; // By the device that plays it.
    std::unique_ptr<Microphone> microphone_;
    uint64_t microphone_from_ = 0u; // The other end's device, or 0 without a route.
    uint64_t recording_ = 0u;       // The one that was asked for.
    SignedGroup::Ptr followed_;
    AudioStreams streams_; // Destroyed first: its threads use the sources and the sink.
};

}
