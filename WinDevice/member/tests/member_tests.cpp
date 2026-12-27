// Two members talk over loopback TLS, each on its own thread.

#include "device_session.h"
#include "membership.h"
#include "audio_streams.h"
#include "member_channel.h"
#include "member_network.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <crtdbg.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace {
using namespace ghostmedia::win;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

std::atomic<int> failures{0};
std::atomic<int> acceptor_stalls_ms{0}; // Right after the hello.

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::cerr << "FAIL: " + what + "\n";
        ++failures;
    }
}

void require(gm_status status, const char *what) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(what) + ": " + gm_status_string(status) + ": " + gm_runtime_last_error());
    }
}

struct Destroy {
    void operator()(gm_runtime_identity *value) const { gm_runtime_identity_destroy(value); }
    void operator()(gm_runtime_tcp_socket *value) const { gm_runtime_tcp_socket_destroy(value); }
    void operator()(gm_runtime_udp_socket *value) const { gm_runtime_udp_socket_destroy(value); }
    void operator()(gm_runtime_tls_session *value) const { gm_runtime_tls_session_destroy(value); }
};

struct Computer {
    std::unique_ptr<gm_runtime_identity, Destroy> identity;
    MemberKey key{};
    std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest{};
    std::string name;

    explicit Computer(std::string label) : name(std::move(label)) {
        gm_runtime_identity *made = nullptr;
        require(gm_runtime_identity_generate(&made), "identity");
        use(made);
    }
    // Another computer, of which only the key is known.
    Computer(std::string label, const MemberKey &known) : key(known), name(std::move(label)) {
        require(gm_group_key_digest({key.data(), key.size()}, {digest.data(), digest.size()}), "digest");
    }
    // Takes the identity over.
    void use(gm_runtime_identity *made) {
        identity.reset(made);
        require(gm_runtime_identity_public_key(made, {key.data(), key.size()}), "key");
        require(gm_runtime_identity_spki_sha256(made, {digest.data(), digest.size()}), "digest");
        std::array<uint8_t, GM_SPKI_DIGEST_BYTES> from_key{};
        require(gm_group_key_digest({key.data(), key.size()}, {from_key.data(), from_key.size()}), "digest");
        check(from_key == digest, "the key alone gives the same digest");
    }
};

using GroupId = std::array<uint8_t, GM_GROUP_ID_BYTES>;

// members[0] is the hub, and members[1] the backup if there is one.
SignedGroup::Ptr make_group(uint32_t term, uint32_t revision, const std::vector<const Computer *> &members, bool with_backup = false,
                            std::vector<gm_group_route> routes = {}, uint8_t id = 7u, const GroupId *whole_id = nullptr) {
    std::vector<gm_group_member> list;
    for (size_t index = 0u; index < members.size(); ++index) {
        gm_group_member member{};
        std::copy(members[index]->key.begin(), members[index]->key.end(), member.public_key);
        member.role = index == 0u ? GM_GROUP_HUB : index == 1u && with_backup ? GM_GROUP_BACKUP : GM_GROUP_MEMBER;
        set_text(member.label, members[index]->name);
        list.push_back(member);
    }
    gm_group_config config{};
    config.struct_size = sizeof(config);
    config.abi_version = GM_ABI_VERSION;
    std::memset(config.group_id, id, sizeof(config.group_id));
    if (whole_id != nullptr) {
        std::copy(whole_id->begin(), whole_id->end(), config.group_id);
    }
    config.term = term;
    config.revision = revision;
    config.members = list.data();
    config.member_count = list.size();
    config.routes = routes.data();
    config.route_count = routes.size();
    return SignedGroup::sign(config, members[0]->identity.get());
}

