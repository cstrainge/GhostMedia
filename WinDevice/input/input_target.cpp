#include "input_target.h"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

uint64_t microseconds_of(InputTarget::Time time) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count());
}

bool upright(uint32_t edge) { return edge == GM_INPUT_EDGE_LEFT || edge == GM_INPUT_EDGE_RIGHT; }

int64_t outward(uint32_t edge, int32_t x, int32_t y) {
    switch (edge) {
    case GM_INPUT_EDGE_LEFT: return -static_cast<int64_t>(x);
    case GM_INPUT_EDGE_RIGHT: return x;
    case GM_INPUT_EDGE_TOP: return -static_cast<int64_t>(y);
    default: return y;
    }
}

uint32_t position_along(int32_t at, uint32_t length) {
    return length < 2u ? 0u : static_cast<uint32_t>((static_cast<uint64_t>(at) * 65'535u + (length - 1u) / 2u) / (length - 1u));
}

int32_t point_along(uint32_t position, uint32_t length) {
    return static_cast<int32_t>((static_cast<uint64_t>(position) * (length - 1u) + 32'767u) / 65'535u);
}

bool same(const gm_desk_exit &a, const gm_desk_exit &b) {
    return a.edge == b.edge && a.monitor == b.monitor && a.first == b.first && a.last == b.last;
}

// Turns fine scrolling, 120 to 3 units, into this computer's notches of `units`, in steps
// that apps handle well. `rest` is what was too little.
int32_t scaled(int32_t amount, uint32_t units, int64_t &rest) {
    constexpr int64_t kStep = 30;
    constexpr uint32_t kMostUnits = 100u; // Windows offers no more; beyond it is a page.
    const int64_t per_notch = units == 0u || units > kMostUnits ? 3 : units;
    if ((amount > 0 && rest < 0) || (amount < 0 && rest > 0)) {
        rest = 0;
    }
    rest += static_cast<int64_t>(amount) * 3;
    const int64_t steps = rest / (kStep * per_notch);
    rest -= steps * kStep * per_notch;
    return static_cast<int32_t>(steps * kStep);
}

bool repeats(KeyUsage key) {
    return key.page == 0x07u ? key.usage < 0xE0u || key.usage > 0xE7u : key.usage == 0xE9u || key.usage == 0xEAu;
}

}

int64_t InputTarget::Pushes::add(int64_t counts, Time now, std::chrono::milliseconds window) {
    recent.push_back({now, counts});
    while (now - recent.front().time > window) {
        recent.pop_front();
    }
    int64_t sum = 0;
    for (const Push &push : recent) {
        sum += push.counts;
    }
    return sum;
}

InputTarget::InputTarget(bool peer_is_client, InputTargetHost &host, Send send, InputTargetTuning tuning)
    : peer_parity_(peer_is_client ? 1u : 0u), host_(host), send_(std::move(send)), tuning_(tuning) {}

bool InputTarget::takes(const gm_input_message &message) const {
    switch (message.kind) {
    case GM_INPUT_ACCEPT:
    case GM_INPUT_REFUSE: return false;
    case GM_INPUT_LEAVE:
    case GM_INPUT_ALIVE:
    case GM_INPUT_ALIVE_REPLY: return message.control % 2u == peer_parity_;
    default: return true;
    }
}

void InputTarget::received(const gm_input_message &message, Time now) {
    tick(now); // A message that arrives too late must not revive control.
    if (message.kind == GM_INPUT_ENTER) {
        enter(message, now);
        return;
    }
    if (message.control % 2u != peer_parity_ || message.control > last_control_) {
        throw std::runtime_error("the other computer named a control that it never asked for");
    }
    if (!control_ || message.control != control_->number) {
        return;
    }
    control_->last_received = now;
    switch (message.kind) {
    case GM_INPUT_MOVE: move(message, true, now); break;
    case GM_INPUT_BUTTON:
        move(message, false, now);
        button(message.code, message.state != 0u);
        break;
    case GM_INPUT_WHEEL:
        move(message, false, now);
        wheel(message);
        break;
    case GM_INPUT_KEY: key({message.usage_page, message.code}, message.state != 0u, now); break;
    case GM_INPUT_LEAVE: release(message.state); break;
    case GM_INPUT_ALIVE:
        send(message.control, GM_INPUT_ALIVE_REPLY, [&](gm_input_message &reply) { reply.time_us = message.time_us; });
        break;
    case GM_INPUT_ALIVE_REPLY: break;
    default: throw std::runtime_error("the other computer sent input that only the target may send");
    }
}

void InputTarget::received_exit(const gm_desk_message &message) {
    if (message.count == 0u) {
        arriving_.clear();
        exits_.clear();
        return;
    }
    if (message.number == 1u) {
        arriving_.clear();
    }
    if (message.number != arriving_.size() + 1u) {
        throw std::runtime_error("an exit is missing from the other computer's list");
    }
    arriving_.push_back(message.exit);
    if (message.number == message.count) {
        exits_ = std::exchange(arriving_, {});
    }
}

void InputTarget::tick(Time now) {
    if (!control_) {
        return;
    }
    if (now - control_->last_received >= tuning_.timeout) {
        release(0u);
        return;
    }
    if (!host_.allowed()) {
        end(GM_INPUT_LEAVE_PERMISSION);
        return;
    }
    if (host_.pointer()) {
        control_->hidden.reset();
    } else if (!control_->hidden) {
        control_->hidden = now;
    }
    if (control_->hidden && now - *control_->hidden >= tuning_.hidden_screen) {
        end(GM_INPUT_LEAVE_LOCKED);
    } else {
        repeat_key(now);
        if (now - control_->last_alive >= tuning_.alive_interval) {
            control_->last_alive = now;
            send(control_->number, GM_INPUT_ALIVE, [&](gm_input_message &alive) { alive.time_us = microseconds_of(now); });
        }
    }
}

void InputTarget::local_movement(int32_t x, int32_t y, Time now) {
    // A bumped desk is not enough to take over.
    if (control_ && control_->local.add(std::abs(static_cast<int64_t>(x)) + std::abs(static_cast<int64_t>(y)), now, tuning_.local_window) >=
                        tuning_.local_counts) {
        end(GM_INPUT_LEAVE_LOCAL_INPUT);
    }
}

void InputTarget::end(gm_input_leave_reason reason) {
    if (!control_) {
        return;
    }
    const uint32_t number = control_->number;
    release(reason); // First, so that a failure to send cannot leave a key down.
    send(number, GM_INPUT_LEAVE, [&](gm_input_message &leave) { leave.state = reason; });
}

void InputTarget::restart() {
    release(GM_INPUT_LEAVE_ENDING);
    last_control_ = 0u;
    exits_.clear();
    arriving_.clear();
}

std::optional<uint32_t> InputTarget::take_ended() { return std::exchange(ended_, std::nullopt); }

void InputTarget::enter(const gm_input_message &message, Time now) {
    if (message.control <= last_control_ || message.control % 2u != peer_parity_) {
        throw std::runtime_error("the other computer asked for control with an invalid number");
    }
    last_control_ = message.control;
    release(GM_INPUT_LEAVE_ENDING); // It starts again only when it no longer has the earlier control.
    const auto pointer = host_.pointer();
    const auto &monitors = host_.monitors();
    const uint32_t refusal = !host_.allowed()     ? GM_INPUT_REFUSED_PERMISSION
                             : host_.busy()       ? GM_INPUT_REFUSED_BUSY
                             : !pointer           ? GM_INPUT_REFUSED_LOCKED
                             : monitors.empty()   ? GM_INPUT_REFUSED_UNAVAILABLE
                                                  : 0u;
    if (refusal != 0u) {
        send(message.control, GM_INPUT_REFUSE, [&](gm_input_message &refuse) { refuse.state = refusal; });
        return;
    }
    // An app that holds the pointer would lose it if it were moved to the edge.
    if (!pointer->held) {
        const gm_monitor *screen = monitor(message.monitor);
        if (screen == nullptr) { // Unplugged a moment ago.
            const auto main = std::find_if(monitors.begin(), monitors.end(), [](const gm_monitor &one) { return one.main != 0u; });
            screen = main != monitors.end() ? &*main : &monitors.front();
        }
        const auto width = static_cast<int32_t>(screen->width), height = static_cast<int32_t>(screen->height);
        const int32_t inset = std::min(tuning_.arrival_inset, (upright(message.state) ? width : height) / 2);
        int32_t x = point_along(message.code, screen->width), y = point_along(message.code, screen->height);
        switch (message.state) {
        case GM_INPUT_EDGE_LEFT: x = inset; break;
        case GM_INPUT_EDGE_RIGHT: x = width - 1 - inset; break;
        case GM_INPUT_EDGE_TOP: y = inset; break;
        default: y = height - 1 - inset; break;
        }
        host_.place(screen->x + x, screen->y + y);
    }
    control_.emplace();
    control_->number = message.control;
    control_->began = control_->last_received = control_->last_alive = now;
    ended_.reset();
    send(message.control, GM_INPUT_ACCEPT);
}

void InputTarget::move(const gm_input_message &message, bool may_go_home, Time now) {
    const auto x = static_cast<int32_t>(static_cast<uint32_t>(message.total_x) - control_->total_x);
    const auto y = static_cast<int32_t>(static_cast<uint32_t>(message.total_y) - control_->total_y);
    if (x == 0 && y == 0) {
        return;
    }
    control_->total_x += static_cast<uint32_t>(x);
    control_->total_y += static_cast<uint32_t>(y);
    // Before the movement. Only a push that starts at the edge counts, so a flick stops there.
    const auto before = host_.pointer();
    host_.move(x, y);
    if (!before || before->held) {
        control_->pushed.reset();
        return;
    }
    if (now - control_->began >= tuning_.clear_delay || std::all_of(exits_.begin(), exits_.end(), [&](const gm_desk_exit &exit) {
            const auto away = distance(exit, *before);
            return !away || *away >= tuning_.clear_distance;
        })) {
        control_->may_go_home = true;
    }
    const gm_desk_exit *through = nullptr;
    if (may_go_home && control_->may_go_home && control_->buttons.empty()) {
        for (const gm_desk_exit &exit : exits_) { // In a corner, the way the mouse mostly moves decides.
            const int64_t counts = outward(exit.edge, x, y);
            if (counts > 0 && distance(exit, *before) == 0 && (through == nullptr || counts > outward(through->edge, x, y))) {
                through = &exit;
            }
        }
    }
    if (through == nullptr) {
        control_->pushed.reset();
        return;
    }
    if (!control_->pushed || !same(*control_->pushed, *through)) {
        control_->pushed = *through;
        control_->push = {};
    }
    if (control_->push.add(outward(through->edge, x, y), now, tuning_.push_window) < tuning_.push_counts) {
        return;
    }
    const gm_desk_exit exit = *through;
    const gm_monitor &screen = *monitor(exit.monitor);
    const uint32_t position = upright(exit.edge) ? position_along(before->y - screen.y, screen.height)
                                                 : position_along(before->x - screen.x, screen.width);
    const uint32_t number = control_->number;
    release(GM_INPUT_LEAVE_EDGE);
    send(number, GM_INPUT_LEAVE, [&](gm_input_message &leave) {
        leave.state = GM_INPUT_LEAVE_EDGE;
        leave.edge = exit.edge;
        leave.monitor = exit.monitor;
        leave.code = position;
    });
}

void InputTarget::wheel(const gm_input_message &message) {
    int32_t vertical = message.wheel_vertical, horizontal = message.wheel_horizontal;
    if (message.state == GM_INPUT_SCROLL_FINE) {
        const auto setting = host_.wheel_setting();
        vertical = scaled(vertical, setting.lines, control_->scrolled_vertical);
        horizontal = scaled(horizontal, setting.characters, control_->scrolled_horizontal);
    }
    if (vertical != 0 || horizontal != 0) {
        host_.wheel(vertical, horizontal);
    }
}

void InputTarget::button(uint32_t button, bool down) {
    auto &held = control_->buttons;
    const auto found = std::find(held.begin(), held.end(), button);
    if (down == (found != held.end())) {
        return;
    }
    if (down) {
        held.push_back(button);
    } else {
        held.erase(found);
    }
    host_.button(button, down);
}

void InputTarget::key(KeyUsage key, bool down, Time now) {
    auto &held = control_->keys;
    const auto found = std::find(held.begin(), held.end(), key);
    if (down == (found != held.end())) {
        return;
    }
    if (!down) {
        held.erase(found);
        if (control_->repeating && control_->repeating->key == key) {
            control_->repeating.reset();
        }
        (void)host_.key(key, false);
    } else if (host_.key(key, true)) {
        held.push_back(key);
        if (repeats(key)) { // Only the last one repeats, as on a keyboard.
            control_->repeating = Repeat{key, now + host_.key_repeat().delay};
        }
    }
}

void InputTarget::repeat_key(Time now) {
    auto &repeating = control_->repeating;
    if (!repeating || now < repeating->next) {
        return;
    }
    // Keep the average rate, but never make up for a longer gap with a burst.
    const auto interval = std::max(host_.key_repeat().interval, std::chrono::milliseconds(10));
    repeating->next = std::max(repeating->next + interval, now);
    if (now - control_->last_received < tuning_.repeat_silence) {
        (void)host_.key(repeating->key, true);
    }
}

void InputTarget::release(uint32_t reason) {
    if (!control_) {
        return;
    }
    const Control ended = std::move(*control_);
    control_.reset();
    ended_ = reason;
    for (auto button = ended.buttons.rbegin(); button != ended.buttons.rend(); ++button) {
        host_.button(*button, false);
    }
    for (auto key = ended.keys.rbegin(); key != ended.keys.rend(); ++key) {
        (void)host_.key(*key, false);
    }
}

void InputTarget::send(uint32_t control, gm_input_kind kind, const std::function<void(gm_input_message &)> &fill) {
    gm_input_message message{};
    message.struct_size = sizeof(message);
    message.abi_version = GM_ABI_VERSION;
    message.kind = kind;
    message.control = control;
    if (fill) {
        fill(message);
    }
    send_(message);
}

std::optional<int32_t> InputTarget::distance(const gm_desk_exit &exit, const InputTargetHost::Pointer &at) const {
    const gm_monitor *const screen = monitor(exit.monitor);
    if (screen == nullptr) {
        return std::nullopt;
    }
    const auto width = static_cast<int32_t>(screen->width), height = static_cast<int32_t>(screen->height);
    const int32_t x = at.x - screen->x, y = at.y - screen->y;
    if (x < 0 || y < 0 || x >= width || y >= height) {
        return std::nullopt;
    }
    const uint32_t position = upright(exit.edge) ? position_along(y, screen->height) : position_along(x, screen->width);
    if (position < exit.first || position > exit.last) {
        return std::nullopt;
    }
    switch (exit.edge) {
    case GM_INPUT_EDGE_LEFT: return x;
    case GM_INPUT_EDGE_RIGHT: return width - 1 - x;
    case GM_INPUT_EDGE_TOP: return y;
    default: return height - 1 - y;
    }
}

const gm_monitor *InputTarget::monitor(uint32_t id) const {
    const auto &all = host_.monitors();
    const auto found = std::find_if(all.begin(), all.end(), [&](const gm_monitor &one) { return one.id == id; });
    return found == all.end() ? nullptr : &*found;
}

}
