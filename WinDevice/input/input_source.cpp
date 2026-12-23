#include "input_source.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

uint64_t microseconds_of(InputSource::Time time) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count());
}

int64_t outward(gm_input_edge edge, int32_t x, int32_t y) {
    switch (edge) {
    case GM_INPUT_EDGE_LEFT: return -static_cast<int64_t>(x);
    case GM_INPUT_EDGE_RIGHT: return x;
    case GM_INPUT_EDGE_TOP: return -static_cast<int64_t>(y);
    case GM_INPUT_EDGE_BOTTOM: return y;
    }
    return 0;
}

InputSource::End reason_of(uint32_t reason) {
    switch (reason) {
    case GM_INPUT_LEAVE_EDGE: return InputSource::End::edge;
    case GM_INPUT_LEAVE_LOCAL_INPUT: return InputSource::End::target_input;
    case GM_INPUT_LEAVE_PERMISSION: return InputSource::End::permission;
    case GM_INPUT_LEAVE_LOCKED: return InputSource::End::locked;
    default: return InputSource::End::target_ended;
    }
}

}

InputSource::InputSource(bool is_client, Send send, InputSourceTuning tuning)
    : send_(std::move(send)), tuning_(tuning), first_control_(is_client ? 1u : 2u), next_control_(first_control_) {}

void InputSource::restart() {
    next_control_ = first_control_;
    control_ = 0u;
    answer_due_ = false;
    round_trip_.reset();
}

void InputSource::moved(int32_t x, int32_t y, const Pointer &pointer, Time now) {
    if (state_ == State::controlling) {
        if (x != 0 || y != 0) {
            total_x_ += static_cast<uint32_t>(x);
            total_y_ += static_cast<uint32_t>(y);
            send(GM_INPUT_MOVE);
        }
        return;
    }
    if (pointer.clear || (arrived_ && now - *arrived_ >= tuning_.clear_delay)) {
        may_cross_ = true;
    }
    const int64_t counts = outward(pointer.edge, x, y);
    if (pointer.edge != pushed_edge_) {
        pushed_edge_ = pointer.edge;
        pushes_.clear();
    }
    // A push needs movement that starts at the edge. The movement that got the pointer
    // there is reported with the pointer already on it, so the first one never counts.
    const bool was_at_edge = !pushes_.empty();
    if (state_ != State::local || !may_cross_ || !pointer.may_cross || !pointer.at_edge || counts < 0 ||
        local_buttons_ != 0u || taken_buttons_ != 0u) {
        pushes_.clear();
        return;
    }
    if (!was_at_edge) {
        pushes_.push_back({now, 0});
        return;
    }
    pushes_.push_back({now, counts});
    int64_t pushed = 0;
    // The newest entry stays, which is what marks the pointer as being at the edge.
    while (pushes_.size() > 1u && now - pushes_.front().time > tuning_.push_window) {
        pushes_.pop_front();
    }
    for (const Push &push : pushes_) {
        pushed += push.counts;
    }
    if (pushed >= tuning_.push_counts) {
        ask(pointer.to, now);
    }
}

bool InputSource::button(uint32_t button, bool down, Time now) {
    if (button < 1u || button > GM_INPUT_MAX_BUTTON) {
        return state_ == State::controlling;
    }
    const uint32_t bit = 1u << button;
    if (!down && (local_buttons_ & bit) != 0u) {
        local_buttons_ &= ~bit; // Local apps saw it go down, so they must see it come up.
        return false;
    }
    if (!down && (taken_buttons_ & bit) != 0u) {
        taken_buttons_ &= ~bit;
        if (state_ == State::controlling) {
            send(GM_INPUT_BUTTON, 0u, button);
        }
        return true; // Also after control has ended: they never saw it go down.
    }
    if (state_ != State::controlling) {
        if (down) {
            local_buttons_ |= bit;
            pushes_.clear();
            if (state_ == State::asking) { // It belongs here, so stay here.
                state_ = State::local;
                answer_due_ = true;
                arrived(now);
            }
        }
        return false;
    }
    if (down) {
        taken_buttons_ |= bit;
        send(GM_INPUT_BUTTON, 1u, button);
    }
    return true;
}

bool InputSource::wheel(int32_t vertical, int32_t horizontal) {
    if (state_ != State::controlling) {
        return false;
    }
    while (vertical != 0 || horizontal != 0) { // Several messages if it is more than one can carry.
        const auto take = [](int32_t &rest) {
            const int32_t part = std::clamp(rest, -static_cast<int32_t>(GM_INPUT_MAX_WHEEL),
                                            static_cast<int32_t>(GM_INPUT_MAX_WHEEL));
            rest -= part;
            return part;
        };
        gm_input_message wheel = message(GM_INPUT_WHEEL);
        wheel.wheel_vertical = take(vertical);
        wheel.wheel_horizontal = take(horizontal);
        send_(wheel);
    }
    return true;
}