// Every sample follows from its position, so the other end can check it.
int16_t tone_at(uint64_t frame) { return static_cast<int16_t>(std::lround(1500.0 * std::sin(static_cast<double>(frame % 48'000u) * 0.0575958653))); }

class Tone final : public PacketSource {
public:
    void render(uint64_t first_frame, std::span<uint8_t> payload) override {
        const size_t channels = payload.size() / 480u;
        for (size_t sample = 0u; sample * 2u < payload.size(); ++sample) {
            const auto value = static_cast<uint16_t>(tone_at(first_frame + sample / channels));
            payload[sample * 2u] = static_cast<uint8_t>(value & 0xffu);
            payload[sample * 2u + 1u] = static_cast<uint8_t>(value >> 8u);
        }
    }
};

class Listener final : public PacketSink {
public:
    void begin(uint64_t) override { ++begins; }
    void end() override { ++ends; }
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override {
        const size_t channels = payload.size() / 480u;
        bool right = true;
        for (size_t sample = 0u; sample * 2u < payload.size(); ++sample) {
            const auto value = static_cast<int16_t>(payload[sample * 2u] | payload[sample * 2u + 1u] << 8u);
            right = right && value == tone_at(timestamp + sample / channels);
            peak = std::max<int>(peak, std::abs(int{value}));
        }
        ++packets;
        wrong += right ? 0 : 1;
    }
    std::atomic<int> begins{0}, ends{0}, packets{0}, wrong{0}, peak{0};
};

// One end of a session, on a thread of its own. Its handler accepts every stream.
class End final : public MemberHandler {
public:
    End(const Computer &self, const Computer &peer, gm_runtime_tcp_socket *socket, bool opener, SignedGroup::Ptr group,
        std::function<void(MemberChannelConfig &, GroupHolder &)> adjust, std::function<void(End &, AudioStreamsConfig &)> audio = {})
        : with_audio_(std::move(audio)), groups(std::move(group)), self_(self), peer_(peer), socket_(socket) {
        config_.opener = opener;
        config_.own_key = self.key;
        config_.peer_key = peer.key;
        config_.boot_id.fill(opener ? 1u : 2u);
        config_.udp_port = opener ? 1001u : 1002u;
        config_.log = [this](const std::string &line) { std::cout << self_.name + ": " + line + "\n"; };
        if (adjust) {
            adjust(config_, groups);
        }
        if (with_audio_) {
            gm_runtime_udp_socket *made = nullptr;
            uint16_t port = config_.udp_port > 2000u ? static_cast<uint16_t>(config_.udp_port) : uint16_t{0u};
            require(gm_runtime_udp_bind_ipv4(port, 20u, &made), "UDP");
            udp_.reset(made);
            require(gm_runtime_udp_local_port(made, &port), "UDP port");
            config_.udp_port = port;
        }
        thread_ = std::thread([this] { run(); });
    }
    ~End() override {
        stop = true;
        thread_.join();
    }

    // Runs something on the thread that owns the channel, and waits for it.
    void with(const std::function<void(MemberChannel &)> &act) {
        std::unique_lock lock(mutex_);
        act_ = act;
        done_.wait_for(lock, 5s, [&] { return !act_ || over; });
        check(!act_, self_.name + " could still act");
        act_ = {};
    }
    gm_member_message ask(gm_member_message message) {
        auto answer = std::make_shared<gm_member_message>(member_message(0u, 0u));
        const auto arrived = std::make_shared<std::atomic<bool>>(false);
        with([&](MemberChannel &channel) {
            channel.request(message, [answer, arrived](const gm_member_message &got) {
                *answer = got;
                *arrived = true;
            });
        });
        for (const auto until = Clock::now() + 5s; !*arrived && Clock::now() < until;) {
            std::this_thread::sleep_for(1ms);
        }
        check(*arrived, self_.name + " got an answer");
        return *answer;
    }

    void ready() override {
        is_ready = true;
        if (!config_.opener) {
            std::this_thread::sleep_for(std::chrono::milliseconds(acceptor_stalls_ms));
        }
    }
    void request(const gm_member_message &message) override {
        if (streams && streams->request(message)) {
            return;
        }
        gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
        set_text(result.name, "Other");
        result.input_state = GM_MEMBER_DEVICE_READY;
        result.clipboard_state = GM_MEMBER_DEVICE_READY;
        if (message.kind == GM_MEMBER_STREAM_OPEN && (message.stream_kind == GM_GROUP_CAMERA || refuse_sound)) {
            channel_->refuse("DEVICE_UNAVAILABLE", true, "no camera");
            refused = true;
            return;
        }
        if (message.kind == GM_MEMBER_DEVICE_LIST) {
            for (uint64_t id = first_device; id < first_device + 9u; ++id) {
                if (id <= message.after) {
                    continue;
                }
                if (result.device_count == GM_MEMBER_MAX_DEVICES) {
                    result.more = 1u;
                    break;
                }
                gm_member_device &device = result.devices[result.device_count++];
                device.id = id;
                device.kind = GM_GROUP_SOUND;
                device.part = first_device == 11u ? GM_MEMBER_PROVIDES : GM_MEMBER_USES;
                device.state = GM_MEMBER_DEVICE_READY;
                set_text(device.label, "device " + std::to_string(id));
            }
        }
        channel_->answer(result);
    }
    void group_changed() override {
        if (streams) {
            streams->group_changed();
        }
    }
    void event(const gm_member_message &message) override {
        if (streams) {
            (void)streams->event(message);
        }
        if (message.kind == GM_MEMBER_EVENT_STREAM_STOPPED) {
            ++stopped;
        }
    }
    void ended(const std::vector<gm_session_stream> &gone) override {
        streams_ended += static_cast<int>(gone.size());
        if (streams) {
            streams->ended(gone);
        }
    }
    AudioStreamStats stats(const AudioRoute &route) {
        AudioStreamStats stats;
        with([&](MemberChannel &) { stats = streams->stats(route); });
        return stats;
    }
    bool playing(const AudioRoute &route) {
        bool result = false;
        with([&](MemberChannel &) { result = streams->playing(route); });
        return result;
    }

private:
    std::function<void(End &, AudioStreamsConfig &)> with_audio_;

public:
    std::unique_ptr<AudioStreams> streams; // Its own thread only.
    GroupHolder groups;
    std::atomic<bool> stop{false}, is_ready{false}, over{false}, in_step{false};
    std::atomic<int> streams_ended{0}, stopped{0};
    std::atomic<bool> refuse_sound{false}, refused{false};
    std::atomic<uint64_t> first_device{11u};
    // Valid once over is set.
    std::string error, reason;
    uint32_t problem = 0u;

private:
    void run() {
        std::unique_ptr<gm_runtime_tls_session, Destroy> tls;
        std::unique_ptr<MemberChannel> channel;
        try {
            gm_runtime_tls_session *made = nullptr;
            const gm_bytes allowed{peer_.digest.data(), peer_.digest.size()};
            require((config_.opener ? gm_runtime_tls_client_create_any : gm_runtime_tls_server_create_any)(socket_.get(), self_.identity.get(), allowed, &made), "TLS");
            tls.reset(made);
            require(gm_runtime_tls_handshake(made), "handshake");
            channel = std::make_unique<MemberChannel>(made, config_, groups, *this);
            channel_ = channel.get();
            if (with_audio_) {
                AudioStreamsConfig audio;
                audio.tls = made;
                audio.udp = udp_.get();
                char host[64]{};
                uint16_t from = 0u;
                require(gm_runtime_tcp_peer_ipv4(socket_.get(), host, sizeof(host), &from), "address");
                audio.host = host;
                audio.own_digest = self_.digest;
                audio.peer_digest = peer_.digest;
                audio.log = config_.log;
                with_audio_(*this, audio);
                streams = std::make_unique<AudioStreams>(*channel, audio);
            }
            while (!stop && channel->work(2ms)) {
                if (streams) {
                    streams->poll();
                }
                in_step = channel->in_step();
                const std::lock_guard lock(mutex_);
                if (act_) {
                    act_(*channel);
                    act_ = {};
                    done_.notify_all();
                }
            }
        } catch (const std::exception &failure) {
            error = failure.what();
            std::cout << self_.name + " ended: " + error + "\n";
        }
        streams.reset();
        if (channel) {
            reason = channel->end_reason();
            problem = channel->problem();
        }
        over = true;
        done_.notify_all();
    }

    const Computer &self_;
    const Computer &peer_;
    std::unique_ptr<gm_runtime_tcp_socket, Destroy> socket_;
    std::unique_ptr<gm_runtime_udp_socket, Destroy> udp_;
    MemberChannelConfig config_;
    MemberChannel *channel_ = nullptr;
    std::mutex mutex_;
    std::condition_variable done_;
    std::function<void(MemberChannel &)> act_;
    std::thread thread_;
};

bool eventually(const std::function<bool()> &condition, std::chrono::milliseconds limit = 5s) {
    for (const auto until = Clock::now() + limit; Clock::now() < until;) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

using Adjust = std::function<void(MemberChannelConfig &, GroupHolder &)>;
using Audio = std::function<void(End &, AudioStreamsConfig &)>;

struct Pair {
    std::unique_ptr<End> opener, acceptor;

    Pair(const Computer &from, const Computer &to, SignedGroup::Ptr from_group, SignedGroup::Ptr to_group, Adjust adjust_from = {}, Adjust adjust_to = {},
         Audio audio_from = {}, Audio audio_to = {}) {
        gm_runtime_tcp_socket *listener = nullptr, *client = nullptr, *server = nullptr;
        uint16_t port = 0u;
        require(gm_runtime_tcp_listen_ipv4(0u, 5000u, &listener), "listen");
        const std::unique_ptr<gm_runtime_tcp_socket, Destroy> owned(listener);
        require(gm_runtime_tcp_local_port(listener, &port), "port");
        require(gm_runtime_tcp_connect("127.0.0.1", port, 5000u, &client), "connect");
        require(gm_runtime_tcp_accept(listener, 5000u, &server), "accept");
        acceptor = std::make_unique<End>(to, from, server, false, std::move(to_group), std::move(adjust_to), std::move(audio_to));
        opener = std::make_unique<End>(from, to, client, true, std::move(from_group), std::move(adjust_from), std::move(audio_from));
    }
    bool ready() const {
        return eventually([&] { return opener->is_ready && acceptor->is_ready; });
    }
    bool in_step() const {
        return eventually([&] { return opener->in_step && acceptor->in_step; });
    }
    bool over() const {
        return eventually([&] { return opener->over && acceptor->over; });
    }
};

gm_member_message open_of(uint32_t kind, uint64_t from = 0u, uint64_t to = 0u) {
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_OPEN);
    message.stream_kind = kind;
    message.from_device = from;
    message.to_device = to;
    if (kind == GM_GROUP_CAMERA) {
        message.video.codec = GM_VIDEO_CODEC_H264;
        message.video.width = 1280u;
        message.video.height = 720u;
        message.video.frames_per_second = 30u;
    }
    return message;
}

gm_member_message sound_from(uint64_t from, uint64_t to) {
    gm_member_message sound = open_of(GM_GROUP_SOUND, from, to);
    sound.playout_target_ms = 30u;
    sound.audio.struct_size = sizeof(sound.audio);
    sound.audio.abi_version = GM_ABI_VERSION;
    sound.audio.codec = GM_AUDIO_CODEC_PCM_S16LE;
    sound.audio.sample_rate_hz = 48000u;
    sound.audio.channels = 2u;
    sound.audio.channel_layout = GM_CHANNEL_LAYOUT_STEREO;
    sound.audio.frames_per_packet = 240u;
    sound.audio.payload_bytes = GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES;
    return sound;
}

GroupId id_of(const SignedGroup &group) {
    GroupId id{};
    std::copy(std::begin(group.config().group_id), std::end(group.config().group_id), id.begin());
    return id;
}

uint32_t revision_of(const End &end) {
    const SignedGroup::Ptr group = end.groups.current();
    return group ? group->config().term * 100u + group->config().revision : 0u;
}

void test_group() {
    const Computer hub("hub"), other("other"), stranger("stranger");
    const SignedGroup::Ptr first = make_group(1u, 1u, {&hub, &other}, true);
    check(first->config().member_count == 2u && first->version().revision == 1u && first->place_of(stranger.key) == GM_GROUP_NOBODY, "a signed configuration");
    std::vector<uint8_t> bytes = first->bytes();
    check(SignedGroup::read(bytes, first->signature()) != nullptr, "is read back");
    bytes.back() ^= 1u;
    check(SignedGroup::read(bytes, first->signature()) == nullptr, "a changed one is refused");
    GroupHolder holder(first);
    const SignedGroup::Ptr second = make_group(1u, 2u, {&hub, &other}, true);
    check(holder.offer(second) == GM_OK && holder.offer(second) == GM_OK && holder.offer(first) == GM_STATE_CONFLICT, "only newer ones follow");
    check(holder.offer(make_group(2u, 1u, {&stranger, &hub})) == GM_UNAUTHORIZED, "a stranger cannot take over");
    check(holder.offer(make_group(2u, 1u, {&other, &hub})) == GM_OK && holder.find(1u, 0u) == second && holder.find(1u, 1u) == nullptr, "the backup can");
    GroupHolder empty;
    check(empty.join(first, other.key) == GM_UNAUTHORIZED && empty.join(first, hub.key) == GM_OK, "joining takes the hub that was chosen");
}

void test_connect() {
    const Computer a("a"), b("b");
    const std::vector<gm_group_route> routes{{GM_GROUP_SOUND, 0u, 1u, 5u, 6u}, {GM_GROUP_CAMERA, 1u, 0u, 7u, 8u}, {GM_GROUP_INPUT, 0u, 1u, 0u, 0u}};
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b}, false, routes);
    const auto fast = [](MemberChannelConfig &config, GroupHolder &) {
        config.ping_interval = 300ms;
        config.silence = 900ms;
    };
    Pair pair(a, b, group, group, fast, fast);
    check(pair.ready() && pair.in_step(), "both are ready");
    pair.opener->with([&](MemberChannel &c) { check(c.peer_udp_port() == 1002u && c.peer_boot_id()[0] == 2u, "the opener knows the other end"); });
    pair.acceptor->with([&](MemberChannel &c) { check(c.peer_udp_port() == 1001u && c.peer_boot_id()[0] == 1u, "and the acceptor"); });
    const gm_member_message sound = sound_from(5u, 6u);
    const auto began = Clock::now();
    gm_member_message got = pair.opener->ask(sound);
    std::cout << "a stream opened in " << (Clock::now() - began) / 1us << " us\n";
    check(got.form == GM_MEMBER_RESULT && got.stream_id == 1u, "sound opens");
    got = pair.opener->ask(open_of(GM_GROUP_CAMERA, 7u, 8u));
    check(got.form == GM_MEMBER_ERROR && got.retryable == 1u && std::string(got.error_text) == "no camera", "the other end can refuse");
    got = pair.acceptor->ask(sound);
    check(got.form == GM_MEMBER_ERROR && std::string(got.error_code) == "FORBIDDEN", "without a route nothing is even asked");
    std::this_thread::sleep_for(1500ms);
    check(!pair.opener->over && !pair.acceptor->over, "pings keep it alive");
    pair.acceptor->with([](MemberChannel &c) { c.close("goodbye"); });
    check(pair.over() && pair.opener->error.empty() && pair.acceptor->error.empty() && pair.opener->reason == "goodbye", "either end can close it");
}

void test_update() {
    const Computer a("a"), b("b");
    std::vector<Computer> many;
    for (int index = 0; index < 60; ++index) {
        many.emplace_back("computer " + std::to_string(index));
    }
    std::vector<const Computer *> all{&a, &b};
    for (const Computer &each : many) {
        all.push_back(&each);
    }
    const std::vector<gm_group_route> input{{GM_GROUP_INPUT, 0u, 1u, 0u, 0u}};
    const SignedGroup::Ptr first = make_group(1u, 1u, {&a, &b}, false, input), second = make_group(1u, 2u, all, false, input);
    check(second->bytes().size() > 2u * GM_MEMBER_BLOCK_BYTES, "a configuration in several blocks");
    for (const bool opener_is_newer : {true, false}) {
        Pair pair(a, b, opener_is_newer ? second : first, opener_is_newer ? first : second);
        check(pair.ready() && pair.in_step() && revision_of(*pair.opener) == 102u && revision_of(*pair.acceptor) == 102u, "the older end catches up");
        const gm_member_message got = pair.opener->ask(open_of(GM_GROUP_INPUT));
        check(got.form == GM_MEMBER_RESULT, "a stream opens then");
        End &hub = *pair.opener;
        check(hub.groups.offer(make_group(1u, 3u, {&a, &b}, false, {})) == GM_OK, "the hub changes the group");
        check(eventually([&] { return revision_of(*pair.acceptor) == 103u; }), "the change is passed on");
        check(eventually([&] { return hub.streams_ended == 1; }), "its stream ends");
        pair.acceptor->with([&](MemberChannel &c) { check(c.stream(got.stream_id) == nullptr, "at both ends"); });
        check(!hub.over && !pair.acceptor->over, "and the session goes on");
    }
}

void test_takeover() {
    const Computer a("a"), b("b"), c("c");
    const SignedGroup::Ptr first = make_group(1u, 1u, {&a, &b, &c}, true);
    const SignedGroup::Ptr last_of_first = make_group(1u, 4u, {&a, &c, &b}, true); // c becomes the backup.
    const SignedGroup::Ptr second = make_group(2u, 1u, {&c, &b, &a}, true), third = make_group(3u, 1u, {&b, &c, &a}, true);
    // a missed that the backup changed, and two takeovers.
    Pair pair(a, c, first, last_of_first, {}, [&](MemberChannelConfig &, GroupHolder &groups) {
        check(groups.offer(second) == GM_OK && groups.offer(third) == GM_OK, "two takeovers");
    });
    check(pair.ready() && pair.in_step() && revision_of(*pair.opener) == 301u, "each takeover is checked in order");
}

void test_join() {
    const Computer hub("hub"), other("other"), fresh("fresh");
    const Adjust admit = [&](MemberChannelConfig &config, GroupHolder &groups) {
        config.admit = [&groups, &hub, &other, &fresh](const MemberKey &key) {
            return key == fresh.key && groups.offer(make_group(1u, 2u, {&hub, &other, &fresh})) == GM_OK;
        };
    };
    {
        Pair pair(fresh, hub, nullptr, make_group(1u, 1u, {&hub, &other}), {}, admit);
        check(pair.ready() && pair.in_step() && revision_of(*pair.opener) == 102u, "a new computer joins");
    }
    {
        Pair pair(fresh, hub, nullptr, make_group(1u, 1u, {&hub, &other}));
        check(pair.over() && !pair.opener->is_ready && revision_of(*pair.opener) == 0u, "but not without approval");
    }
    {
        acceptor_stalls_ms = 1000;
        const Adjust impatient = [](MemberChannelConfig &config, GroupHolder &) { config.group_deadline = 300ms; };
        Pair pair(fresh, hub, nullptr, make_group(1u, 1u, {&hub, &other}), impatient, admit);
        check(pair.ready() && pair.over(), "a new computer does not wait for ever");
        check(pair.opener->reason == "group_invalid" && pair.acceptor->reason == "group_invalid", "and says why");
        check(revision_of(*pair.opener) == 0u, "a configuration that comes too late is not taken");
        acceptor_stalls_ms = 0;
    }
}

void test_refused() {
    const Computer a("a"), b("b"), other("other");
    // The same group ID, but its hub never had a right to it.
    Pair pair(a, b, make_group(1u, 1u, {&a, &b}), make_group(2u, 1u, {&other, &a, &b}));
    check(pair.over() && revision_of(*pair.opener) == 101u, "a hub without a right is not followed");
    check(pair.acceptor->reason == "group_unknown_hub", "and the other end hears why");
}

void test_conflict() {
    const Computer a("a"), b("b");
    {
        Pair pair(a, b, make_group(1u, 1u, {&a, &b}), make_group(1u, 1u, {&a, &b}, true));
        check(pair.over() && pair.opener->problem == GM_SESSION_TWO_VERSIONS && pair.acceptor->problem == GM_SESSION_TWO_VERSIONS, "both see two versions");
    }
    {
        Pair pair(a, b, make_group(1u, 1u, {&a, &b}), make_group(1u, 1u, {&a, &b}, false, {}, 9u));
        check(pair.over() && pair.opener->problem == GM_SESSION_OTHER_GROUP && pair.acceptor->problem == GM_SESSION_OTHER_GROUP, "both see two groups");
    }
}

void test_silence() {
    const Computer a("a"), b("b");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b});
    const Adjust impatient = [](MemberChannelConfig &config, GroupHolder &) {
        config.silence = 500ms;
        config.ping_interval = 200ms;
    };
    {
        Pair pair(a, b, group, group, impatient);
        check(pair.ready(), "ready");
        pair.acceptor->with([](MemberChannel &) { std::this_thread::sleep_for(1200ms); });
        check(eventually([&] { return pair.opener->over.load(); }) && pair.opener->error == "heard nothing from the other computer for 500 ms", "a silent end is noticed");
    }
    // The reason is what the system reported, not a status code of ours.
    Pair pair(a, b, group, group);
    check(pair.ready(), "ready again");
    pair.acceptor.reset();
    check(eventually([&] { return pair.opener->over.load(); }), "a lost connection is noticed");
    const std::string &error = pair.opener->error;
    check(error.find("GM_") == std::string::npos && (error.find("peer closed the TCP connection") != std::string::npos || error.find(" failed (") != std::string::npos),
          "it says what happened");
}

void test_removed() {
    const Computer a("a"), b("b"), c("c");
    {
        const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b, &c});
        Pair pair(a, b, group, group);
        check(pair.ready() && pair.in_step(), "ready");
        check(pair.opener->groups.offer(make_group(1u, 2u, {&a, &c})) == GM_OK, "the hub removes b");
        check(pair.over() && pair.acceptor->reason == "removed", "b hears that it was removed");
        check(revision_of(*pair.acceptor) == 101u, "and keeps what it had");
    }
}

constexpr AudioRoute kSoundOut{GM_GROUP_SOUND, 11u, 22u}, kSoundBack{GM_GROUP_SOUND, 23u, 12u}, kMicBack{GM_GROUP_MICROPHONE, 24u, 13u},
    kMicOut{GM_GROUP_MICROPHONE, 14u, 25u};

// Member 0 has devices 11 to 14, and member 1 has 22 to 25.
std::vector<gm_group_route> audio_routes() {
    return {{GM_GROUP_SOUND, 0u, 1u, 11u, 22u}, {GM_GROUP_SOUND, 1u, 0u, 23u, 12u}, {GM_GROUP_MICROPHONE, 1u, 0u, 24u, 13u}, {GM_GROUP_MICROPHONE, 0u, 1u, 14u, 25u}};
}

