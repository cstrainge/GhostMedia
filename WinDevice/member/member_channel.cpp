#include "member_channel.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr std::chrono::milliseconds kFetchAgain{1'000};

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

// Only what this computer saw. Why the other one is gone cannot be known here.
std::string connection_failure(gm_status status) {
    return status == GM_INTERNAL ? gm_runtime_last_error() : gm_status_string(status);
}

bool needs_step(uint32_t kind) {
    return kind == GM_MEMBER_STREAM_OPEN || kind == GM_MEMBER_STREAM_START || kind == GM_MEMBER_DEVICE_LIST;
}

bool newer(const gm_member_group &one, const gm_member_group &other) {
    return std::tie(one.term, one.revision) > std::tie(other.term, other.revision);
}

std::string describe(uint32_t problem) {
    switch (problem) {
    case GM_SESSION_TOO_MANY_REQUESTS: return "the other computer sent too many requests";
    case GM_SESSION_NOT_A_MEMBER: return "the other computer is not in this group";
    case GM_SESSION_OTHER_GROUP: return "the other computer belongs to another group";
    case GM_SESSION_TWO_VERSIONS: return "the two computers have different configurations with the same number";
    default: return "the other computer broke the rules of the session";
    }
}

}

gm_member_message member_message(uint32_t form, uint32_t kind) {
    gm_member_message message{};
    message.struct_size = sizeof(message);
    message.abi_version = GM_ABI_VERSION;
    message.form = form;
    message.kind = kind;
    return message;
}

MemberChannel::MemberChannel(gm_runtime_tls_session *tls, MemberChannelConfig config, GroupHolder &groups, MemberHandler &handler)
    : tls_(tls), config_(std::move(config)), groups_(groups), handler_(handler), group_(groups.current()), input_(config_.received) {
    session_.struct_size = sizeof(session_);
    require(gm_session_init(config_.opener ? 1u : 0u, {config_.own_key.data(), config_.own_key.size()},
                            {config_.peer_key.data(), config_.peer_key.size()}, group_ ? &group_->version() : nullptr, &session_),
            "starting a session");
    if (!config_.opener) {
        require(gm_runtime_random_bytes({session_id_.data(), session_id_.size()}), "making a session ID");
        return;
    }
    gm_member_message hello = member_message(GM_MEMBER_REQUEST, GM_MEMBER_SESSION_HELLO);
    std::copy(config_.boot_id.begin(), config_.boot_id.end(), hello.boot_id);
    hello.udp_port = config_.udp_port;
    if (group_) {
        hello.has_group = 1u;
        hello.group = group_->version();
    }
    request(hello, [this](const gm_member_message &answer) {
        if (answer.form != GM_MEMBER_RESULT) {
            return; // The session is closed.
        }
        std::copy(std::begin(answer.boot_id), std::end(answer.boot_id), peer_boot_id_.begin());
        std::copy(std::begin(answer.session_id), std::end(answer.session_id), session_id_.begin());
        peer_udp_port_ = static_cast<uint16_t>(answer.udp_port);
        gm_member_message bind = member_message(GM_MEMBER_REQUEST, GM_MEMBER_TRANSPORT_BIND);
        std::copy(session_id_.begin(), session_id_.end(), bind.session_id);
        bind.udp_port = config_.udp_port;
        request(bind, [this](const gm_member_message &bound) {
            if (bound.form == GM_MEMBER_RESULT) {
                peer_udp_port_ = static_cast<uint16_t>(bound.udp_port);
                ready_ = true;
                handler_.ready();
            }
        });
    });
}

void MemberChannel::log(const std::string &line) const {
    if (config_.log) {
        config_.log(line);
    }
}

void MemberChannel::fail(const std::string &why) {
    session_.phase = GM_SESSION_CLOSED;
    end_reason_ = why;
    throw std::runtime_error(why);
}

bool MemberChannel::work(std::chrono::milliseconds wait) {
    if (ended_) {
        return false;
    }
    follow_group();
    fetch_group();
    keep_alive();
    send_queued();
    // The first look may wait. Whatever else has arrived is then taken at once.
    for (bool arrived = !ended_ && receive(wait); arrived && !ended_;) {
        send_queued();
        arrived = !ended_ && receive(std::chrono::milliseconds(0));
    }
    check_deadlines();
    return !ended_;
}

