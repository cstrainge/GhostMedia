#pragma once

#include "key_map.h"

#include <ghostmedia/gm_core.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <vector>

namespace ghostmedia::win {

// Everything marked for tuning in docs/12.
struct InputSourceTuning {
    int64_t push_counts = 40;
    std::chrono::milliseconds push_window{150};
    // After arriving, a crossing is possible once the pointer has been clear of the edge
    // or this long has passed.
    std::chrono::milliseconds clear_delay{500};
    std::chrono::milliseconds answer_timeout{300};
    std::chrono::milliseconds alive_interval{250};
    std::chrono::milliseconds timeout{1000};
};

// The source's half of docs/12: watches for a push through an edge, asks for control,
// sends the mouse and keyboard while it has it, and always gives them back. It has no thread, clock or
// connection. Use it from one thread, with times from one steady clock.
class InputSource {
public:
    using Time = std::chrono::steady_clock::time_point;

    // Where this computer's pointer is, as seen with each movement.
    struct Pointer {
        bool at_edge = false;     // On an edge, where it leads to the other computer.
        bool clear = false;       // Well away from any such edge.
        bool may_cross = true;    // False while an app holds the pointer or a password is protected.
        gm_input_edge edge = GM_INPUT_EDGE_RIGHT; // Which one.
        gm_desk_arrival to{};     // Where on the other computer it leads.
    };

    enum class End { edge, target_input, permission, locked, silence, stopped, target_ended };
    struct Ended {
        End reason{};
        gm_desk_arrival from{}; // Where it left the other computer, when the reason is edge.
    };

    // Sends one message. The connection fills in its sequence number.
    using Send = std::function<void(const gm_input_message &)>;

    InputSource(bool is_client, Send send, InputSourceTuning tuning = {});

    // True while the mouse belongs to the other computer, so local apps must not see it.
    bool controlling() const { return state_ == State::controlling; }
    // Controlling, or waiting for the answer.
    bool busy() const { return state_ != State::local; }

    // Mouse counts from the device, not pointer movement.
    void moved(int32_t x, int32_t y, const Pointer &pointer, Time now);
    // These return true if local apps must not see the event.
    [[nodiscard]] bool button(uint32_t button, bool down, Time now);
    [[nodiscard]] bool wheel(int32_t vertical, int32_t horizontal);
    // Give keys without a usage page 0 and any number of their own: they are hidden too, but
    // not sent. Only keys pressed during control belong here, including their release later.
    [[nodiscard]] bool key(KeyUsage key, bool down);
    bool holds_keys() const { return !taken_keys_.empty(); }
    // When Windows will not report the release of the keys that are down.
    void forget_keys() { taken_keys_.clear(); }

    // Throws if the other side broke the protocol; the caller then closes the connection.
    void received(const gm_input_message &message, Time now);
    // Call at least every 50 ms.
    void tick(Time now);

    // Takes the mouse back, whatever the other side does.
    void release(End reason, Time now);

    // For a new connection, whose control numbers start again. Release the mouse first.
    void restart();

    // What happened since the last call, if anything.
    std::optional<Ended> take_ended();
    std::optional<gm_input_refusal> take_refusal();
    // The last measured time for a message to go there and back.
    std::optional<std::chrono::microseconds> round_trip() const { return round_trip_; }

private:
    enum class State { local, asking, controlling };
    struct Push {
        Time time;
        int64_t counts;
    };

    void ask(const gm_desk_arrival &to, Time now);
    void finish(End reason, Time now, const gm_desk_arrival &from = {});
    void arrived(Time now);
    void send(gm_input_kind kind, uint32_t state = 0u, uint32_t code = 0u, uint64_t time_us = 0u);
    gm_input_message message(gm_input_kind kind) const;

    const Send send_;
    const InputSourceTuning tuning_;

    State state_ = State::local;
    const uint32_t first_control_;
    uint32_t next_control_;
    uint32_t control_ = 0u;          // The last one asked for; 0 before the first.
    bool answer_due_ = false;        // control_ was given up before the target answered.
    Time asked_{};
    Time last_received_{};
    Time last_alive_{};
    uint32_t total_x_ = 0u;          // Modulo 2^32.
    uint32_t total_y_ = 0u;

    bool may_cross_ = true;
    std::optional<Time> arrived_;
    std::deque<Push> pushes_;
    gm_input_edge pushed_edge_ = GM_INPUT_EDGE_RIGHT;
    uint32_t local_buttons_ = 0u;    // Down, and seen by local apps.
    uint32_t taken_buttons_ = 0u;    // Down, but never shown to them.

    std::vector<KeyUsage> taken_keys_; // As taken_buttons_.

    std::optional<Ended> ended_;
    std::optional<gm_input_refusal> refusal_;
    std::optional<std::chrono::microseconds> round_trip_;
};

}