void test_audio() {
    const Computer a("a"), b("b");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b}, false, audio_routes());
    Tone tone;
    std::map<uint64_t, Listener> heard; // By the device that plays or records.
    for (const uint64_t device : {12u, 13u, 22u, 25u}) {
        (void)heard[device];
    }
    const Audio audio = [&](End &, AudioStreamsConfig &config) {
        config.sink = [&](const AudioRoute &route) { return &heard.at(route.to); };
        config.source = [&](const AudioRoute &) { return &tone; };
        config.rekey_interval = 700ms;
    };
    Pair pair(a, b, group, group, {}, {}, audio, audio);
    check(pair.ready() && pair.in_step(), "ready");
    const auto began = Clock::now();
    pair.opener->with([&](MemberChannel &) {
        pair.opener->streams->play(11u, 22u, tone);
        pair.opener->streams->record(24u, 13u, heard.at(13u));
    });
    pair.acceptor->with([&](MemberChannel &) {
        pair.acceptor->streams->play(23u, 12u, tone);
        pair.acceptor->streams->record(14u, 25u, heard.at(25u));
    });
    check(eventually([&] { return std::all_of(heard.begin(), heard.end(), [](const auto &each) { return each.second.packets > 0; }); }), "all four arrive");
    std::cout << "all four were heard after " << (Clock::now() - began) / 1ms << " ms\n";
    std::this_thread::sleep_for(2500ms);
    const auto look = [&](End &from, End &to, const AudioRoute &route) {
        const std::string name = "stream to device " + std::to_string(route.to);
        const AudioStreamStats got = to.stats(route), sent = from.stats(route);
        std::cout << name << ": sent " << sent.sent << ", received " << got.received << ", missing " << got.missing << ", longest wait "
                  << got.longest_wait_us / 1000u << " ms, rekeys " << sent.rekeys << "/" << got.rekeys << "\n";
        check(got.received > 400u && sent.sent >= got.received && sent.sent - got.received < 20u, name + " arrives");
        check(got.missing == 0u && got.out_of_order == 0u, name + " is complete");
        check(sent.rekeys >= 2u && got.rekeys >= 2u, name + " changes its keys");
        check((sent.feedback >= 4u) == (route.kind == GM_GROUP_SOUND), name + " and its feedback");
        const Listener &ear = heard.at(route.to);
        check(ear.wrong == 0 && ear.begins == 1 && ear.ends == 0 && ear.peak > 1400, name + " is the right sound");
    };
    look(*pair.opener, *pair.acceptor, kSoundOut);
    look(*pair.opener, *pair.acceptor, kMicOut);
    look(*pair.acceptor, *pair.opener, kSoundBack);
    look(*pair.acceptor, *pair.opener, kMicBack);
    pair.opener->with([&](MemberChannel &) {
        pair.opener->streams->stop(kSoundOut);
        pair.opener->streams->stop(kMicBack);
    });
    check(eventually([&] { return heard.at(22u).ends == 1 && heard.at(13u).ends == 1; }), "stopping ends them");
    check(eventually([&] { return !pair.acceptor->playing(kMicBack) && !pair.acceptor->playing(kSoundOut); }), "at the other end too");
    check(pair.acceptor->playing(kSoundBack) && pair.opener->playing(kMicOut), "the others go on");
}

void test_audio_changes() {
    const Computer a("a"), b("b");
    const std::vector<gm_group_route> routes{{GM_GROUP_SOUND, 0u, 1u, 11u, 22u}, {GM_GROUP_MICROPHONE, 1u, 0u, 24u, 13u}};
    Tone tone;
    Listener speaker, recorder;
    std::atomic<bool> present{false};
    const Audio audio = [&](End &, AudioStreamsConfig &config) {
        config.sink = [&](const AudioRoute &) { return present ? &speaker : nullptr; };
        config.source = [&](const AudioRoute &) { return present ? &tone : nullptr; };
        config.open_again = 200ms;
    };
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b}, false, routes);
    Pair pair(a, b, group, group, {}, {}, audio, audio);
    check(pair.ready() && pair.in_step(), "ready");
    pair.opener->with([&](MemberChannel &) {
        pair.opener->streams->play(11u, 22u, tone);
        pair.opener->streams->record(24u, 13u, recorder);
    });
    std::this_thread::sleep_for(500ms);
    check(speaker.begins == 0 && recorder.begins == 0, "without the devices nothing starts");
    present = true;
    check(eventually([&] { return speaker.packets > 20 && recorder.packets > 20; }), "they start once the devices are there");
    check(pair.opener->groups.offer(make_group(1u, 2u, {&a, &b})) == GM_OK, "the routes go away");
    check(eventually([&] { return speaker.ends == 1 && recorder.ends == 1; }), "and the audio ends");
    std::this_thread::sleep_for(400ms);
    check(speaker.begins == 1 && recorder.begins == 1, "it does not come back by itself");
    check(pair.opener->groups.offer(make_group(1u, 3u, {&a, &b}, false, routes)) == GM_OK, "the routes return");
    check(eventually([&] { return speaker.begins == 2 && recorder.begins == 2; }), "and so does the audio");
    pair.opener->with([](MemberChannel &c) { c.close("goodbye"); });
    check(pair.over() && pair.opener->error.empty() && pair.acceptor->error.empty(), "it closes in good order");
    check(speaker.ends == 2 && recorder.ends == 2 && speaker.wrong == 0 && recorder.wrong == 0, "every beginning has its end");
}

void test_audio_path() {
    const Computer a("a"), b("b");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b}, false, audio_routes());
    Tone tone;
    Listener speaker, recorder;
    const Audio quick = [&](End &, AudioStreamsConfig &config) {
        config.path_retry = 100ms;
        config.path_deadline = 400ms;
        config.open_again = 200ms;
    };
    // Its datagrams seem to come from somewhere else, so none is accepted.
    const Audio deaf = [&](End &end, AudioStreamsConfig &config) {
        quick(end, config);
        config.host = "127.0.0.2";
        config.sink = [&](const AudioRoute &) { return &speaker; };
        config.source = [&](const AudioRoute &) { return &tone; };
    };
    Pair pair(a, b, group, group, {}, {}, quick, deaf);
    check(pair.ready() && pair.in_step(), "ready");
    pair.opener->with([&](MemberChannel &) {
        pair.opener->streams->play(11u, 22u, tone);
        pair.opener->streams->record(24u, 13u, recorder);
    });
    check(eventually([&] { return recorder.begins >= 2; }), "a microphone whose path is lost is tried again");
    check(speaker.begins == 0 && speaker.packets == 0 && recorder.packets == 0, "nothing is sent without a proof");
    check(!pair.opener->over && !pair.acceptor->over, "the session goes on");
}

// A whole computer: it finds others by address, and keeps one session with each.
class Node {
public:
    using Addresses = std::vector<ServerAddress>;
    struct Shared { // What the network search would find.
        std::mutex mutex;
        std::map<std::string, ServerAddress> addresses;
    };

    Node(const Computer &self, Shared &shared, SignedGroup::Ptr group, uint8_t boot, std::function<void(MemberNetworkConfig &, GroupHolder &)> adjust = {})
        : groups(std::move(group)), self_(self), shared_(shared) {
        MemberNetworkConfig config;
        config.identity = self.identity.get();
        config.boot_id.fill(boot);
        config.start = [this](const MemberLink &link) { return std::make_unique<Peer>(*this, link.peer); };
        config.find = [this](const std::atomic<bool> &) {
            const std::lock_guard lock(shared_.mutex);
            Addresses all;
            for (const auto &[name, address] : shared_.addresses) {
                all.push_back(address);
            }
            return all;
        };
        config.log = [this](const std::string &line) { std::cout << self_.name + ": " + line + "\n"; };
        if (adjust) {
            adjust(config, groups);
        }
        network = std::make_unique<MemberNetwork>(config, groups);
        const std::lock_guard lock(shared_.mutex);
        shared_.addresses[self.name] = {"127.0.0.1", network->port()};
    }
    ~Node() { network.reset(); }

    int live(const Computer &other) const {
        const std::lock_guard lock(mutex_);
        const auto found = live_.find(other.key);
        return found == live_.end() ? 0 : found->second;
    }
    int starts() const { return starts_; }
    int most() const { return most_; } // With one member at the same time.

    GroupHolder groups;
    std::unique_ptr<MemberNetwork> network;

private:
    struct Peer final : MemberPeer {
        Peer(Node &owner, const MemberKey &key) : node(owner), other(key) {
            const std::lock_guard lock(node.mutex_);
            node.most_ = std::max<int>(node.most_, ++node.live_[other]);
            ++node.starts_;
        }
        ~Peer() override {
            const std::lock_guard lock(node.mutex_);
            --node.live_[other];
        }
        void request(const gm_member_message &) override {}
        Node &node;
        const MemberKey other;
    };

    const Computer &self_;
    Shared &shared_;
    mutable std::mutex mutex_;
    std::map<MemberKey, int> live_;
    std::atomic<int> starts_{0}, most_{0};
};

bool meet(const Node &one, const Computer &one_is, const Node &other, const Computer &other_is) { return one.live(other_is) == 1 && other.live(one_is) == 1; }

void test_network_meet() {
    const Computer a("a"), b("b"), c("c"), stranger("stranger");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b, &c});
    Node::Shared shared;
    // It knows them, but they do not know it.
    Node outside(stranger, shared, make_group(1u, 1u, {&stranger, &a, &b, &c}, false, {}, 9u), 9u);
    const auto began = Clock::now();
    Node on_a(a, shared, group, 1u), on_b(b, shared, group, 2u), on_c(c, shared, group, 3u);
    const auto all = [&] { return meet(on_a, a, on_b, b) && meet(on_a, a, on_c, c) && meet(on_b, b, on_c, c); };
    check(eventually(all), "everybody meets everybody");
    std::cout << "all met after " << (Clock::now() - began) / 1ms << " ms\n";
    std::this_thread::sleep_for(700ms); // Let connections that crossed sort themselves out.
    check(eventually(all), "and stays");
    const int starts = on_a.starts() + on_b.starts() + on_c.starts();
    std::this_thread::sleep_for(1500ms);
    check(all() && starts == on_a.starts() + on_b.starts() + on_c.starts(), "nothing changes any more");
    check(on_a.most() == 1 && on_b.most() == 1 && on_c.most() == 1, "never two sessions with one member");
    check(outside.starts() == 0 && on_a.live(stranger) == 0, "a stranger gets no session");
    check(on_a.network->connected().size() == 2u, "two others are connected");
}

void test_network_restart() {
    const Computer a("a"), b("b");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b});
    Node::Shared shared;
    Node on_a(a, shared, group, 1u);
    for (uint8_t boot = 2u; boot < 5u; ++boot) {
        const auto began = Clock::now();
        Node on_b(b, shared, group, boot);
        check(eventually([&] { return meet(on_a, a, on_b, b); }), "they meet again");
        std::cout << "start " << boot - 1 << ": met after " << (Clock::now() - began) / 1ms << " ms\n";
        std::this_thread::sleep_for(400ms);
        check(eventually([&] { return meet(on_a, a, on_b, b); }), "and stay");
    }
    check(eventually([&] { return on_a.live(b) == 0; }, 2s), "a program that ends says goodbye");
    check(on_a.most() == 1, "never two at once");
}

void test_network_change() {
    const Computer a("a"), b("b"), c("c");
    Node::Shared shared;
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b, &c});
    Node on_a(a, shared, group, 1u), on_b(b, shared, group, 2u), on_c(c, shared, group, 3u);
    const auto all = [&] { return meet(on_a, a, on_b, b) && meet(on_a, a, on_c, c) && meet(on_b, b, on_c, c); };
    check(eventually(all), "all meet");
    check(on_a.groups.offer(make_group(1u, 2u, {&a, &b})) == GM_OK, "the hub removes one");
    check(eventually([&] { return on_a.live(c) == 0 && on_b.live(c) == 0 && on_c.live(a) == 0 && on_c.live(b) == 0; }), "its sessions end everywhere");
    std::this_thread::sleep_for(1000ms);
    check(on_a.live(c) == 0 && on_b.live(c) == 0 && meet(on_a, a, on_b, b), "and do not come back, while the others go on");
    check(on_a.groups.offer(make_group(1u, 3u, {&a, &b, &c})) == GM_OK, "the hub adds it again");
    check(eventually(all, 12s), "and all meet again");
}

void test_network_join() {
    const Computer hub("hub"), fresh("new");
    Node::Shared shared;
    std::atomic<bool> approved{false};
    Node on_hub(hub, shared, make_group(1u, 1u, {&hub}), 1u, [&](MemberNetworkConfig &config, GroupHolder &groups) {
        config.approved = [&] { return approved ? std::vector<KeyDigest>{fresh.digest} : std::vector<KeyDigest>{}; };
        config.admit = [&](const MemberKey &key) { return key == fresh.key && groups.offer(make_group(1u, 2u, {&hub, &fresh})) == GM_OK; };
    });
    Node on_new(fresh, shared, nullptr, 2u, [&](MemberNetworkConfig &config, GroupHolder &) { config.approved = [&] { return std::vector<KeyDigest>{hub.digest}; }; });
    std::this_thread::sleep_for(700ms);
    check(on_hub.starts() == 0 && on_new.starts() == 0 && on_new.groups.current() == nullptr, "nothing happens without the hub's approval");
    approved = true;
    on_new.network->look_now();
    check(eventually([&] { return meet(on_hub, hub, on_new, fresh); }, 12s), "then it joins");
    check(eventually([&] { return on_new.groups.current() != nullptr && on_new.groups.current()->version().revision == 2u; }), "and has the group");
}