bool InputSource::key(KeyUsage key, bool down) {
    const auto held = std::find(taken_keys_.begin(), taken_keys_.end(), key);
    if (held != taken_keys_.end()) {
        if (down) {
            return true; // The other computer makes its own repeats.
        }
        taken_keys_.erase(held);
    } else if (state_ != State::controlling || !down) {
        return false;
    } else {
        taken_keys_.push_back(key);
    }
    if (state_ == State::controlling && key.page != 0u) {
        gm_input_message change = message(GM_INPUT_KEY);
        change.state = down ? 1u : 0u;
        change.code = key.usage;
        change.usage_page = key.page;
        send_(change);
    }
    return true;
}

void InputSource::received(const gm_input_message &message, Time now) {
    switch (message.kind) {
    case GM_INPUT_ACCEPT:
    case GM_INPUT_REFUSE:
    case GM_INPUT_LEAVE:
    case GM_INPUT_ALIVE:
    case GM_INPUT_ALIVE_REPLY:
        break;
    default:
        throw std::runtime_error("the other computer sent input that only the source may send");
    }
    if (control_ == 0u || message.control > control_) {
        throw std::runtime_error("the other computer named a control that was never asked for");
    }
    tick(now); // A message that arrives too late must not revive control.
    if (message.control != control_) {
        return;
    }
    if (message.kind == GM_INPUT_ACCEPT || message.kind == GM_INPUT_REFUSE) {
        const bool accepted = message.kind == GM_INPUT_ACCEPT;
        if (state_ == State::asking) {
            if (accepted) {
                state_ = State::controlling;
                total_x_ = total_y_ = 0u;
                last_received_ = last_alive_ = now;
            } else {
                state_ = State::local;
                refusal_ = static_cast<gm_input_refusal>(message.state);
                arrived(now);
            }
        } else if (answer_due_) {
            answer_due_ = false;
            if (accepted) {
                send(GM_INPUT_LEAVE, GM_INPUT_LEAVE_TOO_LATE);
            }
        } else {
            throw std::runtime_error("the other computer answered twice");
        }
        return;
    }
    if (state_ != State::controlling) {
        return;
    }
    last_received_ = now;
    if (message.kind == GM_INPUT_LEAVE) {
        finish(reason_of(message.state), now, gm_desk_arrival{message.monitor, message.edge, message.code});
    } else if (message.kind == GM_INPUT_ALIVE) {
        send(GM_INPUT_ALIVE_REPLY, 0u, 0u, message.time_us);
    } else if (message.time_us <= microseconds_of(now)) {
        round_trip_ = std::chrono::microseconds(microseconds_of(now) - message.time_us);
    }
}

void InputSource::tick(Time now) {
    if (state_ == State::asking && now - asked_ >= tuning_.answer_timeout) {
        state_ = State::local;
        answer_due_ = true;
        arrived(now);
    } else if (state_ == State::controlling) {
        if (now - last_received_ >= tuning_.timeout) {
            finish(End::silence, now);
        } else if (now - last_alive_ >= tuning_.alive_interval) {
            last_alive_ = now;
            send(GM_INPUT_ALIVE, 0u, 0u, microseconds_of(now));
        }
    }
}

void InputSource::release(End reason, Time now) {
    if (state_ == State::asking) {
        state_ = State::local;
        answer_due_ = true;
        arrived(now);
        return;
    }
    if (state_ != State::controlling) {
        return;
    }
    finish(reason, now); // First, so that a failure to send cannot keep the mouse.
    send(GM_INPUT_LEAVE, reason == End::locked ? GM_INPUT_LEAVE_LOCKED : GM_INPUT_LEAVE_ENDING);
}

std::optional<InputSource::Ended> InputSource::take_ended() { return std::exchange(ended_, std::nullopt); }
std::optional<gm_input_refusal> InputSource::take_refusal() { return std::exchange(refusal_, std::nullopt); }

void InputSource::ask(const gm_desk_arrival &to, Time now) {
    pushes_.clear();
    control_ = next_control_;
    next_control_ += 2u;
    answer_due_ = false;
    asked_ = now;
    state_ = State::asking;
    gm_input_message enter = message(GM_INPUT_ENTER);
    enter.monitor = to.monitor;
    enter.state = to.edge;
    enter.code = to.position;
    send_(enter);
}

void InputSource::finish(End reason, Time now, const gm_desk_arrival &from) {
    state_ = State::local;
    ended_ = Ended{reason, from};
    arrived(now);
}

void InputSource::arrived(Time now) {
    may_cross_ = false;
    arrived_ = now;
    pushes_.clear();
}

gm_input_message InputSource::message(gm_input_kind kind) const {
    gm_input_message message{};
    message.struct_size = sizeof(message);
    message.abi_version = GM_ABI_VERSION;
    message.kind = kind;
    message.control = control_;
    if (kind == GM_INPUT_MOVE || kind == GM_INPUT_BUTTON || kind == GM_INPUT_WHEEL) {
        message.total_x = static_cast<int32_t>(total_x_);
        message.total_y = static_cast<int32_t>(total_y_);
    }
    return message;
}

void InputSource::send(gm_input_kind kind, uint32_t state, uint32_t code, uint64_t time_us) {
    gm_input_message out = message(kind);
    out.state = state;
    out.code = code;
    out.time_us = time_us;
    send_(out);
}

}
