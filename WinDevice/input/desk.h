#pragma once

#include <ghostmedia/gm_core.h>

#include <functional>
#include <optional>
#include <vector>

namespace ghostmedia::win {

// The monitors of both computers, how they stand, and where each edge leads (docs/12
// section 5). It has no thread or connection. Use it from one thread.
class Desk {
public:
    using Send = std::function<void(const gm_desk_message &)>;
    // Called when the place changes on either computer, so that it can be saved.
    using Placed = std::function<void(const gm_desk_place &)>;

    Desk(bool is_client, std::optional<gm_desk_place> saved, Send send, Placed placed);

    // For a new connection: forgets the other computer's monitors and sends this one's.
    void connect();
    // Without a connection nothing is sent, and no edge leads anywhere.
    void disconnect();
    // This computer's monitors now. Ignores a list that is not valid, as while they are off.
    void set_own(std::vector<gm_monitor> monitors);
    // Throws if the other side broke the protocol; the caller then closes the connection.
    void received(const gm_desk_message &message);
    // The user of this computer moved the other one. The revision is filled in here.
    void arrange(gm_desk_place place);

    // Where the pointer arrives when it leaves this computer there, and the way back.
    std::optional<gm_desk_arrival> beyond(uint32_t monitor, uint32_t edge, uint32_t position) const;
    std::optional<gm_desk_arrival> home(uint32_t monitor, uint32_t edge, uint32_t position) const;

    const std::vector<gm_monitor> &own() const { return own_; }
    const std::vector<gm_monitor> &other() const { return other_; } // Empty until it has arrived.
    // The place in use, once both lists are known.
    std::optional<gm_desk_place> place() const;

private:
    void send_monitors();
    void send_place();
    void update();
    void send(gm_input_kind kind, const std::function<void(gm_desk_message &)> &fill);

    const bool is_client_;
    const Send send_;
    const Placed placed_;
    bool connected_ = false;
    bool synchronised_ = false; // Both lists were known, so the places were compared.
    std::vector<gm_monitor> own_;
    std::vector<gm_monitor> other_;
    std::vector<gm_monitor> arriving_; // A list that is not complete yet.
    std::optional<gm_desk_place> place_; // Only one that a user has set.
    std::vector<gm_desk_crossing> out_;
    std::vector<gm_desk_crossing> back_;
};

}
