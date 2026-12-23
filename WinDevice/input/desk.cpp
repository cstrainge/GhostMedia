#include "desk.h"

#include <limits>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

std::vector<gm_desk_crossing> crossings(const std::vector<gm_monitor> &from, const std::vector<gm_monitor> &to,
                                        const gm_desk_place &place) {
    std::vector<gm_desk_crossing> found(GM_MAX_DESK_EXITS);
    size_t count = 0u;
    if (gm_desk_crossings(from.data(), from.size(), to.data(), to.size(), &place, found.data(), found.size(), &count) != GM_OK) {
        count = 0u;
    }
    found.resize(count);
    return found;
}

std::optional<gm_desk_arrival> cross(const std::vector<gm_desk_crossing> &ways, uint32_t monitor, uint32_t edge, uint32_t position) {
    gm_desk_arrival arrival{};
    if (gm_desk_cross(ways.data(), ways.size(), monitor, edge, position, &arrival) != GM_OK || arrival.monitor == 0u) {
        return std::nullopt;
    }
    return arrival;
}

bool same(const std::vector<gm_monitor> &a, const std::vector<gm_monitor> &b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t index = 0u; index < a.size(); ++index) {
        const gm_monitor &x = a[index], &y = b[index];
        if (x.id != y.id || x.main != y.main || x.x != y.x || x.y != y.y || x.width != y.width || x.height != y.height ||
            x.pixel_width != y.pixel_width || x.pixel_height != y.pixel_height) {
            return false;
        }
    }
    return true;
}

gm_desk_place flipped(const gm_desk_place &place) {
    gm_desk_place result{};
    if (gm_desk_flip_place(&place, &result) != GM_OK) {
        throw std::runtime_error("the place of the monitors is not valid");
    }
    return result;
}

}

Desk::Desk(bool is_client, std::optional<gm_desk_place> saved, Send send, Placed placed)
    : is_client_(is_client), send_(std::move(send)), placed_(std::move(placed)) {
    if (saved && saved->revision != 0u && gm_desk_validate_place(&*saved) == GM_OK) {
        place_ = saved;
    }
}

void Desk::connect() {
    disconnect();
    connected_ = true;
    send_monitors();
}

void Desk::disconnect() {
    connected_ = synchronised_ = false;
    other_.clear();
    arriving_.clear();
    out_.clear();
    back_.clear();
}

void Desk::set_own(std::vector<gm_monitor> monitors) {
    if (gm_desk_validate_monitors(monitors.data(), monitors.size()) != GM_OK || same(monitors, own_)) {
        return;
    }
    own_ = std::move(monitors);
    if (connected_) {
        send_monitors();
        update();
    }
}

void Desk::received(const gm_desk_message &message) {
    if (message.kind == GM_INPUT_MONITOR) {
        if (message.number == 1u) {
            arriving_.clear();
        }
        // The count must stay the same, but it is enough that the last one ends the list.
        if (message.number != arriving_.size() + 1u) {
            throw std::runtime_error("a monitor is missing from the other computer's list");
        }
        arriving_.push_back(message.monitor);
        if (message.number == message.count) {
            if (gm_desk_validate_monitors(arriving_.data(), arriving_.size()) != GM_OK) {
                throw std::runtime_error("the other computer's list of monitors is not valid");
            }
            other_ = std::exchange(arriving_, {});
            update();
        }
    } else if (message.kind == GM_INPUT_PLACE && message.place.revision != 0u) {
        // The higher revision counts, and the client's if both are the same.
        const uint32_t mine = place_ ? place_->revision : 0u;
        if (message.place.revision > mine || (message.place.revision == mine && !is_client_)) {
            place_ = flipped(message.place);
            placed_(*place_);
            update();
        }
    }
    // Exits are for a computer that is being controlled.
}

void Desk::arrange(gm_desk_place place) {
    const uint32_t last = place_ ? place_->revision : 0u;
    place.revision = last == std::numeric_limits<uint32_t>::max() ? last : last + 1u;
    if (gm_desk_validate_place(&place) != GM_OK) {
        return;
    }
    place_ = place;
    placed_(place);
    if (synchronised_) {
        send_place();
        update();
    }
}

std::optional<gm_desk_arrival> Desk::beyond(uint32_t monitor, uint32_t edge, uint32_t position) const {
    return cross(out_, monitor, edge, position);
}

std::optional<gm_desk_arrival> Desk::home(uint32_t monitor, uint32_t edge, uint32_t position) const {
    return cross(back_, monitor, edge, position);
}

std::optional<gm_desk_place> Desk::place() const {
    if (own_.empty() || other_.empty()) {
        return std::nullopt;
    }
    if (place_) {
        return place_;
    }
    gm_desk_place usual{};
    if (gm_desk_default_place(own_.data(), own_.size(), other_.data(), other_.size(), is_client_ ? 1u : 0u, &usual) != GM_OK) {
        return std::nullopt;
    }
    return usual;
}

// Both lists or the place may have changed, so work out every way across again.
void Desk::update() {
    const auto now = place();
    if (!now) {
        return;
    }
    if (!synchronised_) {
        synchronised_ = true;
        if (place_) {
            send_place();
        }
    }
    out_ = crossings(own_, other_, *now);
    back_ = crossings(other_, own_, flipped(*now));
    if (back_.empty()) {
        send(GM_INPUT_EXIT, [](gm_desk_message &) {});
    }
    for (size_t index = 0u; index < back_.size(); ++index) {
        send(GM_INPUT_EXIT, [&](gm_desk_message &message) {
            message.number = static_cast<uint32_t>(index + 1u);
            message.count = static_cast<uint32_t>(back_.size());
            message.exit = gm_desk_exit{back_[index].edge, back_[index].monitor, back_[index].first, back_[index].last};
        });
    }
}

void Desk::send_monitors() {
    for (size_t index = 0u; index < own_.size(); ++index) {
        send(GM_INPUT_MONITOR, [&](gm_desk_message &message) {
            message.number = static_cast<uint32_t>(index + 1u);
            message.count = static_cast<uint32_t>(own_.size());
            message.monitor = own_[index];
        });
    }
}

void Desk::send_place() {
    send(GM_INPUT_PLACE, [&](gm_desk_message &message) { message.place = *place_; });
}

void Desk::send(gm_input_kind kind, const std::function<void(gm_desk_message &)> &fill) {
    gm_desk_message message{};
    message.struct_size = sizeof(message);
    message.abi_version = GM_ABI_VERSION;
    message.kind = kind;
    fill(message);
    send_(message);
}

}
