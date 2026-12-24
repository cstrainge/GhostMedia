#include "attached_streams.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr auto kAttachWait = std::chrono::seconds(6); // A little longer than the token lasts.

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

bool is_attached(uint32_t kind) { return kind == GM_GROUP_CAMERA || kind == GM_GROUP_INPUT || kind == GM_GROUP_CLIPBOARD; }

std::string name(uint32_t kind) { return kind == GM_GROUP_CAMERA ? "camera" : kind == GM_GROUP_INPUT ? "input" : "clipboard"; }

AttachToken token_of(const gm_member_message &message) {
    AttachToken token{};
    std::copy(std::begin(message.attach_token), std::end(message.attach_token), token.begin());
    return token;
}

void put_token(gm_member_message &message, const AttachToken &token) {
    message.has_token = 1u;
    std::copy(token.begin(), token.end(), message.attach_token);
}

}

// One connection, on its own thread. It begins only when the one before it is over.
class AttachedStreams::Run {
public:
    struct Dial { // Empty for a connection that is there already.
        AttachMessage message;
        std::string host;
        uint16_t port = 0u;
        const gm_runtime_identity *identity = nullptr;
        std::array<uint8_t, GM_SPKI_DIGEST_BYTES> digest{};
    };

    Run(std::unique_ptr<Run> before, AttachedJob job, AttachedSocket socket, std::optional<Dial> dial, uint32_t silence_ms)
        : before_(std::move(before)), job_(std::move(job)), socket_(std::move(socket)), dial_(std::move(dial)), silence_ms_(silence_ms) {
        if (before_) {
            before_->cancel();
        }
        thread_ = std::thread([this] { work(); });
    }
    ~Run() {
        cancel();
        thread_.join();
    }
    void cancel() {
        cancelled_ = true;
        wake_.signal();
    }
    bool finished() const { return finished_; }
    const std::string &problem() const { return problem_; } // Once finished.

private:
    void work() {
        try {
            before_.reset();
            if (!cancelled_) {
                if (dial_) {
                    connect();
                }
                gm_runtime_tcp_socket *const tcp = socket_.tcp.get();
                require(gm_runtime_tcp_set_timeout(tcp, silence_ms_), "setting a time limit");
                if (job_.send_buffer != 0u) {
                    require(gm_runtime_tcp_set_low_latency(tcp, job_.send_buffer), "low latency");
                }
                job_.run(socket_.tls.get(), wake_, cancelled_);
            }
        } catch (const std::exception &error) {
            problem_ = error.what();
        }
        socket_.tls.reset(); // The other end sees at once that it is over.
        socket_.tcp.reset();
        finished_ = true;
    }

    void connect() {
        gm_runtime_tcp_socket *tcp = nullptr;
        require(gm_runtime_tcp_connect(dial_->host.c_str(), dial_->port, silence_ms_, &tcp), "connect");
        socket_.tcp.reset(tcp);
        require(gm_runtime_tcp_set_timeout(tcp, silence_ms_), "setting a time limit");
        gm_runtime_tls_session *tls = nullptr;
        require(gm_runtime_tls_client_create_any(tcp, dial_->identity, {dial_->digest.data(), dial_->digest.size()}, &tls), "TLS setup");
        socket_.tls.reset(tls);
        require(gm_runtime_tls_handshake(tls), "TLS handshake");
        const auto bytes = encode_attach(dial_->message);
        require(gm_runtime_tls_send_all(tls, {bytes.data(), bytes.size()}), "attach");
    }

    std::unique_ptr<Run> before_;
    const AttachedJob job_;
    AttachedSocket socket_;
    const std::optional<Dial> dial_;
    const uint32_t silence_ms_;
    Wake wake_;
    std::atomic<bool> cancelled_{false};
    std::string problem_;
    std::atomic<bool> finished_{false};
    std::thread thread_;
};

AttachedStreams::AttachedStreams(MemberChannel &channel, AttachedStreamsConfig config) : channel_(channel), config_(std::move(config)) {}

AttachedStreams::~AttachedStreams() {
    for (Stream &stream : streams_) {
        end_run(stream);
    }
    retired_.clear(); // All were cancelled before the first is waited for.
}

void AttachedStreams::log(const std::string &line) const {
    if (config_.log) {
        config_.log(line);
    }
}

void AttachedStreams::log_problem(Wanted &wanted, const std::string &problem) {
    if (std::exchange(wanted.problem, problem) != problem) {
        log(name(wanted.route.kind) + ": " + problem);
    }
}

AttachedStreams::Wanted *AttachedStreams::find_wanted(const AttachedRoute &route) {
    const auto found = std::find_if(wanted_.begin(), wanted_.end(), [&](const Wanted &each) { return each.route == route; });
    return found == wanted_.end() ? nullptr : &*found;
}

AttachedStreams::Stream *AttachedStreams::find(uint32_t id) {
    const auto found = std::find_if(streams_.begin(), streams_.end(), [&](const Stream &each) { return each.id == id; });
    return id == 0u || found == streams_.end() ? nullptr : &*found;
}