// An answer can arrive while the session says goodbye. Whoever asked is gone by then.
void test_network_late_answer() {
    const Computer a("a"), b("b");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&a, &b});
    struct Asks final : MemberPeer {
        Asks(MemberChannel &on, std::atomic<int> &count, std::atomic<bool> &is_asked) : channel(on), answers(count), asked(is_asked) {}
        void ready() override {
            channel.request(member_message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST), [&counted = answers](const gm_member_message &) { ++counted; });
        }
        void poll() override { asked = true; }
        void request(const gm_member_message &) override {}
        MemberChannel &channel;
        std::atomic<int> &answers;
        std::atomic<bool> &asked;
    };
    struct Slow final : MemberPeer {
        Slow(MemberChannel &on, std::atomic<bool> &done) : channel(on), answered(done) {}
        void request(const gm_member_message &message) override {
            std::this_thread::sleep_for(200ms);
            gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
            set_text(result.name, "Slow");
            result.input_state = result.clipboard_state = GM_MEMBER_DEVICE_READY;
            channel.answer(result);
            answered = true;
        }
        MemberChannel &channel;
        std::atomic<bool> &answered;
    };
    std::atomic<int> answers{0};
    std::atomic<bool> asked{false}, answered{false};
    Node::Shared shared;
    Node on_b(b, shared, group, 2u, [&](MemberNetworkConfig &config, GroupHolder &) {
        config.start = [&](const MemberLink &link) { return std::make_unique<Slow>(link.channel, answered); };
    });
    {
        Node on_a(a, shared, group, 1u, [&](MemberNetworkConfig &config, GroupHolder &) {
            config.start = [&](const MemberLink &link) { return std::make_unique<Asks>(link.channel, answers, asked); };
        });
        check(eventually([&] { return asked.load(); }), "it asks");
        std::this_thread::sleep_for(30ms);
        check(!answered, "the answer is not there yet");
    }
    check(answered && answers == 0, "nobody is called after the end: " + std::to_string(answers));
}

// Counts from 1, so that every packet of the sound tells who made it.
class ToneSpeakers final : public AudioSource {
public:
    void render(uint64_t first_frame, PcmPacket &packet) override {
        for (size_t frame = 0u; frame < kFramesPerPacket; ++frame) {
            packet[frame * 2u] = packet[frame * 2u + 1u] = tone_at(first_frame + frame);
        }
    }
};

class Recorder final : public MicrophoneSink {
public:
    uint64_t recording() const override { return now; }
    void begin(uint64_t first) override { ear.begin(first); }
    void end() override { ear.end(); }
    void packet(uint64_t timestamp, std::span<const uint8_t> payload) override { ear.packet(timestamp, payload); }
    std::atomic<uint64_t> now{0u};
    Listener ear;
};

void test_devices() {
    const Computer pc("pc"), mac("mac"), other("other");
    const auto routes = [](bool sound, bool microphone) {
        std::vector<gm_group_route> list;
        if (sound) {
            list.push_back({GM_GROUP_SOUND, 0u, 1u, 11u, 22u});
            list.push_back({GM_GROUP_SOUND, 0u, 2u, 11u, 32u}); // The same speakers for two computers.
        }
        if (microphone) {
            list.push_back({GM_GROUP_MICROPHONE, 1u, 0u, 24u, 13u});
        }
        return list;
    };
    const std::vector<const Computer *> all{&pc, &mac, &other};
    const auto on = [&](uint32_t revision, bool sound, bool microphone) { return make_group(1u, revision, all, false, routes(sound, microphone)); };
    Node::Shared shared;
    Recorder recorder;
    std::atomic<int> opened{0};
    LocalDevices devices;
    devices.speakers = 11u;
    devices.open_speakers = [&] {
        ++opened;
        return std::make_unique<ToneSpeakers>();
    };
    devices.microphone = 13u;
    devices.microphone_sink = &recorder;

    // The other computers: speakers and a microphone, straight on the streams.
    struct Far final : MemberPeer {
        Far(const MemberLink &link, Listener &speaker, Tone &tone) : streams(link.channel, config(link, speaker, tone)) {}
        static AudioStreamsConfig config(const MemberLink &link, Listener &speaker, Tone &tone) {
            AudioStreamsConfig made;
            made.tls = link.tls;
            made.udp = link.udp;
            made.host = link.host;
            made.own_digest = link.own_digest;
            made.peer_digest = link.peer_digest;
            made.sink = [&](const AudioRoute &) { return &speaker; };
            made.source = [&](const AudioRoute &) { return &tone; };
            return made;
        }
        void poll() override { streams.poll(); }
        void request(const gm_member_message &message) override { (void)streams.request(message); }
        void event(const gm_member_message &message) override { (void)streams.event(message); }
        void ended(const std::vector<gm_session_stream> &gone) override { streams.ended(gone); }
        void group_changed() override { streams.group_changed(); }
        AudioStreams streams;
    };
    struct Nothing final : MemberPeer {
        void request(const gm_member_message &) override {}
    };
    Tone tone;
    Listener mac_plays, other_plays;
    const auto log = [](const std::string &line) { std::cout << "pc: " + line + "\n"; };
    Node on_pc(pc, shared, on(1u, false, false), 1u, [&](MemberNetworkConfig &config, GroupHolder &) {
        config.start = [&](const MemberLink &link) { return std::make_unique<DeviceSession>(link, devices, log); };
    });
    const auto far = [&](Listener &speaker) {
        return [&](MemberNetworkConfig &config, GroupHolder &groups) {
            const MemberKey hub = pc.key;
            config.start = [&, hub](const MemberLink &link) -> std::unique_ptr<MemberPeer> {
                return link.peer == hub ? std::unique_ptr<MemberPeer>(std::make_unique<Far>(link, speaker, tone)) : std::make_unique<Nothing>();
            };
            (void)groups;
        };
    };
    Node on_mac(mac, shared, on(1u, false, false), 2u, far(mac_plays)), on_other(other, shared, on(1u, false, false), 3u, far(other_plays));
    check(eventually([&] { return on_pc.network->connected().size() == 2u; }), "both are connected");
    recorder.now = 5u;
    std::this_thread::sleep_for(500ms);
    check(mac_plays.packets == 0 && recorder.ear.packets == 0 && opened == 0, "without routes nothing is shared");

    check(on_pc.groups.offer(on(2u, true, true)) == GM_OK, "the hub adds the routes");
    check(eventually([&] { return mac_plays.packets > 50 && other_plays.packets > 50; }) && opened == 2, "the sound reaches both, each at its own pace");
    check(eventually([&] { return recorder.ear.packets > 50; }), "the app that already recorded hears the microphone");
    recorder.now = 0u;
    check(eventually([&] { return recorder.ear.ends == 1; }), "it ends with the recording");
    const auto began = Clock::now();
    recorder.now = 6u;
    const int before = recorder.ear.packets;
    check(eventually([&] { return recorder.ear.packets > before; }), "the next recording starts");
    std::cout << "a recording got its first packet after " << (Clock::now() - began) / 1ms << " ms\n";
    recorder.now = 7u;
    check(eventually([&] { return recorder.ear.begins == 3 && recorder.ear.ends == 2; }), "one that follows at once starts afresh");

    check(on_pc.groups.offer(on(3u, true, false)) == GM_OK, "the hub takes the microphone away");
    check(eventually([&] { return recorder.ear.ends == 3; }), "it stops in the middle of a recording");
    const int speakers = mac_plays.begins;
    std::this_thread::sleep_for(300ms);
    check(recorder.ear.begins == 3 && mac_plays.begins == speakers && mac_plays.ends == 0, "and the sound goes on untouched");
    check(on_pc.groups.offer(on(4u, false, true)) == GM_OK, "the hub swaps them");
    check(eventually([&] { return mac_plays.ends == 1 && other_plays.ends == 1 && recorder.ear.begins == 4; }), "the sound stops and the microphone returns");
    check(mac_plays.wrong == 0 && other_plays.wrong == 0 && recorder.ear.wrong == 0, "all of it was right");
}

// A clipboard that is only a variable, shared with every session of its computer.
class Board final : public ClipboardEndpoint {
public:
    using Bytes = std::vector<uint8_t>;
    using Exchange = std::shared_ptr<ClipboardExchange>;

    explicit Board(const Computer &computer) : group_(computer.key) {}
    bool enabled() const override { return on; }
    ClipboardGroup &group() override { return group_; }
    void begin(Exchange exchange) override {
        const std::lock_guard lock(mutex_);
        exchanges_.push_back(std::move(exchange));
        ++begins;
    }
    void end(const Exchange &exchange) override {
        const std::lock_guard lock(mutex_);
        std::erase(exchanges_, exchange);
        if (promiser_ == exchange) {
            promiser_ = nullptr;
        }
    }
    uint32_t read(uint64_t copy, uint32_t, Bytes &contents) override {
        const std::lock_guard lock(mutex_);
        contents = here_;
        return copy == copy_ ? 0u : GM_CLIPBOARD_REFUSED_CHANGED;
    }
    void offered(const ClipboardExchange &from, uint32_t change, uint32_t formats, bool) override {
        const std::lock_guard lock(mutex_);
        const auto found = std::find_if(exchanges_.begin(), exchanges_.end(), [&](const Exchange &each) { return each.get() == &from; });
        promiser_ = formats == 0u || found == exchanges_.end() ? nullptr : *found;
        change_ = change;
        format_ = (formats & 1u << GM_CLIPBOARD_TEXT) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG;
    }
    void copy(Bytes contents, uint32_t format = GM_CLIPBOARD_TEXT) {
        const std::lock_guard lock(mutex_);
        here_ = std::move(contents);
        promiser_ = nullptr;
        group_.copied(++copy_, 1u << format);
        for (const Exchange &each : exchanges_) {
            each->copied_here();
        }
    }
    // What an app would get.
    Bytes paste() {
        Exchange from;
        uint32_t change = 0u, format = 0u;
        {
            const std::lock_guard lock(mutex_);
            if (!promiser_) {
                return here_;
            }
            from = promiser_;
            change = change_;
            format = format_;
        }
        const auto pasted = from->paste(change, format, Clock::now());
        from->wait(pasted);
        return pasted->ok ? pasted->contents : Bytes{};
    }
    size_t connections() const {
        const std::lock_guard lock(mutex_);
        return exchanges_.size();
    }
    std::atomic<bool> on{true};
    std::atomic<int> begins{0};

private:
    ClipboardGroup group_;
    mutable std::mutex mutex_;
    std::vector<Exchange> exchanges_;
    Exchange promiser_;
    uint32_t change_ = 0u, format_ = 0u;
    Bytes here_;
    uint64_t copy_ = 0u;
};

// A computer that shares only its clipboard.
struct Desk {
    Desk(const Computer &computer, Node::Shared &shared, SignedGroup::Ptr group, uint8_t boot) : board(computer) {
        devices.clipboard = &board;
        node = std::make_unique<Node>(computer, shared, std::move(group), boot, [this, &computer](MemberNetworkConfig &config, GroupHolder &) {
            config.start = [this, &computer](const MemberLink &link) {
                ++sessions;
                return std::make_unique<DeviceSession>(link, devices, [&computer](const std::string &line) { std::cout << computer.name + ": " + line + "\n"; });
            };
        });
    }
    bool reconnected() const { return board.begins > sessions; }

    Board board;
    LocalDevices devices;
    std::atomic<int> sessions{0}; // Can be one more than expected if two met twice at the start.
    std::unique_ptr<Node> node;
};

Board::Bytes bytes_of(const std::string &text) { return {text.begin(), text.end()}; }

Board::Bytes large_png() {
    Board::Bytes bytes{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 9, 0, 0, 0, 9};
    bytes.resize(4'000'000u);
    for (size_t index = 24u; index < bytes.size(); ++index) {
        bytes[index] = static_cast<uint8_t>(index * 31u >> 5u);
    }
    return bytes;
}

std::vector<gm_group_route> clipboards(std::initializer_list<uint32_t> members) {
    std::vector<gm_group_route> routes;
    for (const uint32_t member : members) {
        routes.push_back({GM_GROUP_CLIPBOARD, member, GM_GROUP_NOBODY, 0u, 0u});
    }
    return routes;
}

void test_clipboard() {
    const Computer a("a"), b("b"), c("c");
    const std::vector<const Computer *> all{&a, &b, &c};
    const SignedGroup::Ptr group = make_group(1u, 1u, all, false, clipboards({0u, 1u, 2u}));
    Node::Shared shared;
    Desk on_a(a, shared, group, 1u), on_b(b, shared, group, 2u), on_c(c, shared, group, 3u);
    const std::vector<Desk *> desks{&on_a, &on_b, &on_c};
    const auto connected = [&] { return std::all_of(desks.begin(), desks.end(), [](Desk *each) { return each->board.connections() == 2u; }); };
    check(eventually(connected), "every pair shares the clipboard, whoever opened the session");
    int number = 0;
    for (int round = 0; round < 3; ++round) {
        for (Desk *const from : desks) {
            const auto everywhere = [&](const Board::Bytes &what) {
                return eventually([&] { return std::all_of(desks.begin(), desks.end(), [&](Desk *each) { return each->board.paste() == what; }); });
            };
            const Board::Bytes text = bytes_of("copy " + std::to_string(++number));
            from->board.copy(text);
            check(everywhere(text), "all paste a text");
            if (round == 0) {
                const Board::Bytes image = large_png();
                from->board.copy(image, GM_CLIPBOARD_PNG);
                check(everywhere(image), "and an image");
            }
        }
    }
    check(connected() && std::none_of(desks.begin(), desks.end(), [](Desk *each) { return each->reconnected(); }), "over the first connections");
}

