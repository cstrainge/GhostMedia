// Where two computers' monitors stand, and where each edge leads. Only integers, so that both
// computers get exactly the same answer.

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <vector>

namespace {

constexpr int64_t kFull = 65536; // An edge has positions 0 to 65535.
constexpr std::array<uint32_t, 4> kEdges{GM_INPUT_EDGE_RIGHT, GM_INPUT_EDGE_LEFT, GM_INPUT_EDGE_BOTTOM, GM_INPUT_EDGE_TOP};

struct Rect {
    int64_t x = 0;
    int64_t y = 0;
    int64_t width = 0;
    int64_t height = 0;
};

using Rects = std::vector<Rect>;

struct Range {
    int64_t begin = 0;
    int64_t end = 0; // Not included.
};

bool vertical(uint32_t edge) { return edge == GM_INPUT_EDGE_LEFT || edge == GM_INPUT_EDGE_RIGHT; }

uint32_t opposite(uint32_t edge) {
    switch (edge) {
    case GM_INPUT_EDGE_LEFT: return GM_INPUT_EDGE_RIGHT;
    case GM_INPUT_EDGE_RIGHT: return GM_INPUT_EDGE_LEFT;
    case GM_INPUT_EDGE_TOP: return GM_INPUT_EDGE_BOTTOM;
    default: return GM_INPUT_EDGE_TOP;
    }
}

int64_t floor_divide(int64_t value, int64_t by) {
    const int64_t quotient = value / by;
    return value % by < 0 ? quotient - 1 : quotient;
}

// Along the edge, from its top or left end.
Range along(const Rect &rect, uint32_t edge) {
    return vertical(edge) ? Range{rect.y, rect.y + rect.height} : Range{rect.x, rect.x + rect.width};
}

int64_t shared_length(Range a, Range b) { return std::min(a.end, b.end) - std::max(a.begin, b.begin); }

bool overlap(const Rect &a, const Rect &b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

// Whether `other` lies directly beyond that edge of `rect`.
bool touches(const Rect &rect, uint32_t edge, const Rect &other) {
    const bool beside = edge == GM_INPUT_EDGE_LEFT    ? other.x + other.width == rect.x
                        : edge == GM_INPUT_EDGE_RIGHT ? other.x == rect.x + rect.width
                        : edge == GM_INPUT_EDGE_TOP   ? other.y + other.height == rect.y
                                                      : other.y == rect.y + rect.height;
    return beside && shared_length(along(rect, edge), along(other, edge)) > 0;
}

// Puts `rect` beyond that edge of `fixed`, `offset` along it.
void attach(Rect &rect, const Rect &fixed, uint32_t edge, int64_t offset) {
    rect.x = edge == GM_INPUT_EDGE_LEFT ? fixed.x - rect.width : edge == GM_INPUT_EDGE_RIGHT ? fixed.x + fixed.width : fixed.x + offset;
    rect.y = edge == GM_INPUT_EDGE_TOP ? fixed.y - rect.height : edge == GM_INPUT_EDGE_BOTTOM ? fixed.y + fixed.height : fixed.y + offset;
}

void shift(Rects &rects, int64_t x, int64_t y) {
    for (Rect &rect : rects) {
        rect.x += x;
        rect.y += y;
    }
}

bool any_overlap(const Rects &first, const Rects &second) {
    return std::any_of(first.begin(), first.end(), [&](const Rect &a) {
        return std::any_of(second.begin(), second.end(), [&](const Rect &b) { return overlap(a, b); });
    });
}

// Moves `moving` further in that direction until it is clear of `fixed`. Every step passes one
// monitor for good, so it ends.
void push_out(Rects &moving, const Rects &fixed, uint32_t direction) {
    for (bool moved = true; moved;) {
        moved = false;
        for (size_t index = 0u; index < moving.size(); ++index) {
            for (const Rect &blocker : fixed) {
                const Rect &rect = moving[index];
                if (!overlap(rect, blocker)) {
                    continue;
                }
                switch (direction) {
                case GM_INPUT_EDGE_LEFT: shift(moving, blocker.x - rect.width - rect.x, 0); break;
                case GM_INPUT_EDGE_RIGHT: shift(moving, blocker.x + blocker.width - rect.x, 0); break;
                case GM_INPUT_EDGE_TOP: shift(moving, 0, blocker.y - rect.height - rect.y); break;
                default: shift(moving, 0, blocker.y + blocker.height - rect.y); break;
                }
                moved = true;
            }
        }
    }
}

Rect pointer_rect(const gm_monitor &monitor) { return {monitor.x, monitor.y, monitor.width, monitor.height}; }

int64_t to_pixels(int64_t value, const gm_monitor &monitor, uint32_t edge) {
    return vertical(edge) ? floor_divide(value * monitor.pixel_height, monitor.height)
                          : floor_divide(value * monitor.pixel_width, monitor.width);
}

// One computer's monitors in real pixels. Where their scale factors differ, each still touches
// the same neighbours on the same sides.
Rects draw(const gm_monitor *monitors, size_t count) {
    Rects result(count);
    std::vector<size_t> placed;
    const auto place = [&](size_t index, size_t by, uint32_t edge, int64_t offset) {
        attach(result[index], result[by], edge, offset);
        Rects moving{result[index]};
        Rects fixed;
        for (const size_t other : placed) {
            fixed.push_back(result[other]);
        }
        push_out(moving, fixed, edge);
        result[index] = moving[0];
        placed.push_back(index);
    };
    size_t main = 0u;
    for (size_t index = 0u; index < count; ++index) {
        result[index].width = monitors[index].pixel_width;
        result[index].height = monitors[index].pixel_height;
        if (monitors[index].main != 0u) {
            main = index;
        }
    }
    placed.push_back(main);
    while (placed.size() < count) {
        const auto waiting = [&](size_t index) { return std::find(placed.begin(), placed.end(), index) == placed.end(); };
        bool found = false;
        for (size_t by = 0u; by < placed.size() && !found; ++by) {
            const gm_monitor &fixed = monitors[placed[by]];
            for (size_t index = 0u; index < count && !found; ++index) {
                for (const uint32_t edge : kEdges) {
                    if (!waiting(index) || !touches(pointer_rect(fixed), edge, pointer_rect(monitors[index]))) {
                        continue;
                    }
                    const int64_t offset = along(pointer_rect(monitors[index]), edge).begin - along(pointer_rect(fixed), edge).begin;
                    // Measured on the monitor that it runs along, so that they still touch.
                    place(index, placed[by], edge, to_pixels(offset, offset >= 0 ? fixed : monitors[index], edge));
                    found = true;
                    break;
                }
            }
        }
        if (!found) { // It touches none, or only at a corner: put it on the side where it mostly is.
            size_t index = 0u;
            while (!waiting(index)) {
                ++index;
            }
            const Rect from = pointer_rect(monitors[main]);
            const Rect to = pointer_rect(monitors[index]);
            const int64_t x = 2 * (to.x - from.x) + to.width - from.width;
            const int64_t y = 2 * (to.y - from.y) + to.height - from.height;
            const uint32_t edge = std::abs(x) >= std::abs(y) ? (x < 0 ? GM_INPUT_EDGE_LEFT : GM_INPUT_EDGE_RIGHT)
                                                             : (y < 0 ? GM_INPUT_EDGE_TOP : GM_INPUT_EDGE_BOTTOM);
            place(index, main, edge, to_pixels(along(to, edge).begin - along(from, edge).begin, monitors[main], edge));
        }
    }
    return result;
}

std::optional<size_t> find(const gm_monitor *monitors, size_t count, uint32_t id) {
    for (size_t index = 0u; index < count; ++index) {
        if (monitors[index].id == id) {
            return index;
        }
    }
    return std::nullopt;
}

// The monitor that reaches furthest that way.
size_t outermost(const Rects &rects, uint32_t edge) {
    const auto reach = [edge](const Rect &rect) {
        switch (edge) {
        case GM_INPUT_EDGE_LEFT: return -rect.x;
        case GM_INPUT_EDGE_RIGHT: return rect.x + rect.width;
        case GM_INPUT_EDGE_TOP: return -rect.y;
        default: return rect.y + rect.height;
        }
    };
    size_t best = 0u;
    for (size_t index = 1u; index < rects.size(); ++index) {
        if (reach(rects[index]) > reach(rects[best])) {
            best = index;
        }
    }
    return best;
}

// At least a quarter of the shorter side touches.
int64_t touching_offset(int64_t offset, int64_t fixed_length, int64_t length) {
    const int64_t least = std::max<int64_t>(1, std::min(fixed_length, length) / 4);
    return std::clamp(offset, least - length, fixed_length - least);
}

struct Desk {
    Rects own;
    Rects other;
};

Desk arrange(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, const gm_desk_place &place) {
    Desk desk{draw(own, own_count), draw(other, other_count)};
    const auto own_found = find(own, own_count, place.monitor);
    const auto other_found = find(other, other_count, place.other_monitor);
    const size_t fixed = own_found.value_or(outermost(desk.own, place.edge));
    const size_t moving = other_found.value_or(outermost(desk.other, opposite(place.edge)));
    const Range fixed_side = along(desk.own[fixed], place.edge);
    const Range moving_side = along(desk.other[moving], place.edge);
    const int64_t fixed_length = fixed_side.end - fixed_side.begin;
    const int64_t moving_length = moving_side.end - moving_side.begin;
    int64_t offset = place.offset;
    if (!own_found || !other_found || offset >= fixed_length || offset <= -moving_length) {
        offset = touching_offset(offset, fixed_length, moving_length);
    }
    Rect target = desk.other[moving];
    attach(target, desk.own[fixed], place.edge, offset);
    shift(desk.other, target.x - desk.other[moving].x, target.y - desk.other[moving].y);
    push_out(desk.other, desk.own, place.edge);
    return desk;
}

// The part of an edge that belongs to one of the monitors beyond it, in positions.
std::optional<Range> part_of(const Rect &rect, uint32_t edge, const Rects &beyond, size_t wanted) {
    if (!touches(rect, edge, beyond[wanted])) {
        return std::nullopt;
    }
    const Range side = along(rect, edge);
    const Range mine = along(beyond[wanted], edge);
    // A gap between two neighbours is shared halfway, and the ends of the edge are never dead.
    int64_t begin = side.begin;
    int64_t end = side.end;
    for (size_t index = 0u; index < beyond.size(); ++index) {
        if (index == wanted || !touches(rect, edge, beyond[index])) {
            continue;
        }
        const Range its = along(beyond[index], edge);
        if (its.begin < mine.begin) {
            begin = std::max(begin, floor_divide(its.end + mine.begin, 2));
        } else {
            end = std::min(end, floor_divide(mine.end + its.begin, 2));
        }
    }
    const int64_t length = side.end - side.begin;
    const Range part{(begin - side.begin) * kFull / length, (end - side.begin) * kFull / length};
    return part.begin < part.end ? std::optional(part) : std::nullopt;
}

// What is left of an edge where this computer has a monitor of its own beyond it. Its system
// decides that, so it goes by the pointer's coordinates.
std::vector<Range> without_neighbours(const gm_monitor *monitors, size_t count, size_t index, uint32_t edge, Range part) {
    std::vector<Range> parts{part};
    const Rect rect = pointer_rect(monitors[index]);
    const Range side = along(rect, edge);
    const int64_t length = side.end - side.begin;
    for (size_t other = 0u; other < count; ++other) {
        const Rect neighbour = pointer_rect(monitors[other]);
        if (other == index || !touches(rect, edge, neighbour)) {
            continue;
        }
        const Range covered = along(neighbour, edge);
        const int64_t begin = std::max<int64_t>(0, (covered.begin - side.begin) * kFull / length);
        const int64_t end = std::min(kFull, ((covered.end - side.begin) * kFull + length - 1) / length);
        std::vector<Range> rest;
        for (const Range &open : parts) {
            if (open.begin < std::min(open.end, begin)) {
                rest.push_back({open.begin, std::min(open.end, begin)});
            }
            if (std::max(open.begin, end) < open.end) {
                rest.push_back({std::max(open.begin, end), open.end});
            }
        }
        parts = rest;
    }
    return parts;
}

// From an inclusive range to another.
int64_t scale(int64_t value, int64_t first, int64_t last, int64_t to_first, int64_t to_last) {
    if (first == last) {
        return (to_first + to_last) / 2;
    }
    return to_first + ((value - first) * (to_last - to_first) + (last - first) / 2) / (last - first);
}

bool valid_monitor(const gm_monitor &m) {
    const auto side = [](uint32_t points, uint32_t pixels) {
        return points >= 1u && points <= 0xFFFFu && pixels >= 1u && pixels <= 0xFFFFu && points <= pixels * 8u && pixels <= points * 8u;
    };
    const auto position = [](int32_t value) { return value >= -GM_MONITOR_MAX_POSITION && value <= GM_MONITOR_MAX_POSITION; };
    return m.id != 0u && m.main <= 1u && position(m.x) && position(m.y) && side(m.width, m.pixel_width) && side(m.height, m.pixel_height);
}

bool valid_place(const gm_desk_place &p) {
    return p.edge >= GM_INPUT_EDGE_LEFT && p.edge <= GM_INPUT_EDGE_BOTTOM && p.monitor != 0u && p.other_monitor != 0u &&
           p.offset >= -GM_MONITOR_MAX_POSITION && p.offset <= GM_MONITOR_MAX_POSITION;
}

bool valid_lists(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count) {
    return gm_desk_validate_monitors(own, own_count) == GM_OK && gm_desk_validate_monitors(other, other_count) == GM_OK;
}

}

gm_status gm_desk_validate_monitors(const gm_monitor *monitors, size_t count) {
    if (monitors == nullptr || count == 0u || count > GM_MAX_MONITORS) {
        return GM_BAD_ARGUMENT;
    }
    size_t mains = 0u;
    for (size_t index = 0u; index < count; ++index) {
        if (!valid_monitor(monitors[index]) || *find(monitors, count, monitors[index].id) != index) {
            return GM_BAD_ARGUMENT;
        }
        mains += monitors[index].main;
    }
    return mains == 1u ? GM_OK : GM_BAD_ARGUMENT;
}

gm_status gm_desk_validate_place(const gm_desk_place *place) {
    return place != nullptr && valid_place(*place) ? GM_OK : GM_BAD_ARGUMENT;
}

gm_status gm_desk_flip_place(const gm_desk_place *place, gm_desk_place *out_place) {
    if (place == nullptr || out_place == nullptr || !valid_place(*place)) {
        return GM_BAD_ARGUMENT;
    }
    *out_place = gm_desk_place{place->revision, opposite(place->edge), place->other_monitor, place->monitor, -place->offset};
    return GM_OK;
}

gm_status gm_desk_default_place(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count,
                                uint32_t own_is_client, gm_desk_place *out_place) {
    if (out_place == nullptr || !valid_lists(own, own_count, other, other_count)) {
        return GM_BAD_ARGUMENT;
    }
    // The server stands to the right of the client, with their tops level.
    const uint32_t edge = own_is_client != 0u ? GM_INPUT_EDGE_RIGHT : GM_INPUT_EDGE_LEFT;
    *out_place = gm_desk_place{0u, edge, own[outermost(draw(own, own_count), edge)].id,
                               other[outermost(draw(other, other_count), opposite(edge))].id, 0};
    return GM_OK;
}

gm_status gm_desk_layout(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count,
                         const gm_desk_place *place, gm_desk_rect *out_own, gm_desk_rect *out_other) {
    if (place == nullptr || out_own == nullptr || out_other == nullptr || !valid_place(*place) ||
        !valid_lists(own, own_count, other, other_count)) {
        return GM_BAD_ARGUMENT;
    }
    const Desk desk = arrange(own, own_count, other, other_count, *place);
    const auto write = [](const Rects &rects, gm_desk_rect *output) {
        for (const Rect &rect : rects) {
            *output++ = gm_desk_rect{static_cast<int32_t>(rect.x), static_cast<int32_t>(rect.y), static_cast<uint32_t>(rect.width),
                                     static_cast<uint32_t>(rect.height)};
        }
    };
    write(desk.own, out_own);
    write(desk.other, out_other);
    return GM_OK;
}

gm_status gm_desk_drop(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, int32_t x, int32_t y,
                       uint32_t revision, gm_desk_place *out_place) {
    const auto far = [](int32_t value) { return value < -(1 << 24) || value > 1 << 24; };
    if (out_place == nullptr || far(x) || far(y) || !valid_lists(own, own_count, other, other_count)) {
        return GM_BAD_ARGUMENT;
    }
    const Rects fixed = draw(own, own_count);
    const Rects original = draw(other, other_count);
    int64_t left = original[0].x;
    int64_t top = original[0].y;
    for (const Rect &rect : original) {
        left = std::min(left, rect.x);
        top = std::min(top, rect.y);
    }
    Rects wanted = original;
    shift(wanted, x - left, y - top);
    int64_t nearest = std::numeric_limits<int64_t>::max();
    for (size_t by = 0u; by < fixed.size(); ++by) {
        for (size_t index = 0u; index < wanted.size(); ++index) {
            for (const uint32_t edge : kEdges) {
                const Range side = along(fixed[by], edge);
                const Range moving = along(wanted[index], edge);
                const int64_t length = side.end - side.begin;
                const int64_t moving_length = moving.end - moving.begin;
                int64_t offset = touching_offset(moving.begin - side.begin, length, moving_length);
                // Ends that are nearly level become level.
                const int64_t close = std::min(length, moving_length) / 20;
                if (std::abs(offset) <= close) {
                    offset = 0;
                } else if (std::abs(offset + moving_length - length) <= close) {
                    offset = length - moving_length;
                }
                Rect target = wanted[index];
                attach(target, fixed[by], edge, offset);
                const int64_t dx = target.x - wanted[index].x;
                const int64_t dy = target.y - wanted[index].y;
                Rects moved = wanted;
                shift(moved, dx, dy);
                if (dx * dx + dy * dy < nearest && !any_overlap(moved, fixed)) {
                    nearest = dx * dx + dy * dy;
                    *out_place = gm_desk_place{revision, edge, own[by].id, other[index].id, static_cast<int32_t>(offset)};
                }
            }
        }
    }
    return GM_OK; // The outermost monitors always leave at least one way.
}

gm_status gm_desk_crossings(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count,
                            const gm_desk_place *place, gm_desk_crossing *out_crossings, size_t capacity, size_t *out_count) {
    if (out_count == nullptr || (out_crossings == nullptr && capacity != 0u)) {
        return GM_BAD_ARGUMENT;
    }
    *out_count = 0u;
    if (place == nullptr || !valid_place(*place) || !valid_lists(own, own_count, other, other_count)) {
        return GM_BAD_ARGUMENT;
    }
    const Desk desk = arrange(own, own_count, other, other_count, *place);
    for (size_t from = 0u; from < own_count; ++from) {
        for (const uint32_t edge : kEdges) {
            for (size_t to = 0u; to < other_count; ++to) {
                const auto here = part_of(desk.own[from], edge, desk.other, to);
                const auto there = part_of(desk.other[to], opposite(edge), desk.own, from);
                if (!here || !there) {
                    continue;
                }
                for (const Range &open : without_neighbours(own, own_count, from, edge, *here)) {
                    if (*out_count == capacity) {
                        return GM_BUFFER_TOO_SMALL;
                    }
                    const auto arrive = [&](int64_t position) {
                        return static_cast<uint32_t>(scale(position, here->begin, here->end - 1, there->begin, there->end - 1));
                    };
                    out_crossings[(*out_count)++] =
                        gm_desk_crossing{own[from].id, edge, static_cast<uint32_t>(open.begin), static_cast<uint32_t>(open.end - 1),
                                         other[to].id, opposite(edge), arrive(open.begin), arrive(open.end - 1)};
                }
            }
        }
    }
    return GM_OK;
}

gm_status gm_desk_cross(const gm_desk_crossing *crossings, size_t count, uint32_t monitor, uint32_t edge, uint32_t position,
                        gm_desk_arrival *out_arrival) {
    if (out_arrival == nullptr || (crossings == nullptr && count != 0u)) {
        return GM_BAD_ARGUMENT;
    }
    *out_arrival = gm_desk_arrival{};
    for (size_t index = 0u; index < count; ++index) {
        const gm_desk_crossing &c = crossings[index];
        if (c.monitor == monitor && c.edge == edge && position >= c.first && position <= c.last) {
            *out_arrival = gm_desk_arrival{c.to_monitor, c.to_edge,
                                           static_cast<uint32_t>(scale(position, c.first, c.last, c.to_first, c.to_last))};
            break;
        }
    }
    return GM_OK;
}