void MemberChannel::check_deadlines() {
    const auto now = Clock::now();
    if (ended_) {
        return;
    }
    if (!ready_ && now - began_ > config_.hello_deadline) {
        fail("the other computer did not finish the hello in time");
    }
    if (now - last_heard_ > config_.silence) {
        fail("heard nothing from the other computer for " + std::to_string(config_.silence.count()) + " ms");
    }
    // A computer that joins is behind until it has its first configuration.
    if (closing_ || !ready_ || !session_.peer.has_group || (session_.own.has_group && !newer(session_.peer.group, session_.own.group))) {
        behind_since_.reset();
    } else if (!behind_since_) {
        behind_since_ = now;
    } else if (now - *behind_since_ > config_.group_deadline) {
        behind_since_.reset();
        log("the newer configuration did not arrive in time");
        close("group_invalid");
    }
}

void MemberChannel::keep_alive() {
    const auto now = Clock::now();
    if (!config_.opener || !ready_ || closing_ || now < next_ping_) {
        return;
    }
    next_ping_ = now + config_.ping_interval;
    gm_member_message ping = member_message(GM_MEMBER_REQUEST, GM_MEMBER_PING);
    const std::string token = "ping-" + std::to_string(++pings_);
    set_text(ping.token, token);
    request(ping, [this, token](const gm_member_message &answer) {
        if (answer.form == GM_MEMBER_RESULT && token != answer.token) {
            fail("the other computer answered a ping with the wrong token");
        }
    });
}

void MemberChannel::request(gm_member_message message, Answer answer) {
    message.form = GM_MEMBER_REQUEST;
    // A ping must not wait behind a stream that takes long to open.
    if (message.kind == GM_MEMBER_PING) {
        queue_.push_front({message, std::move(answer)});
    } else {
        queue_.push_back({message, std::move(answer)});
    }
}

void MemberChannel::send_queued() {
    while (!queue_.empty() && !ended_ && session_.phase != GM_SESSION_CLOSED) {
        Queued &next = queue_.front();
        const bool overtakes = next.message.kind == GM_MEMBER_PING || next.message.kind == GM_MEMBER_SESSION_CLOSE;
        const bool busy = std::any_of(waiting_.begin(), waiting_.end(), [](const Queued &q) { return q.message.kind != GM_MEMBER_PING; });
        if (waiting_.size() == GM_SESSION_MAX_WAITING || (busy && !overtakes)) {
            return;
        }
        const gm_status status = gm_session_send(&session_, rules(), now_ns(), &next.message);
        if (status == GM_LIMIT_EXCEEDED && next.message.kind != GM_MEMBER_STREAM_OPEN) {
            return; // Too soon.
        }
        Queued taken = std::move(next);
        queue_.pop_front();
        if (status == GM_OK) {
            waiting_.push_back(taken);
            send(waiting_.back().message);
            continue;
        }
        if (status == GM_BAD_ARGUMENT) {
            fail("this computer made a request that does not exist");
        }
        if (taken.answer) {
            gm_member_message refusal = member_message(GM_MEMBER_ERROR, 0u);
            const bool later = status == GM_LIMIT_EXCEEDED || (status == GM_STATE_CONFLICT && needs_step(taken.message.kind) && !in_step());
            set_text(refusal.error_code, status == GM_UNAUTHORIZED ? "FORBIDDEN" : status == GM_LIMIT_EXCEEDED ? "LIMIT_EXCEEDED" : "STATE_CONFLICT");
            refusal.retryable = later ? 1u : 0u;
            taken.answer(refusal);
        }
    }
}

void MemberChannel::send(const gm_member_message &message) {
    std::vector<uint8_t> json(GM_MEMBER_MESSAGE_MAX_BYTES);
    size_t size = 0u;
    require(gm_member_encode(&message, {json.data(), json.size()}, &size), "writing a control message");
    std::vector<uint8_t> frame(GM_CONTROL_FRAME_HEADER_BYTES + size);
    size_t written = 0u;
    require(gm_control_encode_frame({json.data(), size}, {frame.data(), frame.size()}, &written), "framing a control message");
    const gm_status sent = gm_runtime_tls_send_all(tls_, {frame.data(), written});
    if (sent != GM_OK) {
        fail("the connection ended: " + connection_failure(sent));
    }
}