void test_clipboard_changes() {
    const Computer a("a"), b("b"), c("c");
    const std::vector<const Computer *> all{&a, &b, &c};
    Node::Shared shared;
    const auto group = [&](uint32_t revision, std::initializer_list<uint32_t> members) { return make_group(1u, revision, all, false, clipboards(members)); };
    Desk on_a(a, shared, group(1u, {0u, 1u}), 1u), on_b(b, shared, group(1u, {0u, 1u}), 2u), on_c(c, shared, group(1u, {0u, 1u}), 3u);
    check(eventually([&] { return on_a.board.connections() == 1u && on_b.board.connections() == 1u; }), "two take part");
    on_a.board.copy(bytes_of("for b"));
    check(eventually([&] { return on_b.board.paste() == bytes_of("for b"); }), "they share");
    std::this_thread::sleep_for(300ms);
    check(on_c.board.connections() == 0u && on_c.board.paste().empty(), "and the third gets nothing");

    check(on_a.node->groups.offer(group(2u, {0u, 1u, 2u})) == GM_OK, "the hub lets it take part");
    check(eventually([&] { return on_c.board.paste() == bytes_of("for b"); }), "it gets the copy that still counts");
    check(eventually([&] { return on_a.board.connections() == 2u && on_b.board.connections() == 2u; }) && !on_a.reconnected() && !on_b.reconnected(),
          "without disturbing the others");

    for (Desk *const each : {&on_a, &on_b}) { // One of them opened the session between them.
        each->board.on = false;
        check(eventually([&] { return each->board.connections() == 0u && on_c.board.connections() == 1u; }), "a computer can stop sharing");
        std::this_thread::sleep_for(100ms);
        each->board.on = true;
        check(eventually([&] { return each->board.connections() == 2u && on_c.board.connections() == 2u; }), "and share again");
    }
    on_b.board.copy(bytes_of("from b"));
    check(eventually([&] { return on_a.board.paste() == bytes_of("from b") && on_c.board.paste() == bytes_of("from b"); }), "all share again");

    check(on_a.node->groups.offer(group(3u, {0u, 2u})) == GM_OK, "the hub takes b out");
    check(eventually([&] { return on_b.board.connections() == 0u && on_a.board.connections() == 1u && on_c.board.connections() == 1u; }), "it is cut off");
    on_c.board.copy(bytes_of("without b"));
    check(eventually([&] { return on_a.board.paste() == bytes_of("without b"); }), "the others go on");
    check(on_b.board.paste() == bytes_of("from b"), "and it hears nothing");
}

// What apps see through the virtual camera. The first byte of a frame is 1 in a keyframe, and
// the second tells whose camera it is.
class Screen final : public CameraSink {
public:
    uint64_t in_use() const override { return use; }
    void begin() override {
        wrong += active.exchange(true) ? 1 : 0;
        ++begins;
        need_key_ = true;
    }
    bool frame(std::span<const uint8_t> unit) override {
        wrong += !active || (need_key_ && unit[0] != 1u) ? 1 : 0;
        need_key_ = fail_next.exchange(false);
        from = unit[1];
        frames += need_key_ ? 0 : 1;
        return !need_key_;
    }
    void end() override { active = false; }
    std::atomic<uint64_t> use{0u};
    std::atomic<int> begins{0}, frames{0}, wrong{0}, from{0};
    std::atomic<bool> active{false}, fail_next{false};

private:
    bool need_key_ = false;
};

