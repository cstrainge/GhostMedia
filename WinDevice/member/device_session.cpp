#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "device_session.h"

#include "camera_connection.h"

#include <windows.h>

#include <algorithm>

#include <utility>

namespace ghostmedia::win {
namespace {

using std::chrono::milliseconds;

constexpr size_t kMaxDevices = 256u; // Far more than any computer has.
constexpr milliseconds kListAgain{2'000};
constexpr milliseconds kCameraSilence{3'000};
constexpr milliseconds kKeyframeInterval{1'000};
constexpr gm_video_profile kVideo{GM_VIDEO_CODEC_H264, 1280u, 720u, 30u};

// Without a lock if it was cancelled first.
std::unique_lock<std::mutex> take_turn(std::mutex &mutex, Wake &wake, const std::atomic<bool> &cancelled) {
    std::unique_lock turn(mutex, std::try_to_lock);
    while (!turn && !cancelled) {
        wake.wait(milliseconds(10));
        (void)turn.try_lock();
    }
    return turn;
}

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

namespace {
bool stopped(const LocalDevices &devices) { return devices.speakers_stopped != nullptr && *devices.speakers_stopped; }
}

class DeviceSession::Speakers final : public PacketSource {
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

class DeviceSession::Microphone final : public PacketSink {
public:
    Microphone(MicrophoneSink &sink, LocalDevices::Turn &turn) : sink_(sink), turn_(turn) {}
    void begin(uint64_t first_timestamp) override {
        const std::lock_guard lock(turn_.mutex);
        if (turn_.owner != nullptr && turn_.owner != this) {
            sink_.end();
        }
        turn_.owner = this;
        sink_.begin(first_timestamp);
    }
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override {
        const std::lock_guard lock(turn_.mutex);
        if (turn_.owner == this) {
            sink_.packet(timestamp, payload);
        }
    }
    void end() override {
        const std::lock_guard lock(turn_.mutex);
        if (turn_.owner == this) {
            turn_.owner = nullptr;
            sink_.end();
        }
    }

private:
    MicrophoneSink &sink_;
    LocalDevices::Turn &turn_;
};

DeviceSession::DeviceSession(const MemberLink &link, const LocalDevices &devices, std::function<void(const std::string &)> log, Listed listed)
    : channel_(link.channel), own_(link.own), peer_(link.peer), devices_(devices),
      attached_(link.channel, {link.identity, link.host, link.port, link.peer, link.peer_digest, link.points,
                               [this](const AttachedRoute &route) { return job(route); }, log}),
      log_(log), listed_(std::move(listed)), streams_(link.channel, streams_config(link, log)) {
    if (devices_.microphone_sink != nullptr) {
        microphone_ = std::make_unique<Microphone>(*devices_.microphone_sink, devices_.microphone_turn);
    }
}

DeviceSession::~DeviceSession() = default;

// Once a minute, and only if something went wrong.
void DeviceSession::report() {
    if (std::chrono::steady_clock::now() < next_report_) {
        return;
    }
    next_report_ += std::chrono::minutes(1);
    std::vector<std::pair<AudioRoute, AudioStreamStats>> now;
    for (const auto &each : speakers_) {
        const AudioRoute route{GM_GROUP_SOUND, devices_.speakers, each.first};
        now.emplace_back(route, streams_.stats(route));
    }
    if (recording_ != 0u) {
        const AudioRoute route{GM_GROUP_MICROPHONE, microphone_from_, devices_.microphone};
        now.emplace_back(route, streams_.stats(route));
    }
    for (const auto &[route, stats] : now) {
        AudioStreamStats before;
        for (const auto &[old_route, old] : reported_) {
            if (old_route == route && old.sent <= stats.sent && old.received <= stats.received) { // Not a new stream.
                before = old;
            }
        }
        const uint64_t skipped = stats.skipped - std::min(before.skipped, stats.skipped);
        const uint64_t failed = stats.send_failures - std::min(before.send_failures, stats.send_failures);
        const uint64_t missing = stats.missing - std::min(before.missing, stats.missing);
        if (route.kind == GM_GROUP_SOUND && (skipped != 0u || failed != 0u)) {
            log_("last minute: skipped packets " + std::to_string(skipped) + ", failed sends " + std::to_string(failed));
        } else if (route.kind == GM_GROUP_MICROPHONE && missing != 0u) {
            log_("last minute: missing microphone packets " + std::to_string(missing));
        }
    }
    reported_ = std::move(now);
}

// A computer that is just joining answers only once it has the group.
void DeviceSession::follow_devices() {
    if (listed_ && list_due_ && !reading_ && channel_.in_step() && std::chrono::steady_clock::now() >= next_list_) {
        list_due_ = false;
        reading_ = true;
        list_ = {};
        read_devices(0u);
    }
}

// Page by page. The rules make sure that the IDs increase, so it ends.
void DeviceSession::read_devices(uint64_t after) {
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST);
    message.after = after;
    channel_.request(message, [this](const gm_member_message &answer) {
        if (answer.form == GM_MEMBER_ERROR || list_.devices.size() > kMaxDevices) {
            reading_ = false;
            list_due_ = true;
            next_list_ = std::chrono::steady_clock::now() + kListAgain;
            return;
        }
        list_.name = answer.name;
        list_.input_state = answer.input_state;
        list_.clipboard_state = answer.clipboard_state;
        list_.devices.insert(list_.devices.end(), answer.devices, answer.devices + answer.device_count);
        if (answer.more != 0u && answer.device_count != 0u) {
            read_devices(answer.devices[answer.device_count - 1u].id);
            return;
        }
        reading_ = false;
        if (!list_due_) { // Otherwise it has changed in the meantime.
            listed_(list_);
        }
    });
}

void DeviceSession::poll() {
    if (channel_.group() != followed_ || stopped(devices_) != speakers_stopped_) {
        follow_routes();
    }
    follow_devices();
    follow_microphone();
    follow_camera();
    follow_shared();
    streams_.poll();
    attached_.poll();
    report();
}

void DeviceSession::follow_routes() {
    followed_ = channel_.group();
    speakers_stopped_ = stopped(devices_);
    std::map<uint64_t, bool> wanted; // The devices there that play this computer's sound.
    uint64_t microphone = 0u;
    camera_from_ = 0u;
    clipboard_ = false;
    bool to_peer = false, from_peer = false;
    if (followed_) {
        const gm_group_config &config = followed_->config();
        const uint32_t peer = followed_->place_of(peer_);
        const uint32_t own = followed_->place_of(own_);
        bool here = false, there = false;
        for (size_t index = 0u; index < config.route_count; ++index) {
            const gm_group_route &route = config.routes[index];
            // The rules check each route again. This only finds what to ask for.
            if (route.kind == GM_GROUP_SOUND && route.to == peer && route.from_device == devices_.speakers && devices_.speakers != 0u) {
                if (speakers_stopped_) {
                    continue;
                }
                wanted[route.to_device] = true;
            } else if (route.kind == GM_GROUP_MICROPHONE && route.from == peer && route.to_device == devices_.microphone && devices_.microphone != 0u) {
                microphone = route.from_device;
            } else if (route.kind == GM_GROUP_CAMERA && route.from == peer && route.to_device == devices_.camera && devices_.camera != 0u) {
                camera_from_ = route.from_device;
            } else if (route.kind == GM_GROUP_CLIPBOARD) {
                here = here || route.from == own;
                there = there || route.from == peer;
            } else if (route.kind == GM_GROUP_INPUT) {
                to_peer = to_peer || (route.from == own && route.to == peer);
                from_peer = from_peer || (route.from == peer && route.to == own);
            }
        }
        clipboard_ = here && there;
    }
    input_routes_->to_peer = to_peer;
    input_routes_->from_peer = from_peer;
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

void DeviceSession::follow_microphone() {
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

void DeviceSession::follow_camera() {
    const bool in_use = devices_.camera_sink != nullptr && devices_.camera_sink->in_use() != 0u;
    const uint64_t wanted = in_use ? camera_from_ : 0u;
    const AttachedRoute route{GM_GROUP_CAMERA, looking_, devices_.camera};
    if (wanted == looking_) {
        const auto now = std::chrono::steady_clock::now();
        if (looking_ != 0u && *needs_keyframe_ && now >= next_keyframe_) {
            next_keyframe_ = now + kKeyframeInterval;
            attached_.request_keyframe(route);
        }
        return;
    }
    if (looking_ != 0u) {
        attached_.stop(route);
    }
    looking_ = wanted;
    if (wanted == 0u) {
        return;
    }
    needs_keyframe_ = std::make_shared<std::atomic<bool>>(false);
    attached_.want({GM_GROUP_CAMERA, wanted, devices_.camera},
                   {[&devices = devices_, needs_keyframe = needs_keyframe_, log = log_](gm_runtime_tls_session *tls, Wake &wake, const std::atomic<bool> &cancelled) {
                        const auto turn = take_turn(devices.camera_turn, wake, cancelled);
                        *needs_keyframe = false;
                        if (turn) {
                            receive_camera(tls, *devices.camera_sink, *needs_keyframe, cancelled, kCameraSilence, log);
                        }
                    }},
                   kVideo);
}

void DeviceSession::follow_shared() {
    if (channel_.in_step()) {
        const MemberDevices now = devices_of(devices_);
        const bool changed = now.input_state != told_input_state_ || now.clipboard_state != told_clipboard_state_ || stopped(devices_) != told_speakers_stopped_;
        if (std::exchange(told_input_state_, now.input_state) != 0u && changed) {
            channel_.tell(member_message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_DEVICE_CHANGED));
        }
        told_clipboard_state_ = now.clipboard_state;
        told_speakers_stopped_ = stopped(devices_);
    }
    share(GM_GROUP_CLIPBOARD, clipboard_, clipboard_shared_);
    share(GM_GROUP_INPUT, input_routes_->to_peer || input_routes_->from_peer, input_shared_);
}

// The session's opener asks for the stream. The other end only allows it.
void DeviceSession::share(uint32_t kind, bool wanted, bool &shared) {
    const AttachedRoute route{kind, 0u, 0u};
    std::optional<AttachedJob> work = wanted ? job(route) : std::nullopt;
    if (std::exchange(shared, work.has_value()) == work.has_value()) {
        return;
    }
    if (!channel_.opener()) {
        if (!work) {
            attached_.withdraw(kind, "permission_withdrawn");
        }
    } else if (work) {
        attached_.want(route, std::move(*work));
    } else {
        attached_.stop(route);
    }
}

std::optional<AttachedJob> DeviceSession::job(const AttachedRoute &route) {
    if (route.kind == GM_GROUP_CLIPBOARD && devices_.clipboard != nullptr && devices_.clipboard->enabled()) {
        return AttachedJob{[endpoint = devices_.clipboard, peer = peer_](gm_runtime_tls_session *tls, Wake &wake, const std::atomic<bool> &cancelled) {
                               share_clipboard(tls, peer, *endpoint, wake, cancelled);
                           },
                           kClipboardSendBufferBytes};
    }
    if (route.kind == GM_GROUP_INPUT && devices_.input != nullptr && devices_.input->enabled()) {
        return AttachedJob{[&devices = devices_, peer = InputPeer{channel_.opener(), input_routes_}, log = log_](
                               gm_runtime_tls_session *tls, Wake &wake, const std::atomic<bool> &cancelled) {
                               SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                               if (const auto turn = take_turn(devices.input_turn, wake, cancelled)) {
                                   share_input(tls, peer, *devices.input, wake, cancelled, log);
                               }
                           },
                           kInputSendBufferBytes};
    }
    return std::nullopt;
}

void DeviceSession::request(const gm_member_message &message) {
    if (streams_.request(message) || attached_.request(message)) {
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

MemberDevices devices_of(const LocalDevices &devices) {
    MemberDevices made;
    made.name = devices.name;
    const auto add = [&](uint64_t id, uint32_t kind, uint32_t part, const std::string &label, bool is_stopped = false) {
        if (id != 0u) {
            gm_member_device device{};
            device.id = id;
            device.kind = kind;
            device.part = part;
            device.state = is_stopped ? GM_MEMBER_DEVICE_STOPPED : GM_MEMBER_DEVICE_READY;
            set_text(device.label, label);
            made.devices.push_back(device);
        }
    };
    made.input_state = devices.input == nullptr ? GM_MEMBER_DEVICE_MISSING : devices.input->allows_control() ? GM_MEMBER_DEVICE_READY : GM_MEMBER_DEVICE_STOPPED;
    made.clipboard_state = devices.clipboard == nullptr ? GM_MEMBER_DEVICE_MISSING : devices.clipboard->enabled() ? GM_MEMBER_DEVICE_READY : GM_MEMBER_DEVICE_STOPPED;
    add(devices.speakers, GM_GROUP_SOUND, GM_MEMBER_PROVIDES, devices.speakers_label, stopped(devices));
    add(devices.microphone, GM_GROUP_MICROPHONE, GM_MEMBER_USES, devices.microphone_label);
    add(devices.camera, GM_GROUP_CAMERA, GM_MEMBER_USES, devices.camera_label);
    std::sort(made.devices.begin(), made.devices.end(), [](const gm_member_device &a, const gm_member_device &b) { return a.id < b.id; });
    return made;
}

void DeviceSession::list_devices(const gm_member_message &message) {
    const MemberDevices all = devices_of(devices_);
    gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
    set_text(result.name, all.name);
    result.input_state = all.input_state;
    result.clipboard_state = all.clipboard_state;
    for (const gm_member_device &device : all.devices) {
        if (device.id <= message.after) {
            continue;
        }
        if (result.device_count == GM_MEMBER_MAX_DEVICES) {
            result.more = 1u;
            break;
        }
        result.devices[result.device_count++] = device;
    }
    channel_.answer(result);
}

void DeviceSession::event(const gm_member_message &message) {
    if (message.kind == GM_MEMBER_EVENT_DEVICE_CHANGED) {
        list_due_ = true;
    } else {
        (void)(streams_.event(message) || attached_.event(message));
    }
}
void DeviceSession::ended(const std::vector<gm_session_stream> &streams) {
    streams_.ended(streams);
    attached_.ended(streams);
}
void DeviceSession::group_changed() {
    streams_.group_changed();
    attached_.group_changed();
}

}
