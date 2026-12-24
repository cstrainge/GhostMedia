// Two members talk over loopback TLS, each on its own thread.

#include "member_channel.h"

#include <algorithm>
#include <atomic>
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

// One end of a session, on a thread of its own. Its handler accepts every stream.
class End final : public MemberHandler {
public:
    End(const Computer &self, const Computer &peer, gm_runtime_tcp_socket *socket, bool opener, SignedGroup::Ptr group,
        std::function<void(MemberChannelConfig &, GroupHolder &)> adjust)
        : groups(std::move(group)), self_(self), peer_(peer), socket_(socket) {
        config_.opener = opener;
        config_.own_key = self.key;
        config_.peer_key = peer.key;
        config_.boot_id.fill(opener ? 1u : 2u);
        config_.udp_port = opener ? 1001u : 1002u;
        config_.log = [this](const std::string &line) { std::cout << self_.name + ": " + line + "\n"; };
        if (adjust) {
            adjust(config_, groups);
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
        gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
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
    void event(const gm_member_message &message) override {
        if (message.kind == GM_MEMBER_EVENT_STREAM_STOPPED) {
            ++stopped;
        }
    }
    void ended(const std::vector<gm_session_stream> &streams) override { streams_ended += static_cast<int>(streams.size()); }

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
            while (!stop && channel->work(2ms)) {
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

struct Pair {
    std::unique_ptr<End> opener, acceptor;

    Pair(const Computer &from, const Computer &to, SignedGroup::Ptr from_group, SignedGroup::Ptr to_group, Adjust adjust_from = {}, Adjust adjust_to = {}) {
        gm_runtime_tcp_socket *listener = nullptr, *client = nullptr, *server = nullptr;
        uint16_t port = 0u;
        require(gm_runtime_tcp_listen_ipv4(0u, 5000u, &listener), "listen");
        const std::unique_ptr<gm_runtime_tcp_socket, Destroy> owned(listener);
        require(gm_runtime_tcp_local_port(listener, &port), "port");
        require(gm_runtime_tcp_connect("127.0.0.1", port, 5000u, &client), "connect");
        require(gm_runtime_tcp_accept(listener, 5000u, &server), "accept");
        acceptor = std::make_unique<End>(to, from, server, false, std::move(to_group), std::move(adjust_to));
        opener = std::make_unique<End>(from, to, client, true, std::move(from_group), std::move(adjust_from));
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
    Pair pair(a, b, group, group, impatient);
    check(pair.ready(), "ready");
    pair.acceptor->with([](MemberChannel &) { std::this_thread::sleep_for(1200ms); });
    check(eventually([&] { return pair.opener->over.load(); }) && pair.opener->error.find("quiet") != std::string::npos, "a silent end is noticed");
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

// The probe runs one session with a program on another computer, with a key and a group made
// only for this. The Mac has the same one, and the steps are the same in both.
//   probe --identity FOLDER                          prints this end's public key
//   probe --identity FOLDER --peer KEY --role hub|member --listen PORT|--connect HOST:PORT [--new]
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
                                                  {"conflict", test_conflict}, {"silence", test_silence}, {"removed", test_removed}};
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