bool MemberChannel::receive(std::chrono::milliseconds wait) {
    size_t wanted = GM_CONTROL_FRAME_HEADER_BYTES;
    if (input_.size() >= wanted) {
        gm_control_frame_info info{};
        info.struct_size = sizeof(info);
        const gm_status status = gm_control_peek_frame({input_.data(), input_.size()}, &info);
        if (status != GM_OK && status != GM_NEED_MORE_DATA) {
            fail("received an invalid control frame");
        }
        wanted = info.frame_size;
    }
    const size_t before = input_.size();
    input_.resize(wanted);
    size_t count = 0u;
    const gm_status status = gm_runtime_tls_receive_within(tls_, static_cast<uint32_t>(wait.count()), {input_.data() + before, wanted - before}, &count);
    input_.resize(before + count);
    if (status != GM_OK) {
        if (closing_) {
            ended_ = true; // The other end may close the connection instead of answering.
            return false;
        }
        // The TLS layer reports a proper goodbye as GM_STATE_CONFLICT.
        fail(status == GM_STATE_CONFLICT ? "the other computer closed the connection" : "the connection ended: " + connection_failure(status));
    }
    if (count == 0u) {
        return false;
    }
    last_heard_ = Clock::now();
    if (input_.size() == wanted && wanted > GM_CONTROL_FRAME_HEADER_BYTES) {
        const std::vector<uint8_t> json(input_.begin() + GM_CONTROL_FRAME_HEADER_BYTES, input_.end());
        input_.clear();
        received(json);
    }
    return true;
}

void MemberChannel::received(const std::vector<uint8_t> &json) {
    const gm_bytes text{json.data(), json.size()};
    uint32_t form = 0u;
    uint32_t id = 0u;
    gm_member_message message = member_message(0u, 0u);
    gm_status status = gm_member_peek(text, &form, &id);
    if (status == GM_OK) {
        status = gm_member_decode(text, form == GM_MEMBER_RESULT ? gm_session_answered(&session_, id) : 0u, &message);
    }
    if (status != GM_OK) {
        fail(std::string("received an invalid control message: ") + gm_status_string(status));
    }
    gm_member_message refusal = member_message(0u, 0u);
    switch (gm_session_receive(&session_, rules(), now_ns(), &message, &refusal)) {
    case GM_SESSION_REFUSE: send(refusal); return;
    case GM_SESSION_CLOSE:
        if (session_.problem != GM_SESSION_FINE) {
            fail(describe(session_.problem));
        }
        ended_ = true; // The answer to our own session.close.
        return;
    case GM_SESSION_IGNORE:
    case GM_SESSION_ACT: break;
    default: fail("the session gave no answer");
    }
    if (message.form == GM_MEMBER_RESULT || message.form == GM_MEMBER_ERROR) {
        const Queued asked = std::move(waiting_.front());
        waiting_.pop_front();
        if (asked.answer) {
            asked.answer(message);
        }
    } else if (message.form == GM_MEMBER_EVENT) {
        if (message.kind == GM_MEMBER_EVENT_GROUP_CHANGED) {
            fetch_again_ = {};
            next_term_ = 0u;
        } else {
            handler_.event(message);
        }
    } else {
        own_request(message);
    }
}

void MemberChannel::own_request(const gm_member_message &message) {
    gm_member_message result = member_message(GM_MEMBER_RESULT, message.kind);
    switch (message.kind) {
    case GM_MEMBER_SESSION_HELLO:
        if (message.has_group == 0u && (!config_.admit || !config_.admit(config_.peer_key))) {
            refuse("FORBIDDEN", false);
            fail("a computer that nobody has approved wants to join");
        }
        follow_group(); // It may have just been added.
        std::copy(std::begin(message.boot_id), std::end(message.boot_id), peer_boot_id_.begin());
        peer_udp_port_ = static_cast<uint16_t>(message.udp_port);
        std::copy(config_.boot_id.begin(), config_.boot_id.end(), result.boot_id);
        std::copy(session_id_.begin(), session_id_.end(), result.session_id);
        result.udp_port = config_.udp_port;
        result.has_group = 1u;
        result.group = group_->version();
        answer(result);
        if (session_.phase == GM_SESSION_CLOSED) {
            fail(describe(session_.problem));
        }
        return;
    case GM_MEMBER_TRANSPORT_BIND:
        if (!std::equal(session_id_.begin(), session_id_.end(), message.session_id)) {
            refuse("STATE_CONFLICT", false);
            fail("the other computer bound another session");
        }
        peer_udp_port_ = static_cast<uint16_t>(message.udp_port);
        result.udp_port = config_.udp_port;
        answer(result);
        ready_ = true;
        handler_.ready();
        return;
    case GM_MEMBER_GROUP_READ: answer_group_read(message); return;
    case GM_MEMBER_PING:
        set_text(result.token, message.token);
        result.monotonic_ns = now_ns();
        answer(result);
        return;
    case GM_MEMBER_SESSION_CLOSE:
        end_reason_ = message.reason;
        answer(result);
        ended_ = true;
        return;
    default: handler_.request(message); return;
    }
}

