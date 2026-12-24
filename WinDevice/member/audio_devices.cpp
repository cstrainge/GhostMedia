#include "audio_devices.h"

#include <utility>

namespace ghostmedia::win {
namespace {

AudioStreamsConfig streams_config(const MemberLink &link, std::function<void(const std::string &)> log) {
    AudioStreamsConfig config;
    config.tls = link.tls;
    config.udp = link.udp;
    config.host = link.host;
    config.own_digest = link.own_digest;
    config.peer_digest = link.peer_digest;
    config.log = std::move(log);
    return config;
}

}

class AudioSession::Speakers final : public PacketSource {
public:
    explicit Speakers(std::unique_ptr<AudioSource> source) : source_(std::move(source)) {}
    void render(uint64_t first_frame, std::span<uint8_t> payload) override {
        source_->render(first_frame, packet_);
        for (size_t sample = 0u; sample < packet_.size() && sample * 2u + 1u < payload.size(); ++sample) {
            const auto value = static_cast<uint16_t>(packet_[sample]);
            payload[sample * 2u] = static_cast<uint8_t>(value & 0xffu);
            payload[sample * 2u + 1u] = static_cast<uint8_t>(value >> 8u);
        }
    }

private:
    const std::unique_ptr<AudioSource> source_;
    PcmPacket packet_{};
};

class AudioSession::Microphone final : public PacketSink {
public:
    explicit Microphone(MicrophoneSink &sink) : sink_(sink) {}
    void begin(uint64_t first_timestamp) override { sink_.begin(first_timestamp); }
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override { sink_.packet(timestamp, payload); }
    void end() override { sink_.end(); }

private:
    MicrophoneSink &sink_;
};

AudioSession::AudioSession(const MemberLink &link, const AudioDevices &devices, std::function<void(const std::string &)> log)
    : channel_(link.channel), peer_(link.peer), devices_(devices), streams_(link.channel, streams_config(link, std::move(log))) {
    if (devices_.microphone_sink != nullptr) {
        microphone_ = std::make_unique<Microphone>(*devices_.microphone_sink);
    }
}

AudioSession::~AudioSession() = default;

void AudioSession::poll() {
    if (channel_.group() != followed_) {
        follow_routes();
    }
    follow_microphone();
    streams_.poll();
}

void AudioSession::follow_routes() {
    followed_ = channel_.group();
    std::map<uint64_t, bool> wanted; // The devices there that play this computer's sound.
    uint64_t microphone = 0u;
    if (followed_) {
        const gm_group_config &config = followed_->config();
        const uint32_t peer = followed_->place_of(peer_);
        for (size_t index = 0u; index < config.route_count; ++index) {
            const gm_group_route &route = config.routes[index];
            // The rules check each route again. This only finds what to ask for.
            if (route.kind == GM_GROUP_SOUND && route.to == peer && route.from_device == devices_.speakers && devices_.speakers != 0u) {
                wanted[route.to_device] = true;
            } else if (route.kind == GM_GROUP_MICROPHONE && route.from == peer && route.to_device == devices_.microphone && devices_.microphone != 0u) {
                microphone = route.from_device;
            }
        }
    }
    for (auto each = speakers_.begin(); each != speakers_.end();) {
        if (wanted.count(each->first) == 0u) {
            streams_.stop({GM_GROUP_SOUND, devices_.speakers, each->first});
            each = speakers_.erase(each);
        } else {
            ++each;
        }
    }
    for (const auto &[to, yes] : wanted) {
        if (speakers_.count(to) == 0u) {
            speakers_[to] = std::make_unique<Speakers>(devices_.open_speakers());
            streams_.play(devices_.speakers, to, *speakers_[to]);
        }
    }
    if (microphone != microphone_from_) {
        if (recording_ != 0u) {
            streams_.stop({GM_GROUP_MICROPHONE, microphone_from_, devices_.microphone});
            recording_ = 0u;
        }
        microphone_from_ = microphone;
    }
}

void AudioSession::follow_microphone() {
    if (!microphone_ || microphone_from_ == 0u) {
        return;
    }
    const uint64_t recording = devices_.microphone_sink->recording();
    if (recording == recording_) {
        return;
    }
    // Another recording starts afresh, so that it never begins with old sound.
    const AudioRoute route{GM_GROUP_MICROPHONE, microphone_from_, devices_.microphone};
    if (recording_ != 0u) {
        streams_.stop(route);
    }
    recording_ = recording;
    if (recording != 0u) {
        streams_.record(route.from, route.to, *microphone_);
    }
}

void AudioSession::request(const gm_member_message &message) {
    if (streams_.request(message)) {
        return;
    }
    if (message.kind == GM_MEMBER_DEVICE_LIST) {
        list_devices(message);
    } else if (message.kind == GM_MEMBER_STREAM_OPEN) {
        channel_.refuse("DEVICE_UNAVAILABLE", true);
    } else {
        channel_.refuse("NOT_FOUND", false);
    }
}

void AudioSession::list_devices(const gm_member_message &message) {
    gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
    std::map<uint64_t, gm_member_device> all; // In the order of their IDs.
    const auto add = [&](uint64_t id, uint32_t kind, uint32_t part, const std::string &label) {
        if (id > message.after) {
            gm_member_device device{};
            device.id = id;
            device.kind = kind;
            device.part = part;
            device.state = GM_MEMBER_DEVICE_READY;
            set_text(device.label, label);
            all[id] = device;
        }
    };
    add(devices_.speakers, GM_GROUP_SOUND, GM_MEMBER_PROVIDES, devices_.speakers_label);
    add(devices_.microphone, GM_GROUP_MICROPHONE, GM_MEMBER_USES, devices_.microphone_label);
    for (const auto &[id, device] : all) {
        if (result.device_count == GM_MEMBER_MAX_DEVICES) {
            result.more = 1u;
            break;
        }
        result.devices[result.device_count++] = device;
    }
    channel_.answer(result);
}

void AudioSession::event(const gm_member_message &message) { (void)streams_.event(message); }
void AudioSession::ended(const std::vector<gm_session_stream> &streams) { streams_.ended(streams); }
void AudioSession::group_changed() { streams_.group_changed(); }

}
