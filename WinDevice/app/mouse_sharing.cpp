#include "mouse_sharing.h"

namespace ghostmedia::win {

bool MouseSharing::away() const {
    const std::lock_guard lock(mutex_);
    return capture_ && capture_->controlling();
}

bool MouseSharing::controlled() const {
    const std::lock_guard lock(mutex_);
    return capture_ && capture_->controlled();
}

bool MouseSharing::may_be_controlled() {
    if (!allow_control_) {
        return false;
    }
    if (!guard_failed_ && !guard_.start()) {
        guard_failed_ = true;
        log_("could not start the helper that releases keys after a crash");
    }
    return true;
}

void MouseSharing::begin(const InputPeer &peer, Send send) {
    MouseCapture::Config config;
    config.is_client = peer.first;
    config.place = desk_.place();
    config.desk_changed = [this](const std::vector<gm_monitor> &monitors, const std::optional<gm_desk_place> &place) {
        desk_.learned(monitors, place);
    };
    config.may_share = [this, routes = peer.routes] { return share_ && routes->to_peer; };
    config.may_be_controlled = [this, routes = peer.routes] { return routes->from_peer && may_be_controlled(); };
    config.guard = &guard_;
    (void)may_be_controlled(); // Starts the guard now, so that control never waits for it.
    config.send = std::move(send);
    config.log = log_;
    auto capture = std::make_unique<MouseCapture>(std::move(config));
    capture->connected(true);
    desk_.connected([capture = capture.get()](const gm_desk_place &place) { capture->arrange(place); });
    const std::lock_guard lock(mutex_);
    capture_ = std::move(capture);
}

void MouseSharing::received(const InputItem &item) {
    if (capture_) { // Only the connection's thread changes it, and this is that thread.
        capture_->received(item);
    }
}

bool MouseSharing::failed() const { return capture_ && capture_->failed(); }

void MouseSharing::end() {
    desk_.disconnected();
    std::unique_ptr<MouseCapture> ended;
    {
        const std::lock_guard lock(mutex_);
        ended = std::move(capture_);
    }
    // Its destructor brings the mouse home.
}

}