void AttachedStreams::want(const AttachedRoute &route, AttachedJob job, const gm_video_profile &video) {
    stop(route);
    Wanted wanted;
    wanted.route = route;
    wanted.job = std::move(job);
    wanted.video = video;
    wanted_.push_back(std::move(wanted));
}

void AttachedStreams::stop(const AttachedRoute &route) {
    if (const Wanted *wanted = find_wanted(route)) {
        const uint32_t stream = wanted->stream;
        std::erase_if(wanted_, [&](const Wanted &each) { return each.route == route; });
        if (stream != 0u) {
            remove(stream);
            close(stream);
        }
    }
}

void AttachedStreams::request_keyframe(const AttachedRoute &route) {
    const Wanted *const wanted = find_wanted(route);
    const Stream *const stream = wanted == nullptr ? nullptr : find(wanted->stream);
    if (stream != nullptr && stream->run && !stream->run->finished()) {
        gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_CAMERA_KEYFRAME);
        message.stream_id = stream->id;
        channel_.request(message);
    }
}

void AttachedStreams::withdraw(uint32_t kind, const std::string &reason) {
    for (Stream &stream : streams_) {
        const bool ours = std::any_of(wanted_.begin(), wanted_.end(), [&](const Wanted &each) { return each.stream == stream.id; });
        const gm_session_stream *const known = channel_.stream(stream.id);
        if (stream.route.kind != kind || ours || known == nullptr || known->started == 0u) {
            continue;
        }
        end_run(stream);
        gm_member_message stopped = member_message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_STREAM_STOPPED);
        stopped.stream_id = stream.id;
        set_text(stopped.reason, reason);
        channel_.tell(stopped);
    }
}

void AttachedStreams::close(uint32_t id) {
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_CLOSE);
    message.stream_id = id;
    channel_.request(message);
}

void AttachedStreams::end_run(Stream &stream) {
    config_.points->forget(channel_.session_id(), stream.id);
    {
        const std::lock_guard lock(inbox_->mutex);
        std::erase_if(inbox_->arrived, [&](const Arrived &each) { return each.stream == stream.id; });
    }
    if (stream.run) {
        stream.run->cancel();
        retired_.push_back(std::move(stream.run));
    }
}

void AttachedStreams::remove(uint32_t id) {
    if (Stream *const stream = find(id)) {
        end_run(*stream);
        std::erase_if(streams_, [&](const Stream &each) { return each.id == id; });
    }
    for (Wanted &wanted : wanted_) {
        if (wanted.stream == id) {
            wanted.stream = 0u;
            wanted.attach_until = {};
            wanted.next = Clock::now() + config_.again;
        }
    }
}

AttachToken AttachedStreams::expect(uint32_t stream) {
    return config_.points->expect(config_.peer, find(stream)->route.kind, channel_.session_id(), stream, [inbox = inbox_, stream](AttachedSocket socket) {
        const std::lock_guard lock(inbox->mutex);
        inbox->arrived.push_back({stream, std::move(socket)});
    });
}

void AttachedStreams::launch(Stream &stream, AttachedJob job, AttachedSocket socket, const AttachToken *token) {
    std::optional<Run::Dial> dial;
    if (token != nullptr) {
        dial = Run::Dial{{stream.route.kind, stream.id, channel_.session_id(), *token}, config_.host, config_.port, config_.identity, config_.peer_digest};
    }
    stream.run = std::make_unique<Run>(std::move(stream.run), std::move(job), std::move(socket), std::move(dial),
                                       static_cast<uint32_t>(config_.silence.count()));
}

void AttachedStreams::poll() {
    std::erase_if(retired_, [](const std::unique_ptr<Run> &run) { return run->finished(); });
    if (!channel_.is_ready()) {
        return;
    }
    take_arrivals();
    for (Wanted &wanted : wanted_) {
        drive(wanted);
    }
}

void AttachedStreams::take_arrivals() {
    std::deque<Arrived> arrived;
    {
        const std::lock_guard lock(inbox_->mutex);
        arrived.swap(inbox_->arrived);
    }
    for (Arrived &each : arrived) {
        Stream *const stream = find(each.stream);
        if (stream == nullptr) {
            continue;
        }
        const auto wanted = std::find_if(wanted_.begin(), wanted_.end(), [&](const Wanted &one) { return one.stream == each.stream; });
        std::optional<AttachedJob> job;
        if (wanted != wanted_.end()) {
            job = wanted->job;
            wanted->attach_until = {};
            wanted->problem.clear();
        } else {
            job = config_.job ? config_.job(stream->route) : std::nullopt;
        }
        if (job) {
            launch(*stream, std::move(*job), std::move(each.socket), nullptr);
        }
    }
}