// A computer with a camera.
struct Lens {
    struct State {
        uint8_t name = 0u;
        std::atomic<int> opened{0}, running{0}, keyframes{0};
        std::atomic<bool> key{false}, drop{false}, allowed{true}, withdraw{false};
    };
    struct Peer final : MemberPeer {
        Peer(const MemberLink &link, State &camera)
            : channel(link.channel), state(camera),
              streams(link.channel, {link.identity, link.host, link.port, link.peer, link.peer_digest, link.points,
                                     [this](const AttachedRoute &) { return state.allowed ? std::optional<AttachedJob>(AttachedJob{film(state)}) : std::nullopt; }}) {}
        void poll() override {
            if (state.withdraw.exchange(false)) {
                streams.withdraw(GM_GROUP_CAMERA, "capture_ended");
            }
            streams.poll();
        }
        void request(const gm_member_message &message) override {
            if (message.kind == GM_MEMBER_CAMERA_KEYFRAME) {
                ++state.keyframes;
                state.key = true;
                channel.answer(member_message(GM_MEMBER_RESULT, message.kind));
            } else if (!streams.request(message)) {
                channel.refuse("NOT_FOUND", false);
            }
        }
        void event(const gm_member_message &message) override { (void)streams.event(message); }
        void ended(const std::vector<gm_session_stream> &gone) override { streams.ended(gone); }
        MemberChannel &channel;
        State &state;
        AttachedStreams streams;
    };
    static std::function<void(gm_runtime_tls_session *, Wake &, const std::atomic<bool> &)> film(State &state) {
        return [&state](gm_runtime_tls_session *tls, Wake &wake, const std::atomic<bool> &cancelled) {
            struct Count {
                std::atomic<int> &running;
                explicit Count(std::atomic<int> &value) : running(value) { ++running; }
                ~Count() { --running; }
            } const count(state.running);
            ++state.opened;
            state.key = true;
            for (uint32_t number = 1u; !cancelled && !state.drop.exchange(false); ++number) {
                std::vector<uint8_t> payload(2u + number * 997u % 40'000u, static_cast<uint8_t>(number));
                const bool key = state.key.exchange(false);
                payload[0] = key ? 1u : 0u;
                payload[1] = state.name;
                gm_video_frame_header header{};
                header.struct_size = sizeof(header);
                header.abi_version = GM_ABI_VERSION;
                header.flags = key ? GM_VIDEO_FRAME_KEYFRAME : 0u;
                header.payload_length = static_cast<uint32_t>(payload.size());
                header.capture_time_us = number * 10'000ull;
                std::array<uint8_t, GM_VIDEO_FRAME_HEADER_BYTES> wire{};
                require(gm_video_encode_frame_header(&header, {wire.data(), wire.size()}), "frame header");
                require(gm_runtime_tls_send_all(tls, {wire.data(), wire.size()}), "video");
                require(gm_runtime_tls_send_all(tls, {payload.data(), payload.size()}), "video");
                wake.wait(10ms);
            }
        };
    }
    Lens(const Computer &computer, uint8_t name, Node::Shared &shared, SignedGroup::Ptr group, uint8_t boot, bool connects = true) {
        state.name = name;
        node = std::make_unique<Node>(computer, shared, std::move(group), boot, [&](MemberNetworkConfig &config, GroupHolder &) {
            config.start = [this](const MemberLink &link) { return std::make_unique<Peer>(link, state); };
            if (!connects) {
                config.find = nullptr;
            }
        });
    }
    State state;
    std::unique_ptr<Node> node;
};

struct Viewer {
    Viewer(const Computer &computer, Node::Shared &shared, SignedGroup::Ptr group, uint8_t boot, bool connects = true) {
        devices.camera = 33u;
        devices.camera_sink = &screen;
        node = std::make_unique<Node>(computer, shared, std::move(group), boot, [&, connects](MemberNetworkConfig &config, GroupHolder &) {
            config.start = [this](const MemberLink &link) {
                return std::make_unique<DeviceSession>(link, devices, [](const std::string &line) { std::cout << "pc: " + line + "\n"; });
            };
            if (!connects) {
                config.find = nullptr;
            }
        });
    }
    Screen screen;
    LocalDevices devices;
    std::unique_ptr<Node> node;
};

void test_camera() {
    const Computer pc("pc"), mac("mac");
    const SignedGroup::Ptr group = make_group(1u, 1u, {&pc, &mac}, false, {{GM_GROUP_CAMERA, 1u, 0u, 44u, 33u}});
    for (const bool pc_connects : {true, false}) { // The connection for the video always goes the same way.
        Node::Shared shared;
        Lens lens(mac, 1u, shared, group, 2u, !pc_connects);
        Viewer viewer(pc, shared, group, 1u, pc_connects);
        Screen &screen = viewer.screen;
        check(eventually([&] { return viewer.node->network->connected().size() == 1u; }), "they are connected");
        std::this_thread::sleep_for(300ms);
        check(lens.state.opened == 0, "the camera stays off until an app looks");
        const auto began = Clock::now();
        screen.use = 1u;
        check(eventually([&] { return screen.frames > 0; }), "video arrives");
        std::cout << "first frame after " << (Clock::now() - began) / 1ms << " ms\n";
        screen.fail_next = true;
        check(eventually([&] { return lens.state.keyframes == 1; }), "a decoding error asks for a keyframe");
        int before = screen.frames;
        check(eventually([&] { return screen.frames > before + 20; }) && screen.begins == 1 && lens.state.keyframes == 1, "and the video goes on");
        lens.state.drop = true;
        check(eventually([&] { return screen.begins == 2; }), "a lost connection comes back");
        lens.state.withdraw = true;
        check(eventually([&] { return screen.begins == 3; }), "also after the other computer stopped it");
        screen.use = 0u;
        check(eventually([&] { return !screen.active && lens.state.running == 0; }), "it goes off when no app looks");
        lens.state.allowed = false;
        screen.use = 2u;
        std::this_thread::sleep_for(300ms);
        check(!screen.active, "a camera that is not allowed shows nothing");
        lens.state.allowed = true;
        check(eventually([&] { return screen.active.load(); }), "until it is");
        check(screen.wrong == 0, "all of it was right");
    }
}

void test_camera_changes() {
    const Computer pc("pc"), one("one"), two("two");
    const std::vector<const Computer *> all{&pc, &one, &two};
    const auto from = [&](uint32_t revision, uint32_t member) {
        return make_group(1u, revision, all, false, member == 0u ? std::vector<gm_group_route>{} : std::vector<gm_group_route>{{GM_GROUP_CAMERA, member, 0u, 44u, 33u}});
    };
    Node::Shared shared;
    Lens first(one, 1u, shared, from(1u, 1u), 2u), second(two, 2u, shared, from(1u, 1u), 3u);
    Viewer viewer(pc, shared, from(1u, 1u), 1u);
    Screen &screen = viewer.screen;
    screen.use = 1u;
    check(eventually([&] { return screen.frames > 5 && screen.from == 1; }), "one camera");
    for (uint32_t revision = 2u; revision < 8u; ++revision) {
        const int wanted = revision % 2u == 0u ? 2 : 1;
        check(viewer.node->groups.offer(from(revision, static_cast<uint32_t>(wanted))) == GM_OK, "the hub moves the route");
        check(eventually([&] { return screen.active && screen.from == wanted; }), "the other camera takes over");
        check(eventually([&] { return (wanted == 1 ? second : first).state.running == 0; }), "and the first goes off");
    }
    check(viewer.node->groups.offer(from(8u, 0u)) == GM_OK, "the hub removes the route");
    check(eventually([&] { return !screen.active && first.state.running == 0 && second.state.running == 0; }), "both are off");
    check(screen.wrong == 0, "never two at once");
}

// A computer with nothing but a mouse. It follows the routes as the app does.
class Hands final : public InputEndpoint {
public:
    bool enabled() const override { return on; }
    void begin(const InputPeer &peer, Send send) override {
        const std::lock_guard lock(mutex_);
        wrong += send_ ? 1 : 0;
        peer_ = peer;
        send_ = std::move(send);
        control_ = peer.first ? 1u : 2u;
        ++begins;
    }
    void received(const InputItem &item) override {
        const auto &message = std::get<gm_input_message>(item);
        const std::lock_guard lock(mutex_);
        const bool theirs = message.control % 2u == (peer_.first ? 0u : 1u);
        if (message.kind == GM_INPUT_ENTER) {
            wrong += theirs ? 0 : 1;
            put(peer_.routes->from_peer ? GM_INPUT_ACCEPT : GM_INPUT_REFUSE, message.control, peer_.routes->from_peer ? 0u : GM_INPUT_REFUSED_PERMISSION);
        } else if (message.kind == GM_INPUT_ACCEPT) {
            ++accepted;
        } else if (message.kind == GM_INPUT_REFUSE) {
            ++refused;
        } else if (message.kind == GM_INPUT_MOVE) {
            moved = message.total_x;
        } else if (message.kind == GM_INPUT_BUTTON) {
            ++clicks;
        }
    }
    bool failed() const override { return broken; }
    void end() override {
        const std::lock_guard lock(mutex_);
        send_ = nullptr;
        broken = false;
        ++ends;
    }
    bool connected() const { return begins > ends; }
    void ask() {
        const std::lock_guard lock(mutex_);
        control_ += 2u;
        put(GM_INPUT_ENTER, control_, GM_INPUT_EDGE_LEFT);
    }
    void drag(int32_t steps) {
        const std::lock_guard lock(mutex_);
        for (int32_t x = 1; x <= steps; ++x) {
            put(GM_INPUT_MOVE, control_, 0u, x);
        }
        put(GM_INPUT_BUTTON, control_, 1u, steps);
    }
    std::atomic<bool> on{true}, broken{false};
    std::atomic<int> begins{0}, ends{0}, wrong{0}, accepted{0}, refused{0}, clicks{0}, moved{0};

private:
    void put(uint32_t kind, uint32_t control, uint32_t state, int32_t x = 0) {
        gm_input_message message{};
        message.struct_size = sizeof(message);
        message.abi_version = GM_ABI_VERSION;
        message.kind = kind;
        message.control = control;
        message.state = state;
        message.total_x = x;
        message.monitor = kind == GM_INPUT_ENTER ? 1u : 0u;
        message.code = kind == GM_INPUT_BUTTON ? 1u : 0u;
        if (send_) {
            send_(message);
        }
    }
    std::mutex mutex_;
    Send send_;
    InputPeer peer_;
    uint32_t control_ = 0u;
};

struct Mouse {
    Mouse(const Computer &computer, Node::Shared &shared, SignedGroup::Ptr group, uint8_t boot, bool connects = true) {
        devices.input = &hands;
        node = std::make_unique<Node>(computer, shared, std::move(group), boot, [&, connects](MemberNetworkConfig &config, GroupHolder &) {
            config.start = [this, name = computer.name](const MemberLink &link) {
                return std::make_unique<DeviceSession>(link, devices, [name](const std::string &line) { std::cout << name + ": " + line + "\n"; });
            };
            if (!connects) {
                config.find = nullptr;
            }
        });
    }
    Hands hands;
    LocalDevices devices;
    std::unique_ptr<Node> node;
};

void test_input() {
    const Computer a("a"), b("b");
    const gm_group_route there{GM_GROUP_INPUT, 0u, 1u, 0u, 0u}, back{GM_GROUP_INPUT, 1u, 0u, 0u, 0u};
    const auto group = [&](uint32_t revision, std::vector<gm_group_route> routes) { return make_group(1u, revision, {&a, &b}, false, routes); };
    for (const bool a_connects : {true, false}) {
        Node::Shared shared;
        Mouse on_a(a, shared, group(1u, {there}), 1u, a_connects), on_b(b, shared, group(1u, {there}), 2u, !a_connects);
        Hands &from = on_a.hands, &to = on_b.hands;
        const auto connected = [&] { return from.connected() && to.connected(); };
        check(eventually(connected), "the mouse can cross, whoever opened the session");
        from.ask();
        to.ask();
        check(eventually([&] { return from.accepted == 1 && to.refused == 1; }), "only the way that has a route");
        from.drag(5'000);
        check(eventually([&] { return to.clicks == 1; }) && to.moved == 5'000, "all of the movement arrives before the click");
        check(on_a.node->groups.offer(group(2u, {there, back})) == GM_OK, "the hub adds the way back");
        check(eventually([&] { to.ask(); std::this_thread::sleep_for(20ms); return to.accepted > 0; }), "then it works too");
        check(from.begins == 1 && to.begins == 1, "over the same connection");
        check(on_a.node->groups.offer(group(3u, {back})) == GM_OK, "the hub takes the first way back");
        check(eventually([&] { from.ask(); std::this_thread::sleep_for(20ms); return from.refused > 0; }), "it is refused");
        check(from.begins == 1 && to.begins == 1, "still over the same connection");
        to.broken = true;
        check(eventually([&] { return from.begins == 2 && to.begins == 2 && connected(); }), "a broken connection is made again");
        for (Hands *const each : {&from, &to}) {
            each->on = false;
            check(eventually([&] { return !from.connected() && !to.connected(); }), "either end can switch it off");
            each->on = true;
            check(eventually(connected), "and on");
        }
        check(on_a.node->groups.offer(group(4u, {})) == GM_OK, "the hub removes the routes");
        check(eventually([&] { return !from.connected() && !to.connected(); }), "nothing is left");
        check(from.wrong == 0 && to.wrong == 0, "the two never take the same number");
    }
}

// The app's mouse serves one computer at a time.
void test_input_changes() {
    const Computer pc("pc"), one("one"), two("two");
    const std::vector<const Computer *> all{&pc, &one, &two};
    const auto to = [&](uint32_t revision, uint32_t member) { return make_group(1u, revision, all, false, {{GM_GROUP_INPUT, 0u, member, 0u, 0u}}); };
    Node::Shared shared;
    Mouse here(pc, shared, to(1u, 1u), 1u), first(one, shared, to(1u, 1u), 2u), second(two, shared, to(1u, 1u), 3u);
    check(eventually([&] { return here.hands.connected() && first.hands.connected(); }), "one is beside this computer");
    for (uint32_t revision = 2u; revision < 8u; ++revision) {
        Hands &wanted = revision % 2u == 0u ? second.hands : first.hands, &other = revision % 2u == 0u ? first.hands : second.hands;
        check(here.node->groups.offer(to(revision, revision % 2u == 0u ? 2u : 1u)) == GM_OK, "the hub moves the route");
        const int before = here.hands.accepted;
        check(eventually([&] { here.hands.ask(); std::this_thread::sleep_for(20ms); return here.hands.accepted > before && wanted.connected() && !other.connected(); }),
              "the other one takes its place");
    }
    check(here.hands.wrong + first.hands.wrong + second.hands.wrong == 0, "never two at once");
}

gm_member_device device(uint64_t id, uint32_t kind, uint32_t part) {
    gm_member_device made{};
    made.id = id;
    made.kind = kind;
    made.part = part;
    made.state = GM_MEMBER_DEVICE_READY;
    set_text(made.label, "Device " + std::to_string(id));
    return made;
}

void test_starting_routes() {
    const Computer pc("pc"), mac("mac"), other("other");
    LocalDevices own;
    own.speakers = 11u;
    own.microphone = 12u;
    own.camera = 13u;
    using Route = GroupDraft::Route;
    const std::vector<gm_member_device> list{device(21u, GM_GROUP_MICROPHONE, GM_MEMBER_USES), device(22u, GM_GROUP_SOUND, GM_MEMBER_PROVIDES), device(23u, GM_GROUP_SOUND, GM_MEMBER_USES),
                    device(24u, GM_GROUP_SOUND, GM_MEMBER_USES), device(25u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES), device(26u, GM_GROUP_CAMERA, GM_MEMBER_PROVIDES)};
    const Route sound{GM_GROUP_SOUND, pc.key, mac.key, 11u, 23u}, voice{GM_GROUP_MICROPHONE, mac.key, pc.key, 25u, 12u}, picture{GM_GROUP_CAMERA, mac.key, pc.key, 26u, 13u};
    const auto start = [&](const std::vector<Route> &before, const Approval &approval, const std::vector<Route> &wanted, const char *what) {
        GroupDraft draft(*make_group(1u, 1u, {&pc, &mac, &other}));
        draft.routes = before;
        add_starting_routes(draft, pc.key, own, mac.key, list, approval);
        check(draft.routes.size() == wanted.size() && std::all_of(wanted.begin(), wanted.end(), [&](const Route &each) {
                  return std::count(draft.routes.begin(), draft.routes.end(), each) == 1;
              }), what);
    };
    start({}, {}, {sound}, "a new computer gets the sound");
    start({}, {{}, "", true, true, true, true},
          {sound, voice, picture, {GM_GROUP_INPUT, pc.key, mac.key}, {GM_GROUP_INPUT, mac.key, pc.key}, {GM_GROUP_CLIPBOARD, pc.key}, {GM_GROUP_CLIPBOARD, mac.key}},
          "one from 0.2 keeps what it had");
    const Route moved{GM_GROUP_SOUND, pc.key, mac.key, 11u, 24u}, taken{GM_GROUP_MICROPHONE, other.key, pc.key, 31u, 12u};
    start({moved, taken}, {{}, "", true}, {moved, taken, picture}, "what is there stays");
    own.speakers = own.camera = 0u;
    start({}, {{}, "", true}, {voice}, "a device that is not there gets nothing");
}

// Pairing, joining, the first routes, and leaving.
// A folder of its own for each computer that is a whole program in a test.
struct Folder {
    Folder() : path(std::filesystem::temp_directory_path() / ("ghostmedia-group-" + std::to_string(Clock::now().time_since_epoch().count()))) { std::filesystem::remove_all(path); }
    ~Folder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    const std::filesystem::path path;
};

std::unique_ptr<Membership> open_member(const Computer &self, const std::string &label, const GroupStore &store, const LocalDevices &devices, Node::Shared &shared, bool create) {
    MembershipConfig config;
    config.identity = self.identity.get();
    config.label = label;
    config.create = create;
    config.log = [label](const std::string &line) { std::cout << label + ": " + line + "\n"; };
    config.find = [&shared, name = self.name](const std::atomic<bool> &) {
        const std::lock_guard lock(shared.mutex);
        std::vector<ServerAddress> all;
        for (const auto &[each, address] : shared.addresses) {
            if (each != name) {
                all.push_back(address);
            }
        }
        return all;
    };
    auto made = std::make_unique<Membership>(config, store, devices);
    const std::lock_guard lock(shared.mutex);
    shared.addresses[self.name] = {"127.0.0.1", made->port()};
    return made;
}

void test_membership() {
    const Computer pc("pc"), mac("mac"), next("next");
    const Folder folder;
    const GroupStore store(folder.path);

    struct Far final : MemberPeer { // Has more devices than fit in one answer.
        Far(const MemberLink &link, std::atomic<uint64_t> &first, Listener &plays) : channel(link.channel), first_device(first), last(first), streams(link.channel, config(link, plays)) {}
        static AudioStreamsConfig config(const MemberLink &link, Listener &plays) {
            AudioStreamsConfig made;
            made.tls = link.tls;
            made.udp = link.udp;
            made.host = link.host;
            made.own_digest = link.own_digest;
            made.peer_digest = link.peer_digest;
            made.sink = [&](const AudioRoute &) { return &plays; };
            return made;
        }
        void poll() override {
            if (last != first_device) {
                last = first_device;
                channel.tell(member_message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_DEVICE_CHANGED));
            }
            streams.poll();
        }
        void request(const gm_member_message &message) override {
            if (message.kind != GM_MEMBER_DEVICE_LIST) {
                (void)streams.request(message);
                return;
            }
            gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
            set_text(result.name, first_device < 200u ? "MacBook" : "MacBook Pro");
            result.input_state = GM_MEMBER_DEVICE_READY;
            result.clipboard_state = GM_MEMBER_DEVICE_READY;
            for (uint64_t id = first_device; id < first_device + 20u; ++id) {
                if (id <= message.after) {
                    continue;
                }
                if (result.device_count == GM_MEMBER_MAX_DEVICES) {
                    result.more = 1u;
                    break;
                }
                result.devices[result.device_count++] = device(id, id == first_device + 19u ? GM_GROUP_SOUND : GM_GROUP_CAMERA, GM_MEMBER_USES);
            }
            channel.answer(result);
        }
        void event(const gm_member_message &message) override { (void)streams.event(message); }
        void ended(const std::vector<gm_session_stream> &gone) override { streams.ended(gone); }
        MemberChannel &channel;
        std::atomic<uint64_t> &first_device;
        uint64_t last;
        AudioStreams streams;
    };
    LocalDevices devices;
    std::atomic<bool> paused{false};
    devices.speakers = store.device_id("speakers");
    devices.open_speakers = [] { return std::make_unique<ToneSpeakers>(); };
    devices.speakers_stopped = &paused;
    std::atomic<uint64_t> first_device{100u};
    Listener plays, next_plays;
    Node::Shared shared;
    const auto computer = [&](const Computer &self, uint8_t boot, Listener &listener) {
        return std::make_unique<Node>(self, shared, nullptr, boot, [&](MemberNetworkConfig &config, GroupHolder &) {
            config.approved = [&] { return std::vector<KeyDigest>{pc.digest}; };
            config.start = [&](const MemberLink &link) { return std::make_unique<Far>(link, first_device, listener); };
        });
    };
    const auto open = [&] { return open_member(pc, "The PC", store, devices, shared, true); };
    const auto routes = [](const Membership &hub) { return GroupDraft(*hub.group()).routes; };
    const auto reaches = [](const Membership &hub, const Computer &other) {
        const std::vector<MemberKey> all = hub.connected();
        return std::find(all.begin(), all.end(), other.key) != all.end();
    };
    const auto sound_to = [&](const Computer &other, uint64_t device) { return GroupDraft::Route{GM_GROUP_SOUND, pc.key, other.key, devices.speakers, device}; };

    std::unique_ptr<Membership> hub = open();
    std::unique_ptr<Node> on_mac = computer(mac, 2u, plays), on_next = computer(next, 3u, next_plays);
    std::this_thread::sleep_for(500ms);
    check(hub->connected().empty() && hub->group()->config().member_count == 1u && hub->view().hub, "nobody joins without an approval");
    hub->approve({mac.digest, "The Mac"});
    on_mac->network->look_now();
    check(eventually([&] { return reaches(*hub, mac) && plays.packets > 20; }, 12s), "an approved computer joins and plays the sound");
    check(on_next->groups.current() == nullptr && next_plays.packets == 0, "and only that one");
    check(eventually([&] { return GroupDraft(*hub->group()).find(mac.key)->label == "MacBook"; }), "under the name that it gives itself");
    check(GroupDraft(*hub->group()).find(pc.key)->label == "The PC", "and the hub has its own");
    check(routes(*hub) == std::vector<GroupDraft::Route>{sound_to(mac, 119u)}, "it starts with the sound alone, on the device of the last page");
    check(store.approvals().empty(), "the approval is used up");

    hub->approve({next.digest, "The next one"});
    on_next->network->look_now();
    check(eventually([&] { return reaches(*hub, next) && next_plays.packets > 20; }, 12s), "a third computer joins");
    int packets = plays.packets;
    check(reaches(*hub, mac) && eventually([&] { return plays.packets > packets + 50; }) && plays.begins == 1, "and the second one plays on");

    // As the screen does it: from what the user sees to an edit.
    Membership::View seen = hub->view();
    const uint32_t pc_place = seen.group->place_of(pc.key), mac_place = seen.group->place_of(mac.key);
    const gm_route_port own_text{pc_place, GM_GROUP_CLIPBOARD, 0u, 0u}, its_text{mac_place, GM_GROUP_CLIPBOARD, 0u, 0u};
    gm_route_edit edit{};
    std::vector<gm_route_member> known = seen.known();
    check(known.size() == 3u && gm_route_join(&seen.group->config(), known.data(), known.size(), &own_text, &its_text, &edit) == GM_OK && edit.add_count == 2u, "the view fits the shared rules");
    check(hub->apply(seen.group, edit) == GM_OK && routes(*hub).size() == 4u, "a line that is drawn is a route");
    check(hub->apply(seen.group, edit) == GM_STATE_CONFLICT, "an edit of an old view is refused");
    check(eventually([&] { return on_mac->groups.current()->bytes() == hub->group()->bytes(); }), "it reaches the other computer");
    seen = hub->view();
    const gm_group_route to_mac{GM_GROUP_SOUND, pc_place, mac_place, devices.speakers, 119u};
    known = seen.known();
    uint32_t state = 0u, who = 0u;
    check(gm_route_state(&seen.group->config(), known.data(), known.size(), &to_mac, &state, &who) == GM_OK && state == GM_ROUTE_READY, "nothing is in its way");
    packets = next_plays.packets;
    check(hub->erase(seen.group, {to_mac}) == GM_OK && eventually([&] { return plays.ends == 1; }), "a deleted line stops the sound");
    check(eventually([&] { return next_plays.packets > packets + 50; }) && next_plays.begins == 1, "but not that of the third computer");

    first_device = 200u;
    check(eventually([&] {
              const Membership::View now = hub->view();
              return now.members[mac_place].devices.devices.back().id == 219u;
          }), "a changed list is read again");
    check(routes(*hub).size() == 3u, "and changes no route");
    check(eventually([&] { return GroupDraft(*hub->group()).find(mac.key)->label == "MacBook Pro"; }), "a computer that was renamed has its new name");
    devices.name = "The new PC";
    hub->poll();
    check(GroupDraft(*hub->group()).find(pc.key)->label == "The new PC", "and so has the hub");
    devices.name = "The PC";
    hub->poll();

    hub.reset();
    hub = open();
    check(hub->group()->config().member_count == 3u && routes(*hub).size() == 3u, "the group is still there after a restart");
    check(eventually([&] { return reaches(*hub, mac) && reaches(*hub, next); }, 12s), "and all of them meet again");

    on_mac.reset(); // It loses its files.
    on_mac = computer(mac, 4u, plays);
    check(eventually([&] { return reaches(*hub, mac) && on_mac->groups.current() != nullptr; }, 12s), "a member that lost its group gets it again without an approval");

    check(eventually([&, before = next_plays.packets.load()] { return next_plays.packets > before + 20; }, 12s), "the sound is back");
    const int ended = next_plays.ends;
    const size_t drawn = routes(*hub).size();
    paused = true;
    check(eventually([&] { return next_plays.ends > ended; }), "pausing ends the sound");
    packets = next_plays.packets;
    std::this_thread::sleep_for(300ms);
    check(next_plays.packets == packets && routes(*hub).size() == drawn, "nothing more is sent, and the line stays");
    paused = false;
    check(eventually([&] { return next_plays.packets > packets + 20; }), "it plays again afterwards");

    check(hub->remove(mac.digest) == GM_OK && hub->group()->place_of(mac.key) == GM_GROUP_NOBODY, "a computer is taken out");
    check(eventually([&] { return on_mac->live(pc) == 0; }), "its session ends");
    on_mac->network->look_now();
    std::this_thread::sleep_for(1s);
    check(!reaches(*hub, mac) && hub->group()->config().member_count == 2u, "and it does not walk back in");
    check(reaches(*hub, next), "the others stay");
    check(plays.wrong == 0 && next_plays.wrong == 0, "all of the sound was right");
}

void test_approvals() {
    const Computer mac("mac"), other("other");
    const Folder folder;
    const GroupStore store(folder.path);
    check(store.approvals().empty(), "nothing is approved at first");
    const std::vector<Approval> all{{mac.digest, "The Mac, upstairs", true, false, true, false}, {other.digest, "Other", false, true, false, true}};
    store.save_approvals(all);
    check(GroupStore(folder.path).approvals() == all, "everything about them comes back");
    bool refused = false;
    try {
        store.save_approvals({{mac.digest, "two\nlines"}});
    } catch (const std::invalid_argument &) {
        refused = true;
    }
    check(refused && store.approvals() == all, "a bad name changes nothing");
    store.save_approvals({});
    check(store.approvals().empty(), "they can all be used up");
}

void test_stops() {
    struct Desk final : InputEndpoint {
        bool enabled() const override { return true; }
        bool allows_control() const override { return allowed; }
        void begin(const InputPeer &, Send) override {}
        void received(const InputItem &) override {}
        bool failed() const override { return false; }
        void end() override {}
        std::atomic<bool> allowed{true};
    } desk;
    const Computer pc("pc"), mac("mac");
    const Folder pc_folder, mac_folder;
    const GroupStore pc_store(pc_folder.path / "pc"), mac_store(mac_folder.path / "mac");
    std::atomic<bool> paused{false};
    LocalDevices with_sound;
    with_sound.speakers = 7u;
    with_sound.open_speakers = [] { return std::make_unique<ToneSpeakers>(); };
    with_sound.speakers_stopped = &paused;
    LocalDevices with_desk;
    with_desk.input = &desk;
    Node::Shared shared;
    const auto on_pc = open_member(pc, "The PC", pc_store, with_sound, shared, true);
    const auto on_mac = open_member(mac, "The Mac", mac_store, with_desk, shared, false);
    on_mac->approve({pc.digest, "The PC"});
    on_pc->approve({mac.digest, "The Mac"});
    const auto state = [&]() -> uint32_t {
        const Membership::View view = on_pc->view();
        const uint32_t place = view.group->place_of(mac.key);
        return place == GM_GROUP_NOBODY || !view.members[place].listed ? 0u : view.members[place].devices.input_state;
    };
    check(eventually([&] { return state() == GM_MEMBER_DEVICE_READY; }, 15s), "the hub knows that the Mac can be controlled");
    desk.allowed = false;
    check(eventually([&] { return state() == GM_MEMBER_DEVICE_STOPPED; }), "and hears when its user stops that");
    desk.allowed = true;
    check(eventually([&] { return state() == GM_MEMBER_DEVICE_READY; }), "and when they allow it again");
    const auto sound = [&]() -> uint32_t {
        const Membership::View view = on_mac->view();
        const uint32_t place = view.group ? view.group->place_of(pc.key) : GM_GROUP_NOBODY;
        return place == GM_GROUP_NOBODY || view.members[place].devices.devices.empty() ? 0u : view.members[place].devices.devices[0].state;
    };
    check(eventually([&] { return sound() == GM_MEMBER_DEVICE_READY; }), "the Mac knows the sound of the PC");
    paused = true;
    check(eventually([&] { return sound() == GM_MEMBER_DEVICE_STOPPED; }), "and hears when that is paused");
    paused = false;
    check(eventually([&] { return sound() == GM_MEMBER_DEVICE_READY; }), "and when it goes on");
}

void test_move_hub() {
    const Computer pc("pc"), mac("mac"), third("third");
    const Folder pc_folder, mac_folder, third_folder;
    const GroupStore pc_store(pc_folder.path / "pc"), mac_store(mac_folder.path / "mac"), third_store(third_folder.path / "third");
    LocalDevices none;
    Node::Shared shared;
    const auto on_pc = open_member(pc, "The PC", pc_store, none, shared, true);
    auto on_mac = open_member(mac, "The Mac", mac_store, none, shared, false);
    auto on_third = open_member(third, "The third", third_store, none, shared, false);
    check(on_mac->group() == nullptr && on_mac->view().members.empty(), "a computer can wait for a group");
    on_mac->approve({pc.digest, "The PC"});
    on_third->approve({pc.digest, "The PC"});
    on_pc->approve({mac.digest, "The Mac"});
    on_pc->approve({third.digest, "The third"});
    const auto all = [&] {
        on_mac->poll();
        on_third->poll();
        return on_pc->connected().size() == 2u && on_mac->group() && on_third->group() && on_pc->group()->config().member_count == 3u &&
               on_mac->group()->bytes() == on_pc->group()->bytes() && on_third->group()->bytes() == on_pc->group()->bytes() && pc_store.approvals().empty();
    };
    check(eventually(all, 20s), "both join the PC");
    check(!on_mac->view().hub && mac_store.approvals().empty(), "as members");
    const auto rename = [](GroupDraft &draft) { draft.members.front().label = "Renamed"; };
    check(on_mac->change(rename) == GM_STATE_CONFLICT && on_mac->move_hub(third.key) == GM_STATE_CONFLICT, "a member changes nothing");
    check(on_pc->move_hub(pc.key) == GM_STATE_CONFLICT, "the hub is not moved to itself");

    on_third.reset(); // Away during the move.
    check(eventually([&] { return on_pc->connected().size() == 1u; }), "one leaves");
    check(on_pc->move_hub(third.key) == GM_STATE_CONFLICT, "the hub is not moved to a computer that is away");
    check(on_pc->move_hub(mac.key) == GM_OK && on_pc->view().moving, "the hub is on its way");
    check(on_pc->change(rename) == GM_STATE_CONFLICT && on_pc->remove(third.digest) == GM_STATE_CONFLICT, "and changes nothing any more");
    check(eventually([&] { return on_mac->view().moving; }), "the Mac hears of it");
    on_mac.reset(); // Closed before it could sign.
    on_mac = open_member(mac, "The Mac", mac_store, none, shared, false);
    on_mac->poll();
    check(on_mac->view().hub && !on_mac->view().moving && on_mac->group()->config().term == 2u, "it finishes the move when it starts");
    check(eventually([&] { return on_pc->group()->bytes() == on_mac->group()->bytes(); }, 12s) && !on_pc->view().hub, "the PC is a member now");
    check(on_pc->change(rename) == GM_STATE_CONFLICT && on_mac->change(rename) == GM_OK, "the Mac makes the changes");
    on_third = open_member(third, "The third", third_store, none, shared, false);
    check(eventually([&] { return on_third->group()->bytes() == on_mac->group()->bytes() && on_pc->group()->bytes() == on_mac->group()->bytes(); }, 15s), "and the one that was away follows");
}

// Only the right connection reaches a stream.
void test_attach() {
    AttachPoints points;
    MemberKey peer{};
    peer.fill(1u);
    SessionIdBytes session{};
    session.fill(2u);
    int taken = 0;
    const auto expect = [&](uint32_t stream) { return points.expect(peer, GM_GROUP_INPUT, session, stream, [&](AttachedSocket) { ++taken; }); };
    const auto attach = [&](const std::function<void(AttachMessage &, MemberKey &)> &change, const AttachToken &token) {
        AttachMessage message{GM_GROUP_INPUT, 4u, session, token}, read;
        MemberKey from = peer;
        change(message, from);
        check(decode_attach(encode_attach(message), read) && read.kind == message.kind && read.token == message.token, "it can be read back");
        return points.attach(from, read, {});
    };
    const auto right = [](AttachMessage &, MemberKey &) {};
    const AttachToken old = expect(4u), token = expect(4u), other = expect(6u);
    check(!attach(right, old), "a new token replaces the last one");
    check(!attach(right, other), "another stream's token");
    check(!attach([](AttachMessage &m, MemberKey &) { m.kind = GM_GROUP_CLIPBOARD; }, token), "another kind");
    check(!attach([](AttachMessage &m, MemberKey &) { m.session_id[3] = 9u; }, token), "another session");
    check(!attach([](AttachMessage &, MemberKey &k) { k[31] = 9u; }, token), "another computer");
    check(taken == 0 && attach(right, token) && taken == 1, "the right one");
    check(!attach(right, token), "only once");
    const AttachToken gone = expect(4u);
    points.forget(session, 4u);
    check(!attach(right, gone) && taken == 1, "nobody waits any more");
}

// The probe runs one session with a program on another computer, with a key and a group made
// only for this. The Mac has the same one, and the steps are the same in both.
//   probe --identity FOLDER                          prints this end's public key
//   probe --identity FOLDER --peer KEY --role hub|member --listen PORT|--connect HOST:PORT [--new]
// With --tone SECONDS it instead sends sounds both ways and a microphone from the member to
// the hub, counts packets, and plays nothing. --playout sets the target in ms. It always makes a new group.
// Without --new it goes on with the group of the last run, whose hub changes in every run.

void say(const std::string &line) { std::cout << line + "\n" << std::flush; }

void step(bool good, const std::string &what) {
    say((good ? "ok    " : "WRONG ") + what);
    if (!good) {
        throw std::runtime_error("stopped at: " + what);
    }
}

std::vector<uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)), {});
}

