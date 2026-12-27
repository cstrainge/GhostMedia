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
struct InputTargetTuning {
    int32_t arrival_inset = 80;
    // Going home is possible once the pointer is this far from every exit, or after the delay.
    int32_t clear_distance = 120;
    std::chrono::milliseconds clear_delay{500};
    int64_t push_counts = 40;
    std::chrono::milliseconds push_window{150};
    std::chrono::milliseconds alive_interval{250};
    std::chrono::milliseconds timeout{1000};
    // Movement of this computer's own mouse that takes control back.
    int64_t local_counts = 40;
    std::chrono::milliseconds local_window{500};
    // Keys stop repeating when the source has been quiet for this long.
    std::chrono::milliseconds repeat_silence{350};
    // Locking and unlocking hide the pointer from this program for a moment.
    std::chrono::milliseconds hidden_screen{800};
};

// This computer, as the target needs it. Each call must be quick.
class InputTargetHost {
public:
    struct Pointer {
        int32_t x = 0;
        int32_t y = 0;
        bool held = false; // An app hides or confines it, so an edge means nothing.
    };
    struct KeyRepeat {
        std::chrono::milliseconds delay{500};
        std::chrono::milliseconds interval{33};
    };
    struct WheelSetting {
        uint32_t lines = 3u; // For one notch. 0 is none, and a huge number is a page.
        uint32_t characters = 3u;
    };

    virtual ~InputTargetHost() = default;
    // The owner's permission for this peer.
    virtual bool allowed() const = 0;
    // This computer controls the other one, or has just asked to and wins.
    virtual bool busy() const = 0;
    // None while the computer shows a screen that this program cannot reach.
    virtual std::optional<Pointer> pointer() const = 0;
    virtual const std::vector<gm_monitor> &monitors() const = 0;
    virtual KeyRepeat key_repeat() const = 0;
    virtual WheelSetting wheel_setting() const = 0;

    // Only for arriving. Everything else is movement, as from a mouse.
    virtual void place(int32_t x, int32_t y) = 0;
    virtual void move(int32_t x, int32_t y) = 0;
    virtual void button(uint32_t button, bool down) = 0;
    virtual void wheel(int32_t vertical, int32_t horizontal) = 0;
    // Returns false if this computer has no such key.
    virtual bool key(KeyUsage key, bool down) = 0;
};

// The target's half of docs/12: lets the other computer move the pointer and type here,
// finds the way home, and releases everything whenever control ends. It has no thread, clock
// or connection. Use it from one thread, with times from one steady clock.
class InputTarget {
public:
    using Time = std::chrono::steady_clock::time_point;
    // Sends one message. The connection fills in its sequence number.
    using Send = std::function<void(const gm_input_message &)>;

    InputTarget(bool peer_is_client, InputTargetHost &host, Send send, InputTargetTuning tuning = {});

    bool controlled() const { return control_.has_value(); }

    // Whether a message is for the target. Leave and alive go both ways: they belong to
    // whoever's control number it is.
    bool takes(const gm_input_message &message) const;
    // Both throw if the other side broke the protocol; the caller then closes the connection.
    void received(const gm_input_message &message, Time now);
    void received_exit(const gm_desk_message &message);
    // Call at least every 50 ms, and more often for smooth key repeat.
    void tick(Time now);

    // This computer's own mouse, keys and buttons. Never report what this class injected.
    void local_movement(int32_t x, int32_t y, Time now);
    void local_press() { end(GM_INPUT_LEAVE_LOCAL_INPUT); }

    // Releases everything and tells the other computer why.
    void end(gm_input_leave_reason reason);
    // For a new connection, whose control numbers start again. Also releases everything.
    void restart();

    // Why control ended since the last call, if it did. 0 is silence.
    std::optional<uint32_t> take_ended();

private:
    struct Push {
        Time time;
        int64_t counts;
    };
    struct Pushes {
        std::deque<Push> recent;
        int64_t add(int64_t counts, Time now, std::chrono::milliseconds window);
    };
    struct Repeat {
        KeyUsage key;
        Time next;
    };
    struct Control {
        uint32_t number = 0u;
        uint32_t total_x = 0u; // Modulo 2^32.
        uint32_t total_y = 0u;
        Time began{};
        Time last_received{};
        Time last_alive{};
        std::optional<Time> hidden; // Since when the screen is out of reach.
        bool may_go_home = false;
        std::vector<uint32_t> buttons;
        std::vector<KeyUsage> keys;
        std::optional<Repeat> repeating;
        std::optional<gm_desk_exit> pushed;
        Pushes push;
        Pushes local;
        int64_t scrolled_vertical = 0; // Fine scrolling that is too little to inject yet.
        int64_t scrolled_horizontal = 0;
    };

    void enter(const gm_input_message &message, Time now);
    void move(const gm_input_message &message, bool may_go_home, Time now);
    void button(uint32_t button, bool down);
    void key(KeyUsage key, bool down, Time now);
    void repeat_key(Time now);
    void wheel(const gm_input_message &message);
    void release(uint32_t reason);
    void send(uint32_t control, gm_input_kind kind, const std::function<void(gm_input_message &)> &fill = {});
    // How far a point is from that edge, or none if it is not beside the exit.
    std::optional<int32_t> distance(const gm_desk_exit &exit, const InputTargetHost::Pointer &at) const;
    const gm_monitor *monitor(uint32_t id) const;

    const uint32_t peer_parity_;
    InputTargetHost &host_;
    const Send send_;
    const InputTargetTuning tuning_;
    uint32_t last_control_ = 0u;
    std::optional<Control> control_;
    std::vector<gm_desk_exit> exits_;
    std::vector<gm_desk_exit> arriving_; // A list that is not complete yet.
    std::optional<uint32_t> ended_;
};

}