void MemberChannel::drop_answers() {
    for (std::deque<Queued> *const list : {&queue_, &waiting_}) {
        for (Queued &each : *list) {
            each.answer = nullptr;
        }
    }
}

void MemberChannel::answer(gm_member_message result, const std::function<void(uint32_t)> &prepare) {
    if (ended_ || session_.phase == GM_SESSION_CLOSED) {
        return;
    }
    const gm_status status = gm_session_send(&session_, rules(), now_ns(), &result);
    if (status == GM_UNAUTHORIZED) {
        // The route or the stream went away while the handler was busy.
        refuse(result.kind == GM_MEMBER_STREAM_OPEN ? "FORBIDDEN" : "NOT_FOUND", false);
        return;
    }
    require(status, "answering a request");
    if (prepare) {
        prepare(result.stream_id);
    }
    send(result);
}

void MemberChannel::refuse(const std::string &code, bool retryable, const std::string &text) {
    if (ended_ || session_.phase == GM_SESSION_CLOSED) {
        return;
    }
    gm_member_message error = member_message(GM_MEMBER_ERROR, 0u);
    set_text(error.error_code, code);
    set_text(error.error_text, text);
    error.retryable = retryable ? 1u : 0u;
    require(gm_session_send(&session_, rules(), now_ns(), &error), "refusing a request");
    send(error);
}

void MemberChannel::tell(gm_member_message event) {
    event.form = GM_MEMBER_EVENT;
    if (!ended_ && gm_session_send(&session_, rules(), now_ns(), &event) == GM_OK) {
        send(event);
    }
}

void MemberChannel::close(const std::string &reason) {
    if (ended_ || closing_) {
        return;
    }
    closing_ = true;
    if (end_reason_.empty()) {
        end_reason_ = reason;
    }
    queue_.clear();
    gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_SESSION_CLOSE);
    set_text(message.reason, reason);
    if (gm_session_send(&session_, rules(), now_ns(), &message) != GM_OK) {
        ended_ = true;
        return;
    }
    waiting_.push_back({message, {}});
    send(message);
}

// The configuration.

void MemberChannel::follow_group() {
    const SignedGroup::Ptr current = groups_.current();
    if (current && current != group_) {
        apply(current);
    }
}

void MemberChannel::apply(const SignedGroup::Ptr &next) {
    const bool greeted = session_.phase != GM_SESSION_HELLO;
    if (greeted && !closing_) {
        // The other end should hear why, and nothing can be sent once the rules have ended the session.
        if (next->place_of(config_.own_key) == GM_GROUP_NOBODY) {
            close("group_not_a_member");
        } else if (next->place_of(config_.peer_key) == GM_GROUP_NOBODY) {
            close("removed");
        }
    }
    std::array<gm_session_stream, GM_SESSION_MAX_STREAMS> streams{};
    uint32_t count = 0u;
    const gm_status status = gm_session_apply_group(&session_, &next->config(), &next->version(), streams.data(), &count);
    group_ = next;
    next_term_ = 0u;
    const std::vector<gm_session_stream> ended(streams.begin(), streams.begin() + count);
    if (!ended.empty()) {
        handler_.ended(ended);
    }
    if (status == GM_UNAUTHORIZED) {
        ended_ = true;
        return;
    }
    if (status != GM_OK) {
        fail(describe(session_.problem));
    }
    if (!greeted || closing_) {
        return;
    }
    send_changed();
    for (const gm_session_stream &stream : ended) {
        gm_member_message message = member_message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_CLOSE);
        message.stream_id = stream.id;
        if (stream.ours != 0u) {
            request(message);
        } else {
            message.kind = GM_MEMBER_EVENT_STREAM_STOPPED;
            set_text(message.reason, "no_route");
            tell(message);
        }
    }
    handler_.group_changed();
}