void AttachedStreams::drive(Wanted &wanted) {
    if (wanted.busy || !channel_.in_step()) {
        return;
    }
    const auto now = Clock::now();
    Stream *const stream = find(wanted.stream);
    if (stream == nullptr) {
        if (!wanted.blocked && now >= wanted.next) {
            open(wanted);
        }
        return;
    }
    if (stream->run) {
        if (!stream->run->finished()) {
            return;
        }
        log_problem(wanted, stream->run->problem().empty() ? "its connection ended" : "its connection ended: " + stream->run->problem());
        stream->run.reset();
        wanted.next = now + config_.again;
    }
    if (now >= wanted.attach_until && now >= wanted.next) {
        if (wanted.attach_until != Clock::time_point{}) {
            log_problem(wanted, "the other computer did not connect");
        }
        start(wanted);
    }
}

void AttachedStreams::open(Wanted &wanted) {
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_OPEN);
    message.stream_kind = wanted.route.kind;
    message.from_device = wanted.route.from;
    message.to_device = wanted.route.to;
    message.video = wanted.video;
    wanted.busy = true;
    channel_.request(message, [this, route = wanted.route](const gm_member_message &answer) {
        Wanted *const still = find_wanted(route);
        if (still != nullptr) {
            still->busy = false;
        }
        if (answer.form == GM_MEMBER_ERROR) {
            if (still != nullptr) {
                still->next = Clock::now() + config_.again;
                still->blocked = answer.retryable == 0u;
                log_problem(*still, std::string("refused: ") + answer.error_code);
            }
            return;
        }
        if (still == nullptr || still->stream != 0u) { // Stopped meanwhile.
            close(answer.stream_id);
            return;
        }
        streams_.push_back({answer.stream_id, route, nullptr});
        still->stream = answer.stream_id;
        still->next = {};
    });
}

void AttachedStreams::start(Wanted &wanted) {
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_START);
    message.stream_id = wanted.stream;
    if (!channel_.opener()) {
        put_token(message, expect(wanted.stream));
        wanted.attach_until = Clock::now() + kAttachWait;
    }
    wanted.busy = true;
    channel_.request(message, [this, route = wanted.route, id = wanted.stream](const gm_member_message &answer) {
        Wanted *const still = find_wanted(route);
        if (still == nullptr || still->stream != id) {
            return;
        }
        still->busy = false;
        if (answer.form == GM_MEMBER_ERROR) {
            log_problem(*still, std::string("refused: ") + answer.error_code);
            still->attach_until = {};
            still->next = Clock::now() + config_.again;
            if (answer.retryable == 0u) {
                remove(id);
                close(id);
            }
            return;
        }
        if (channel_.opener()) {
            const AttachToken token = token_of(answer);
            launch(*find(id), still->job, {}, &token);
        }
    });
}

bool AttachedStreams::request(const gm_member_message &message) {
    gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
    if (message.kind == GM_MEMBER_STREAM_OPEN) {
        if (!is_attached(message.stream_kind)) {
            return false;
        }
        const AttachedRoute route{message.stream_kind, message.from_device, message.to_device};
        if (!config_.job || !config_.job(route)) {
            channel_.refuse("DEVICE_UNAVAILABLE", true);
            return true;
        }
        channel_.answer(result, [&](uint32_t id) { streams_.push_back({id, route, nullptr}); });
        return true;
    }
    Stream *const stream = find(message.stream_id);
    if (stream == nullptr) {
        return false;
    }
    if (message.kind == GM_MEMBER_STREAM_START) {
        const std::optional<AttachedJob> job = config_.job ? config_.job(stream->route) : std::nullopt;
        if (!job) {
            channel_.refuse("DEVICE_UNAVAILABLE", true);
            return true;
        }
        if (!channel_.opener()) {
            put_token(result, expect(stream->id));
            channel_.answer(result);
        } else {
            const AttachToken token = token_of(message);
            channel_.answer(result, [&](uint32_t) { launch(*stream, *job, {}, &token); });
        }
    } else if (message.kind == GM_MEMBER_STREAM_STOP) {
        end_run(*stream);
        channel_.answer(result);
    } else if (message.kind == GM_MEMBER_STREAM_CLOSE) {
        remove(message.stream_id);
        channel_.answer(result);
    } else {
        return false;
    }
    return true;
}

bool AttachedStreams::event(const gm_member_message &message) {
    if (message.kind != GM_MEMBER_EVENT_STREAM_STOPPED || find(message.stream_id) == nullptr) {
        return false;
    }
    for (Wanted &wanted : wanted_) {
        if (wanted.stream == message.stream_id) {
            log_problem(wanted, std::string("the other computer stopped it: ") + message.reason);
        }
    }
    remove(message.stream_id);
    close(message.stream_id);
    return true;
}

void AttachedStreams::ended(const std::vector<gm_session_stream> &streams) {
    for (const gm_session_stream &each : streams) {
        if (Stream *const stream = find(each.id)) {
            log(name(stream->route.kind) + " stopped: its route is gone");
            remove(each.id);
        }
    }
}

void AttachedStreams::group_changed() {
    for (Wanted &wanted : wanted_) {
        wanted.blocked = false;
        if (wanted.stream == 0u) {
            wanted.next = {};
        }
    }
}

}