void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file.flush()) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

MemberKey key_from_hex(const std::string &hex) {
    MemberKey key{};
    if (hex.size() != key.size() * 2u || hex.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw std::runtime_error("--peer needs 64 lowercase hexadecimal digits");
    }
    for (size_t index = 0u; index < key.size(); ++index) {
        key[index] = static_cast<uint8_t>(std::stoul(hex.substr(index * 2u, 2u), nullptr, 16));
    }
    return key;
}

gm_runtime_tcp_socket *probe_socket(const std::string &listen, const std::string &connect) {
    gm_runtime_tcp_socket *socket = nullptr;
    if (!listen.empty()) {
        gm_runtime_tcp_socket *listener = nullptr;
        require(gm_runtime_tcp_listen_ipv4(static_cast<uint16_t>(std::stoul(listen)), 300'000u, &listener), "listening");
        const std::unique_ptr<gm_runtime_tcp_socket, Destroy> owned(listener);
        say("listening on port " + listen);
        require(gm_runtime_tcp_accept(listener, 300'000u, &socket), "waiting for the other computer");
        return socket;
    }
    const size_t colon = connect.rfind(':');
    const auto port = static_cast<uint16_t>(std::stoul(connect.substr(colon + 1u)));
    for (const auto until = Clock::now() + 60s; Clock::now() < until; std::this_thread::sleep_for(300ms)) {
        if (gm_runtime_tcp_connect(connect.substr(0u, colon).c_str(), port, 3000u, &socket) == GM_OK) {
            return socket;
        }
    }
    throw std::runtime_error("the other computer does not answer");
}

void probe_tone(const Computer &self, const Computer &peer, bool hub, gm_runtime_tcp_socket *socket, bool opener, int seconds, uint32_t playout_ms) {
    Tone tone;
    Listener speaker, recorder;
    const std::vector<gm_group_route> routes{{GM_GROUP_SOUND, 0u, 1u, 11u, 22u}, {GM_GROUP_SOUND, 1u, 0u, 23u, 12u}, {GM_GROUP_MICROPHONE, 1u, 0u, 24u, 13u}};
    End end(self, peer, socket, opener, hub ? make_group(1u, 1u, {&self}, false, {}, 0x5bu) : nullptr, [&](MemberChannelConfig &config, GroupHolder &groups) {
        config.udp_port = 51848u;
        if (hub) {
            config.admit = [&](const MemberKey &key) {
                return key == peer.key && groups.offer(make_group(1u, 2u, {&self, &peer}, false, routes, 0x5bu)) == GM_OK;
            };
        }
    }, [&](End &, AudioStreamsConfig &config) {
        config.sink = [&](const AudioRoute &) { return &speaker; };
        config.source = [&](const AudioRoute &) { return &tone; };
        config.playout_target_ms = playout_ms;
        config.rekey_interval = 20s;
    });
    step(eventually([&] { return end.over || (end.is_ready && end.in_step); }, 10s) && !end.over, "the session is ready");
    const AudioRoute out = hub ? kSoundOut : kSoundBack, in = hub ? kSoundBack : kSoundOut;
    end.with([&](MemberChannel &) {
        end.streams->play(out.from, out.to, tone);
        if (hub) {
            end.streams->record(24u, 13u, recorder);
        }
    });
    step(eventually([&] { return end.over || (end.playing(out) && speaker.packets > 0 && (hub ? recorder.packets > 0 : end.playing(kMicBack))); }, 10s) && !end.over,
         "all streams run");
    const auto show = [&](const char *name, const AudioRoute &route) {
        const AudioStreamStats now = end.stats(route);
        say(std::string("      ") + name + ": sent " + std::to_string(now.sent) + ", skipped " + std::to_string(now.skipped) + ", failed " +
            std::to_string(now.send_failures) + ", received " + std::to_string(now.received) + ", missing " + std::to_string(now.missing) + ", out of order " +
            std::to_string(now.out_of_order) + ", longest wait " + std::to_string(now.longest_wait_us / 1000u) + " ms, feedback " +
            std::to_string(now.feedback) + ", rekeys " + std::to_string(now.rekeys));
        return now;
    };
    const auto until = Clock::now() + std::chrono::seconds(seconds);
    while (Clock::now() < until && !end.over) {
        std::this_thread::sleep_for(std::min<Clock::duration>(10s, until - Clock::now()));
        if (!end.over) {
            say("after " + std::to_string(seconds - (until - Clock::now()) / 1s) + " s");
            show("sound out ", out);
            show("sound in  ", in);
            show("microphone", kMicBack);
        }
    }
    if (hub) {
        step(!end.over, "they last for " + std::to_string(seconds) + " s");
        end.with([](MemberChannel &channel) { channel.close("probe done"); });
    }
    step(eventually([&] { return end.over.load(); }, 10s) && end.error.empty() && end.reason == "probe done", "the session closes with the right reason");
    say("peaks: sound " + std::to_string(speaker.peak) + ", microphone " + std::to_string(recorder.peak) + "; samples unlike this program's tone: " +
        std::to_string(speaker.wrong + recorder.wrong) + " packets");
    step(speaker.begins == 1 && speaker.ends == 1, "the sound never had to start again");
}

void probe(std::map<std::string, std::string> args) {
    const std::filesystem::path folder = args.at("--identity");
    std::filesystem::create_directories(folder);
    Computer self("windows");
    if (const std::vector<uint8_t> saved = read_file(folder / "key"); !saved.empty()) {
        gm_runtime_identity *loaded = nullptr;
        require(gm_runtime_identity_renew_certificate({saved.data(), saved.size()}, &loaded), "reading the test key");
        self.use(loaded);
    } else {
        std::vector<uint8_t> bytes(256u);
        size_t size = 0u;
        require(gm_runtime_identity_private_key_pkcs8(self.identity.get(), {bytes.data(), bytes.size()}, &size), "copying the test key");
        bytes.resize(size);
        write_file(folder / "key", bytes);
    }
    if (args["--peer"].empty()) {
        for (const uint8_t byte : self.key) {
            std::cout << "0123456789abcdef"[byte >> 4u] << "0123456789abcdef"[byte & 15u];
        }
        std::cout << "\n";
        return;
    }
    const Computer peer("mac", key_from_hex(args["--peer"]));
    const bool hub = args.at("--role") == "hub";
    if (!hub && args.at("--role") != "member") {
        throw std::runtime_error("--role is hub or member");
    }
    if (args["--listen"].empty() == args["--connect"].empty()) {
        throw std::runtime_error("either --listen or --connect");
    }

    if (args.count("--tone") != 0u) {
        probe_tone(self, peer, hub, probe_socket(args["--listen"], args["--connect"]), !args["--connect"].empty(), std::stoi(args["--tone"]),
                   args["--playout"].empty() ? 120u : static_cast<uint32_t>(std::stoul(args["--playout"])));
        return;
    }
    if (args.count("--new") != 0u) {
        std::filesystem::remove(folder / "group");
    }
    SignedGroup::Ptr group;
    if (std::vector<uint8_t> saved = read_file(folder / "group"); saved.size() > GM_GROUP_SIGNATURE_BYTES) {
        GroupSignature signature{};
        std::copy(saved.end() - GM_GROUP_SIGNATURE_BYTES, saved.end(), signature.begin());
        saved.resize(saved.size() - GM_GROUP_SIGNATURE_BYTES);
        group = SignedGroup::read(std::move(saved), signature);
        step(group != nullptr, "the group of the last run is good");
    }
    const bool joining = group == nullptr;
    if (!joining) {
        step((gm_group_hub(&group->config()) == group->place_of(self.key)) == hub, "it has the right hub");
    } else if (hub) {
        group = make_group(1u, 1u, {&self}, false, {}, 0x5au);
    } else if (args["--connect"].empty()) {
        throw std::runtime_error("a computer without a group has to connect");
    }
    const uint32_t term = joining ? 1u : group->config().term;
    const uint32_t revision = joining ? 1u : group->config().revision;
    const GroupId id = group ? id_of(*group) : GroupId{};

    std::vector<Computer> extras;
    std::vector<const Computer *> all{&self, &peer};
    if (hub) {
        for (int index = 0; index < 60; ++index) {
            extras.emplace_back("computer " + std::to_string(index));
        }
        for (const Computer &extra : extras) {
            all.push_back(&extra);
        }
    }
    const auto big = [&](uint32_t added, std::vector<gm_group_route> routes) {
        return make_group(term, revision + added, all, true, std::move(routes), 0u, &id);
    };
    End end(self, peer, probe_socket(args["--listen"], args["--connect"]), !args["--connect"].empty(), group, [&](MemberChannelConfig &config, GroupHolder &groups) {
        config.udp_port = 51848u;
        if (hub && joining) {
            config.admit = [&](const MemberKey &key) { return key == peer.key && groups.offer(big(1u, {})) == GM_OK; };
        }
    });
    end.first_device = hub ? 11u : 21u;
    end.refuse_sound = true;
    const auto until = Clock::now() + 30s;
    const auto by_then = [&](const std::function<bool()> &condition) {
        return eventually([&] { return end.over || condition(); }, std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now())) && condition();
    };
    const auto have = [&](uint32_t in_term, uint32_t in_revision) {
        return by_then([&] { return end.in_step && revision_of(end) == in_term * 100u + in_revision; });
    };
    // Again if a new configuration is just on its way.
    const auto ask_in_step = [&](const gm_member_message &message) {
        gm_member_message answer = end.ask(message);
        while (answer.form == GM_MEMBER_ERROR && std::strcmp(answer.error_code, "STATE_CONFLICT") == 0 && !end.over && Clock::now() < until) {
            std::this_thread::sleep_for(100ms);
            answer = end.ask(message);
        }
        return answer;
    };
    const auto save = [&] {
        const SignedGroup::Ptr last = end.groups.current();
        std::vector<uint8_t> bytes = last->bytes();
        bytes.insert(bytes.end(), last->signature().begin(), last->signature().end());
        write_file(folder / "group", bytes);
    };
    try {
        step(by_then([&] { return end.is_ready.load(); }), "0 the session is ready");
        if (hub && !joining) {
            step(end.groups.offer(big(1u, {})) == GM_OK, "1 this hub signs the next revision");
        }
        // The hub may already be a step further when the member looks.
        step(hub ? have(term, revision + 1u) : by_then([&] { return revision_of(end) > term * 100u + revision; }), "1 both have revision " + std::to_string(revision + 1u) + " with 62 members");
        uint64_t next = hub ? 21u : 11u;
        gm_member_message ask = member_message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST);
        for (int page = 0; page < 2; ++page) {
            const gm_member_message answer = ask_in_step(ask);
            bool right = answer.form == GM_MEMBER_RESULT && (answer.more != 0u) == (page == 0) && answer.device_count == (page == 0 ? 8u : 1u);
            for (uint32_t index = 0u; right && index < answer.device_count; ++index) {
                right = answer.devices[index].id == next++;
            }
            step(right, "2 the other end's devices, part " + std::to_string(page + 1));
            ask.after = next - 1u;
        }
        if (hub) {
            step(end.groups.offer(big(2u, {{GM_GROUP_SOUND, 0u, 1u, 11u, 22u}})) == GM_OK, "3 this hub signs a route");
        }
        const auto routed = [&] { return revision_of(end) >= term * 100u + revision + 2u; };
        step(hub ? have(term, revision + 2u) : by_then(routed), "3 both have the route");
        if (hub) {
            const gm_member_message answer = ask_in_step(sound_from(11u, 22u));
            step(answer.form == GM_MEMBER_ERROR && std::strcmp(answer.error_code, "DEVICE_UNAVAILABLE") == 0 && answer.retryable == 1u,
                 "4 the member refuses the stream");
        } else {
            step(by_then([&] { return end.refused.load(); }), "4 this member refuses the stream");
            const GroupId same = id_of(*end.groups.current());
            step(end.groups.offer(make_group(term + 1u, 1u, {&self, &peer}, false, {}, 0u, &same)) == GM_OK, "5 this member takes over");
        }
        step(have(term + 1u, 1u), "5 both have term " + std::to_string(term + 1u));
        save();
        if (hub) {
            std::this_thread::sleep_for(5s);
            step(!end.over, "6 the session lasts");
            end.with([](MemberChannel &channel) { channel.close("probe done"); });
        }
        step(by_then([&] { return end.over.load(); }) && end.error.empty() && end.reason == "probe done", "6 it closes with the right reason");
    } catch (const std::exception &) {
        if (!end.error.empty()) {
            say("the session ended: " + end.error);
        }
        throw;
    }
}

}

int main(int argc, char **argv) {
    // A fault must end the test with a message, not wait for somebody to close a window.
    _set_abort_behavior(0u, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
    const std::map<std::string, void (*)()> tests{{"group", test_group},       {"connect", test_connect}, {"update", test_update},
                                                  {"takeover", test_takeover}, {"join", test_join},       {"refused", test_refused},
                                                  {"conflict", test_conflict}, {"silence", test_silence}, {"removed", test_removed},
                                                  {"audio", test_audio},       {"audio_changes", test_audio_changes}, {"audio_path", test_audio_path},
                                                  {"network_meet", test_network_meet}, {"network_restart", test_network_restart},
                                                  {"network_change", test_network_change}, {"network_join", test_network_join},
                                                  {"devices", test_devices}, {"clipboard", test_clipboard},
                                                  {"clipboard_changes", test_clipboard_changes}, {"attach", test_attach},
                                                  {"network_late_answer", test_network_late_answer},
                                                  {"camera", test_camera}, {"camera_changes", test_camera_changes},
                                                  {"input", test_input}, {"input_changes", test_input_changes},
                                                  {"starting_routes", test_starting_routes}, {"membership", test_membership},
                                                  {"approvals", test_approvals},
                                                  {"stops", test_stops},
                                                  {"move_hub", test_move_hub}};
    try {
        if (argc > 1 && std::string(argv[1]) == "probe") {
            std::map<std::string, std::string> args;
            for (int index = 2; index < argc; ++index) {
                const std::string name = argv[index];
                args[name] = name == "--new" || index + 1 == argc ? "" : argv[++index];
            }
            probe(args);
            return failures == 0 ? 0 : 1;
        }
        check(argc < 2 || tests.count(argv[1]) != 0u, "there is such a test");
        for (const auto &[name, test] : tests) {
            if (argc < 2 || name == argv[1]) {
                test();
            }
        }
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        ++failures;
    }
    std::cout << (failures == 0 ? "member tests passed\n" : "member tests failed\n");
    return failures == 0 ? 0 : 1;
}