void MemberChannel::send_changed() {
    gm_member_message changed = member_message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_GROUP_CHANGED);
    changed.group = group_->version();
    tell(changed);
}

void MemberChannel::answer_group_read(const gm_member_message &message) {
    const SignedGroup::Ptr found = groups_.find(message.group.term, message.group.revision);
    if (!found || message.offset >= found->bytes().size()) {
        refuse("NOT_FOUND", false);
        return;
    }
    gm_member_message result = member_message(GM_MEMBER_RESULT, GM_MEMBER_GROUP_READ);
    const std::vector<uint8_t> &bytes = found->bytes();
    result.group.revision = found->config().revision;
    result.size = static_cast<uint32_t>(bytes.size());
    result.block_size = std::min<uint32_t>(GM_MEMBER_BLOCK_BYTES, result.size - message.offset);
    std::memcpy(result.block, bytes.data() + message.offset, result.block_size);
    std::copy(found->signature().begin(), found->signature().end(), result.signature);
    answer(result);
}

// Asks for the next piece of what the other end has and this one lacks: first the last
// configuration of each term from ours on, so that every takeover can be checked.
void MemberChannel::fetch_group() {
    if (!ready_ || closing_ || fetch_ || Clock::now() < fetch_again_ || session_.peer.has_group == 0u) {
        return;
    }
    const gm_member_group &theirs = session_.peer.group;
    if (group_ && !newer(theirs, group_->version())) {
        return;
    }
    const uint32_t term = group_ ? std::max(next_term_, group_->config().term) : theirs.term;
    fetch_.emplace();
    fetch_->reader.struct_size = sizeof(fetch_->reader);
    fetch_->reader.term = std::min(term, theirs.term);
    fetch_->reader.revision = term >= theirs.term ? theirs.revision : 0u;
    fetch_->bytes.resize(GM_MEMBER_GROUP_MAX_BYTES);
    gm_member_message ask = member_message(GM_MEMBER_REQUEST, GM_MEMBER_GROUP_READ);
    ask.group.term = fetch_->reader.term;
    ask.group.revision = fetch_->reader.revision;
    request(ask, [this](const gm_member_message &answer) { take_block(answer); });
}

void MemberChannel::take_block(const gm_member_message &answer) {
    if (!fetch_ || closing_) {
        return;
    }
    gm_group_reader &reader = fetch_->reader;
    if (answer.form == GM_MEMBER_ERROR) {
        // An earlier term may be gone there. The last one may just have been replaced.
        if (reader.term < session_.peer.group.term) {
            next_term_ = reader.term + 1u;
        } else {
            fetch_again_ = Clock::now() + kFetchAgain;
        }
        fetch_.reset();
        return;
    }
    if (gm_group_reader_take(&reader, &answer, {fetch_->bytes.data(), fetch_->bytes.size()}) != GM_OK) {
        fetch_.reset();
        close("group_invalid");
        return;
    }
    if (reader.received < reader.size) {
        gm_member_message ask = member_message(GM_MEMBER_REQUEST, GM_MEMBER_GROUP_READ);
        ask.group.term = reader.term;
        ask.group.revision = reader.revision;
        ask.offset = reader.received;
        request(ask, [this](const gm_member_message &next) { take_block(next); });
        return;
    }
    fetch_->bytes.resize(reader.size);
    GroupSignature signature{};
    std::copy(std::begin(reader.signature), std::end(reader.signature), signature.begin());
    const uint32_t term = reader.term;
    SignedGroup::Ptr next = SignedGroup::read(std::move(fetch_->bytes), signature);
    fetch_.reset();
    if (!next || next->config().term != term) {
        close("group_invalid");
        return;
    }
    take_group(std::move(next));
}

void MemberChannel::take_group(SignedGroup::Ptr next) {
    const bool last = next->config().term >= session_.peer.group.term;
    const gm_status status = groups_.current() ? groups_.offer(next) : groups_.join(next, config_.peer_key);
    if (status == GM_UNAUTHORIZED && last) {
        log("the other computer has a configuration from a hub that this one does not know");
        close("group_unknown_hub");
        return;
    }
    follow_group();
    // After apply(), which starts again from the new term.
    next_term_ = last ? 0u : next->config().term + 1u;
}

}
