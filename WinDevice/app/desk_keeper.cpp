#include "desk_keeper.h"

#include <limits>
#include <sstream>
#include <utility>

namespace ghostmedia::win {

// One line for the place and one for each monitor, each starting with what it is.
std::string to_text(const SavedDesk &desk) {
    std::ostringstream text;
    if (desk.place) {
        const gm_desk_place &p = *desk.place;
        text << "place " << p.revision << ' ' << p.edge << ' ' << p.monitor << ' ' << p.other_monitor << ' ' << p.offset << '\n';
    }
    for (const gm_monitor &m : desk.monitors) {
        text << "monitor " << m.id << ' ' << m.main << ' ' << m.x << ' ' << m.y << ' ' << m.width << ' ' << m.height << ' '
             << m.pixel_width << ' ' << m.pixel_height << '\n';
    }
    return text.str();
}

SavedDesk desk_from_text(const std::string &text) {
    SavedDesk desk;
    std::istringstream input(text);
    for (std::string kind; input >> kind;) {
        if (kind == "place") {
            gm_desk_place p{};
            if (input >> p.revision >> p.edge >> p.monitor >> p.other_monitor >> p.offset && p.revision != 0u &&
                gm_desk_validate_place(&p) == GM_OK) {
                desk.place = p;
            }
        } else if (kind == "monitor") {
            gm_monitor m{};
            if (input >> m.id >> m.main >> m.x >> m.y >> m.width >> m.height >> m.pixel_width >> m.pixel_height) {
                desk.monitors.push_back(m);
            }
        }
    }
    if (gm_desk_validate_monitors(desk.monitors.data(), desk.monitors.size()) != GM_OK) {
        desk.monitors.clear();
    }
    return desk;
}

void DeskKeeper::open(const std::string &key, const std::string &server) {
    const std::lock_guard lock(mutex_);
    if (key != key_) {
        key_ = key;
        view_.desk = desk_from_text(load_(key));
    }
    view_.paired = true;
    view_.server = server;
}

void DeskKeeper::close() {
    const std::lock_guard lock(mutex_);
    key_.clear();
    view_ = {};
}

std::optional<gm_desk_place> DeskKeeper::place() const {
    const std::lock_guard lock(mutex_);
    return view_.desk.place;
}

void DeskKeeper::connected(Arrange arrange) {
    const std::lock_guard lock(mutex_);
    arrange_ = std::move(arrange);
}

void DeskKeeper::disconnected() {
    const std::lock_guard lock(mutex_);
    arrange_ = nullptr;
    view_.connected = false;
}

void DeskKeeper::learned(const std::vector<gm_monitor> &monitors, const std::optional<gm_desk_place> &place) {
    const std::lock_guard lock(mutex_);
    if (key_.empty() || monitors.empty()) { // Not complete yet.
        return;
    }
    view_.connected = true;
    SavedDesk desk = view_.desk;
    desk.monitors = monitors;
    if (place && place->revision != 0u) {
        desk.place = place;
    }
    store(std::move(desk));
}

void DeskKeeper::arrange(gm_desk_place place) {
    const std::lock_guard lock(mutex_);
    const uint32_t last = view_.desk.place ? view_.desk.place->revision : 0u;
    place.revision = last == std::numeric_limits<uint32_t>::max() ? last : last + 1u;
    if (key_.empty() || gm_desk_validate_place(&place) != GM_OK) {
        return;
    }
    SavedDesk desk = view_.desk;
    desk.place = place;
    store(std::move(desk));
    if (arrange_) {
        arrange_(place);
    }
}

DeskKeeper::View DeskKeeper::view() const {
    const std::lock_guard lock(mutex_);
    return view_;
}

void DeskKeeper::store(SavedDesk desk) {
    const std::string text = to_text(desk);
    if (text != to_text(view_.desk)) {
        save_(key_, text);
    }
    view_.desk = std::move(desk);
}

}
