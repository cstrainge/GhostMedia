#pragma once

#include "signed_group.h"

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// What a session asks of its owner. All calls come from work().
class MemberHandler {
public:
    virtual ~MemberHandler() = default;
    // Both ends know each other, and the UDP ports. Streams may still have to wait for in_step().
    virtual void ready() {}
    // device.list and everything about streams. Each needs one MemberChannel::answer(), in order.
    virtual void request(const gm_member_message &request) = 0;
    // event.device.changed and event.stream.stopped.
    virtual void event(const gm_member_message &) {}
    // A new configuration has ended these streams. The other end is told.
    virtual void ended(const std::vector<gm_session_stream> &) {}
    virtual void group_changed() {}
};

struct MemberChannelConfig {
    bool opener = false;
    MemberKey own_key{};
    MemberKey peer_key{};
    std::array<uint8_t, 16> boot_id{};
    uint16_t udp_port = 0u;
    std::vector<uint8_t> received; // What was read from the connection already.
    // For a hub: the user has just approved this computer. Adds it to the group first.
    std::function<bool(const MemberKey &)> admit;
    std::function<void(const std::string &)> log;

    std::chrono::milliseconds ping_interval{2'000};
    std::chrono::milliseconds silence{6'000};
    std::chrono::milliseconds hello_deadline{2'000};
    std::chrono::milliseconds group_deadline{10'000};
};

// The control connection between two members (docs/14), for either end: hello, liveness, and
// the configuration, which it keeps the same on both ends. The rules are gm_session's.
// One thread owns it. tls must be past its handshake and outlive this.
class MemberChannel {
public:
    using Clock = std::chrono::steady_clock;
    using Answer = std::function<void(const gm_member_message &)>; // The result or the error.

    MemberChannel(gm_runtime_tls_session *tls, MemberChannelConfig config, GroupHolder &groups, MemberHandler &handler);

    // Sends what may be sent and waits up to this long for messages. Returns false once the
    // session has been closed in good order, and throws if it failed.
    bool work(std::chrono::milliseconds wait);

    // Queues a request. If it cannot be made at all, answer gets the error at once.
    void request(gm_member_message request, Answer answer = {});
    // Answers the oldest request that the handler has got. refuse() is for an error.
    // prepare runs just before the answer goes out, with its stream ID, so that what the other
    // end sends next finds everything ready. It does not run if the answer became a refusal.
    void answer(gm_member_message result, const std::function<void(uint32_t)> &prepare = {});
    void refuse(const std::string &code, bool retryable, const std::string &text = {});
    // Tells the other end, if the rules still allow it.
    void tell(gm_member_message event);
    // After this, work() goes on until the other end has answered, or it returns false.
    void close(const std::string &reason = {});
    // Whoever asked is gone. No answer calls anybody any more.
    void drop_answers();

    bool is_ready() const { return ready_; }
    bool in_step() const { return gm_session_in_step(&session_) != 0u; }
    bool opener() const { return config_.opener; }
    const gm_session_stream *stream(uint32_t id) const { return gm_session_find(&session_, id); }
    const SignedGroup::Ptr &group() const { return group_; } // As applied here.
    const std::array<uint8_t, GM_SESSION_ID_BYTES> &session_id() const { return session_id_; }
    const std::array<uint8_t, 16> &peer_boot_id() const { return peer_boot_id_; }
    uint16_t peer_udp_port() const { return peer_udp_port_; }
    uint32_t problem() const { return session_.problem; } // gm_session_problem
    const std::string &end_reason() const { return end_reason_; } // The other end's, or ours.

private:
    struct Queued {
        gm_member_message message;
        Answer answer;
    };
    struct Fetch {
        gm_group_reader reader{};
        std::vector<uint8_t> bytes;
    };

    static uint64_t now_ns() { return static_cast<uint64_t>(Clock::now().time_since_epoch().count()); }
    const gm_group_config *rules() const { return group_ ? &group_->config() : nullptr; }

    void log(const std::string &line) const;
    void send(const gm_member_message &message);
    void send_queued();
    bool receive(std::chrono::milliseconds wait);
    void received(const std::vector<uint8_t> &json);
    void own_request(const gm_member_message &message);
    void answer_group_read(const gm_member_message &message);
    void follow_group();
    void apply(const SignedGroup::Ptr &next);
    void fetch_group();
    void take_block(const gm_member_message &answer);
    void take_group(SignedGroup::Ptr next);
    void send_changed();
    void keep_alive();
    void check_deadlines();
    [[noreturn]] void fail(const std::string &why);

    gm_runtime_tls_session *tls_;
    MemberChannelConfig config_;
    GroupHolder &groups_;
    MemberHandler &handler_;
    gm_session session_{};
    SignedGroup::Ptr group_;

    std::deque<Queued> queue_;
    std::deque<Queued> waiting_; // Sent, oldest first.
    std::vector<uint8_t> input_;
    std::optional<Fetch> fetch_;
    uint32_t next_term_ = 0u; // The earlier terms that were already asked for.
    Clock::time_point fetch_again_{};
    std::optional<Clock::time_point> behind_since_;

    std::array<uint8_t, GM_SESSION_ID_BYTES> session_id_{};
    std::array<uint8_t, 16> peer_boot_id_{};
    uint16_t peer_udp_port_ = 0u;
    bool ready_ = false;
    bool ended_ = false;
    bool closing_ = false;
    std::string end_reason_;
    const Clock::time_point began_ = Clock::now();
    Clock::time_point last_heard_ = Clock::now();
    Clock::time_point next_ping_{};
    uint64_t pings_ = 0u;
};

gm_member_message member_message(uint32_t form, uint32_t kind);
template <size_t N> void set_text(char (&field)[N], const std::string &text) {
    const size_t size = text.copy(field, N - 1u);
    field[size] = '\0';
}

}
