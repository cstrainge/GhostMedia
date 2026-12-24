#include "route_picture.h"

#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace Gdiplus { // Its headers expect these.
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace ghostmedia::win {
namespace {

std::wstring wide(const std::string &text) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
    return result;
}

bool same(const gm_route_port &a, const gm_route_port &b) {
    return a.member == b.member && a.kind == b.kind && a.part == b.part && a.device == b.device;
}

const wchar_t *kind_name(uint32_t kind) {
    switch (kind) {
    case GM_GROUP_SOUND: return L"Sound";
    case GM_GROUP_MICROPHONE: return L"Microphone";
    case GM_GROUP_CAMERA: return L"Camera";
    case GM_GROUP_INPUT: return L"Mouse and keyboard";
    case GM_GROUP_CLIPBOARD: return L"Clipboard";
    default: return L"Screen";
    }
}

Gdiplus::Color kind_color(uint32_t kind) {
    switch (kind) {
    case GM_GROUP_SOUND: return {255, 46, 110, 214};
    case GM_GROUP_MICROPHONE: return {255, 196, 64, 92};
    case GM_GROUP_CAMERA: return {255, 126, 76, 190};
    case GM_GROUP_INPUT: return {255, 24, 134, 110};
    case GM_GROUP_CLIPBOARD: return {255, 176, 106, 16};
    default: return {255, 90, 90, 100};
    }
}

const Gdiplus::Color kWaiting(255, 158, 158, 168);

void round_box(Gdiplus::GraphicsPath &path, const RECT &area, int radius) {
    const int size = radius * 2;
    const int width = area.right - area.left, height = area.bottom - area.top;
    path.AddArc(static_cast<INT>(area.left), static_cast<INT>(area.top), size, size, 180.0f, 90.0f);
    path.AddArc(static_cast<INT>(area.left) + width - size, static_cast<INT>(area.top), size, size, 270.0f, 90.0f);
    path.AddArc(static_cast<INT>(area.left) + width - size, static_cast<INT>(area.top) + height - size, size, size, 0.0f, 90.0f);
    path.AddArc(static_cast<INT>(area.left), static_cast<INT>(area.top) + height - size, size, size, 90.0f, 90.0f);
    path.CloseFigure();
}

}

RoutePicture::RoutePicture(Membership::View view) : view_(std::move(view)) {
    if (!view_.group || view_.members.size() != view_.group->config().member_count) {
        view_.group = nullptr;
        return;
    }
    known_ = view_.known();
    for (uint32_t member = 0u; member < view_.group->config().member_count; ++member) {
        add_ports(member);
    }
    add_lines();
}

std::wstring RoutePicture::name(uint32_t member) const {
    return view_.group && member < view_.group->config().member_count ? wide(view_.group->config().members[member].label) : std::wstring(L"the other computer");
}

bool RoutePicture::own(uint32_t member) const {
    return std::equal(view_.own.begin(), view_.own.end(), view_.group->config().members[member].public_key);
}

void RoutePicture::add_ports(uint32_t member) {
    const Membership::Known &known = view_.members[member];
    const auto add = [&](uint32_t kind, uint32_t part, uint64_t device, const std::wstring &label, bool left) {
        Port made;
        made.port = {member, kind, part, device};
        made.label = label;
        made.left = left;
        uint32_t state = GM_MEMBER_DEVICE_READY;
        if (kind == GM_GROUP_CLIPBOARD) {
            state = known.devices.clipboard_state;
        } else if (kind == GM_GROUP_INPUT && part == GM_MEMBER_USES) {
            state = known.devices.input_state;
        } else if (device != 0u) {
            for (const gm_member_device &each : known.devices.devices) {
                state = each.id == device ? each.state : state;
            }
        }
        made.state = !known.reached                              ? GM_ROUTE_AWAY
                     : !known.listed                             ? GM_ROUTE_UNKNOWN
                     : state == GM_MEMBER_DEVICE_STOPPED         ? GM_ROUTE_STOPPED
                     : state == GM_MEMBER_DEVICE_NOT_PERMITTED   ? GM_ROUTE_NOT_PERMITTED
                     : state == GM_MEMBER_DEVICE_MISSING         ? GM_ROUTE_MISSING
                                                                 : GM_ROUTE_READY;
        ports_.push_back(std::move(made));
    };
    for (const uint32_t kind : {GM_GROUP_SOUND, GM_GROUP_MICROPHONE, GM_GROUP_CAMERA}) {
        for (const gm_member_device &each : known.devices.devices) {
            if (each.kind == static_cast<uint32_t>(kind)) {
                add(each.kind, each.part, each.id, wide(each.label), each.part == GM_MEMBER_PROVIDES);
            }
        }
    }
    add(GM_GROUP_INPUT, GM_MEMBER_PROVIDES, 0u, L"Mouse and keyboard", true);
    add(GM_GROUP_INPUT, GM_MEMBER_USES, 0u, L"Mouse and keyboard", false);
    add(GM_GROUP_CLIPBOARD, 0u, 0u, L"Clipboard (both ways)", true);
}

// A device that only a route knows, because its computer is away or has lost it, gets a port too.
size_t RoutePicture::port_index(const gm_route_port &wanted) {
    const auto found = std::find_if(ports_.begin(), ports_.end(), [&](const Port &each) { return same(each.port, wanted); });
    if (found != ports_.end()) {
        return static_cast<size_t>(found - ports_.begin());
    }
    Port made;
    made.port = wanted;
    made.label = kind_name(wanted.kind);
    made.left = wanted.part == GM_MEMBER_PROVIDES;
    const Membership::Known &known = view_.members[wanted.member];
    made.state = !known.reached ? GM_ROUTE_AWAY : !known.listed ? GM_ROUTE_UNKNOWN : GM_ROUTE_MISSING;
    ports_.push_back(std::move(made));
    return ports_.size() - 1u;
}

std::wstring RoutePicture::in_words(uint32_t state, uint32_t member) const {
    switch (state) {
    case GM_ROUTE_READY: return L"ready";
    case GM_ROUTE_STOPPED: return L"stopped on " + name(member);
    case GM_ROUTE_NOT_PERMITTED: return L"needs a permission on " + name(member);
    case GM_ROUTE_MISSING: return L"the device is missing on " + name(member);
    case GM_ROUTE_UNKNOWN: return L"waiting for " + name(member);
    default: return name(member) + L" is away";
    }
}

void RoutePicture::add_lines() {
    const gm_group_config &config = view_.group->config();
    const auto state_of = [&](const gm_group_route &route, uint32_t &member) {
        uint32_t state = GM_ROUTE_UNKNOWN;
        member = GM_GROUP_NOBODY;
        (void)gm_route_state(&config, known_.data(), known_.size(), &route, &state, &member);
        return state;
    };
    std::vector<gm_group_route> sharing;
    for (size_t index = 0u; index < config.route_count; ++index) {
        const gm_group_route &route = config.routes[index];
        if (route.kind == GM_GROUP_CLIPBOARD) {
            sharing.push_back(route);
            continue;
        }
        Line line;
        line.routes = {route};
        line.from = port_index({route.from, route.kind, GM_MEMBER_PROVIDES, route.from_device});
        line.to = port_index({route.to, route.kind, GM_MEMBER_USES, route.to_device});
        uint32_t member = 0u;
        line.state = state_of(route, member);
        const bool input = route.kind == GM_GROUP_INPUT;
        line.text = std::wstring(kind_name(route.kind)) + L": " + name(route.from) + (input ? L" controls " : L", " + ports_[line.from].label + L", to ") +
                    name(route.to) + (input ? L"" : L", " + ports_[line.to].label) + L" (" + in_words(line.state, member) + L")";
        lines_.push_back(std::move(line));
    }
    // All computers that share their clipboard have the same one. The picture joins one to each of the
    // others: this computer, or one that is there, so that a computer that is away hides nothing.
    const auto rank = [&](const gm_group_route &route) { return own(route.from) ? 0 : view_.members[route.from].reached ? 1 : 2; };
    std::stable_sort(sharing.begin(), sharing.end(), [&](const gm_group_route &a, const gm_group_route &b) { return rank(a) < rank(b); });
    for (size_t index = 1u; index < sharing.size(); ++index) {
        Line line;
        line.routes = {sharing[index]};
        if (sharing.size() == 2u) {
            line.routes.push_back(sharing[0]); // One alone shares with nobody.
        }
        const auto find = [&](uint32_t member) {
            return static_cast<size_t>(std::find_if(ports_.begin(), ports_.end(), [&](const Port &each) {
                return each.port.kind == GM_GROUP_CLIPBOARD && each.port.member == member;
            }) - ports_.begin());
        };
        line.from = find(sharing[0].from);
        line.to = find(sharing[index].from);
        uint32_t first = 0u, second = 0u;
        const uint32_t own = state_of(sharing[0], first), other = state_of(sharing[index], second);
        line.state = std::max(own, other);
        line.text = L"Clipboard: " + name(sharing[0].from) + L" and " + name(sharing[index].from) + L" (" +
                    in_words(line.state, own >= other ? first : second) + L")";
        lines_.push_back(std::move(line));
    }
}

std::wstring RoutePicture::describe(const Port &port) const {
    const std::wstring computer = name(port.port.member);
    if (port.port.kind == GM_GROUP_INPUT || port.port.kind == GM_GROUP_CLIPBOARD) {
        return computer + L": " + kind_name(port.port.kind);
    }
    return computer + L": " + port.label + L" (" + kind_name(port.port.kind) + L")";
}

gm_route_edit RoutePicture::join(size_t a, size_t b, std::optional<size_t> moved) const {
    gm_route_edit edit{};
    if (!view_.group) {
        return edit;
    }
    gm_group_config config = view_.group->config();
    std::vector<gm_group_route> others;
    if (moved) {
        const std::vector<gm_group_route> &gone = lines_[*moved].routes;
        std::copy_if(config.routes, config.routes + config.route_count, std::back_inserter(others), [&](const gm_group_route &each) {
            return std::none_of(gone.begin(), gone.end(), [&](const gm_group_route &other) {
                return each.kind == other.kind && each.from == other.from && each.to == other.to && each.from_device == other.from_device &&
                       each.to_device == other.to_device;
            });
        });
        config.routes = others.data();
        config.route_count = others.size();
    }
    if (a >= ports_.size() || b >= ports_.size() ||
        gm_route_join(&config, known_.data(), known_.size(), &ports_[a].port, &ports_[b].port, &edit) != GM_OK) {
        return {}; // A device that is gone takes no new connections.
    }
    return edit;
}

std::wstring RoutePicture::remark(const gm_route_edit &edit) const {
    switch (edit.verdict) {
    case GM_ROUTE_FITS: return L"";
    case GM_ROUTE_REPLACES: return L"This replaces the connection from " + name(edit.remove.from) + L".";
    case GM_ROUTE_EXISTS: return L"These are connected already.";
    case GM_ROUTE_OTHER_KIND: return L"These are two different kinds of device.";
    case GM_ROUTE_SAME_SIDE: return L"Connect something that one computer sends with something that another receives.";
    case GM_ROUTE_SAME_COMPUTER: return L"Both of these are on the same computer.";
    case GM_ROUTE_FULL: return L"The group has as many connections as it can hold.";
    default: return L"This device is not there at the moment.";
    }
}

int RoutePicture::lay_out(int width, UINT dpi) {
    dpi_ = dpi;
    const auto scaled = [&](int value) { return MulDiv(value, static_cast<int>(dpi), 96); };
    cards_.clear();
    const int margin = scaled(16), inside = scaled(14), row = scaled(36), pill = scaled(28);
    const int column = std::clamp((width - 2 * margin - 2 * inside - scaled(120)) / 2, scaled(100), scaled(280));
    int top = scaled(4);
    std::vector<uint32_t> order; // This computer first.
    for (uint32_t member = 0u; view_.group && member < view_.group->config().member_count; ++member) {
        order.insert(own(member) ? order.begin() : order.end(), member);
    }
    for (const uint32_t member : order) {
        const int first = top + scaled(64); // Below its name and the two headings.
        int left_rows = 0, right_rows = 0;
        for (Port &each : ports_) {
            if (each.port.member == member) {
                const int at = first + row * (each.left ? left_rows++ : right_rows++);
                const int x = each.left ? margin + inside : width - margin - inside - column;
                each.area = {x, at, x + column, at + pill};
            }
        }
        const int bottom = first + row * std::max(left_rows, right_rows) + scaled(6);
        cards_.push_back({{margin, top, width - margin, bottom}, member});
        top = bottom + scaled(12);
    }
    return top;
}

std::optional<size_t> RoutePicture::port_at(POINT at) const {
    for (size_t index = 0u; index < ports_.size(); ++index) {
        RECT area = ports_[index].area; // With all of its dot, which stands out.
        (ports_[index].left ? area.right : area.left) += MulDiv(ports_[index].left ? 9 : -9, static_cast<int>(dpi_), 96);
        if (PtInRect(&area, at)) {
            return index;
        }
    }
    return std::nullopt;
}

POINT RoutePicture::end_of(size_t port) const {
    const RECT &area = ports_[port].area;
    return {ports_[port].left ? area.right : area.left, (area.top + area.bottom) / 2};
}

std::vector<POINT> RoutePicture::curve(POINT from, POINT to, bool bracket) const {
    const LONG reach = std::max<LONG>(std::abs(to.x - from.x) / 2, MulDiv(bracket ? 90 : 30, static_cast<int>(dpi_), 96));
    return {from, {from.x + reach, from.y}, {bracket ? to.x + reach : to.x - reach, to.y}, to};
}

std::vector<POINT> RoutePicture::curve(const Line &line) const {
    return curve(end_of(line.from), end_of(line.to), ports_[line.to].left);
}

std::optional<size_t> RoutePicture::line_at(POINT at) const {
    const double near_enough = MulDiv(7, static_cast<int>(dpi_), 96);
    double best = near_enough;
    std::optional<size_t> found;
    for (size_t index = 0u; index < lines_.size(); ++index) {
        const std::vector<POINT> points = curve(lines_[index]);
        double last_x = points[0].x, last_y = points[0].y;
        for (int step = 1; step <= 40; ++step) {
            const double t = step / 40.0, u = 1.0 - t;
            const double a = u * u * u, b = 3.0 * u * u * t, c = 3.0 * u * t * t, d = t * t * t;
            const double x = a * points[0].x + b * points[1].x + c * points[2].x + d * points[3].x;
            const double y = a * points[0].y + b * points[1].y + c * points[2].y + d * points[3].y;
            const double dx = x - last_x, dy = y - last_y, length = dx * dx + dy * dy;
            const double part = length == 0.0 ? 0.0 : std::clamp(((at.x - last_x) * dx + (at.y - last_y) * dy) / length, 0.0, 1.0);
            const double distance = std::hypot(at.x - last_x - part * dx, at.y - last_y - part * dy);
            if (distance < best) {
                best = distance;
                found = index;
            }
            last_x = x;
            last_y = y;
        }
    }
    return found;
}

std::optional<size_t> RoutePicture::grip_at(POINT at, std::optional<size_t> preferred) const {
    const std::optional<size_t> port = port_at(at);
    if (!port) {
        return line_at(at);
    }
    const POINT dot = end_of(*port);
    if ((ports_[*port].left && ports_[*port].port.kind != GM_GROUP_CLIPBOARD) || std::hypot(at.x - dot.x, at.y - dot.y) > MulDiv(12, static_cast<int>(dpi_), 96)) {
        return std::nullopt; // One device can provide to many, so its dot starts another line.
    }
    std::optional<size_t> found;
    for (size_t index = 0u; index < lines_.size(); ++index) {
        if (lines_[index].to == *port && (!found || preferred == index)) {
            found = index;
        }
    }
    return found;
}

size_t RoutePicture::loose_end(size_t line, POINT at) const {
    const POINT from = end_of(lines_[line].from), to = end_of(lines_[line].to);
    return std::hypot(at.x - from.x, at.y - from.y) < std::hypot(at.x - to.x, at.y - to.y) ? lines_[line].from : lines_[line].to;
}

void RoutePicture::draw(HDC target, const Drawing &how, HFONT text, HFONT heading) const {
    const auto scaled = [&](int value) { return MulDiv(value, static_cast<int>(dpi_), 96); };
    std::vector<bool> fits(ports_.size(), true);
    if (how.dragged) {
        for (size_t index = 0u; index < ports_.size(); ++index) {
            fits[index] = index == *how.dragged || join(*how.dragged, index, how.moved).add_count != 0u;
        }
    }
    SetViewportOrgEx(target, 0, -how.scroll, nullptr);
    {
        using namespace Gdiplus;
        Graphics graphics(target);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        const Pen border(Color(255, 214, 214, 222), 1.0f);
        const SolidBrush card(Color(255, 255, 255, 255)), pill(Color(255, 240, 241, 246)), lit(Color(255, 222, 234, 255));
        for (const Card &each : cards_) {
            GraphicsPath path;
            round_box(path, each.area, scaled(8));
            graphics.FillPath(&card, &path);
            graphics.DrawPath(&border, &path);
        }
        const auto line = [&](const std::vector<POINT> &at, const Color &color, float width, bool waiting) {
            Pen pen(color, width);
            if (waiting) {
                pen.SetDashStyle(DashStyleDash);
            }
            graphics.DrawBezier(&pen, static_cast<INT>(at[0].x), static_cast<INT>(at[0].y), static_cast<INT>(at[1].x), static_cast<INT>(at[1].y),
                                static_cast<INT>(at[2].x), static_cast<INT>(at[2].y), static_cast<INT>(at[3].x), static_cast<INT>(at[3].y));
        };
        // Every line ends level, so its arrow lies flat, with the tip at the edge of the dot.
        const auto arrow = [&](POINT end, bool to_right, const Color &color, int size) {
            const int back = to_right ? -1 : 1;
            const int tip = static_cast<int>(end.x) + back * scaled(5), y = static_cast<int>(end.y);
            const Point corners[]{{tip, y}, {tip + back * size, y - size * 3 / 5}, {tip + back * size, y + size * 3 / 5}};
            const SolidBrush fill(color);
            graphics.FillPolygon(&fill, corners, 3);
        };
        for (size_t index = 0u; index < lines_.size(); ++index) {
            if (how.moved == index) {
                continue; // It hangs on the mouse.
            }
            const Line &each = lines_[index];
            const bool selected = how.selected == index;
            const bool ready = each.state == GM_ROUTE_READY;
            const Color color = ready ? kind_color(ports_[each.from].port.kind) : kWaiting;
            const int size = scaled(selected ? 18 : 13);
            line(curve(each), color, static_cast<float>(scaled(selected ? 5 : 2)), !ready);
            arrow(end_of(each.to), !ports_[each.to].left, color, size);
            if (ports_[each.to].left) { // A clipboard goes both ways.
                arrow(end_of(each.from), false, color, size);
            }
        }
        for (size_t index = 0u; index < ports_.size(); ++index) {
            const Port &each = ports_[index];
            GraphicsPath path;
            round_box(path, each.area, scaled(6));
            graphics.FillPath(how.dragged && fits[index] ? &lit : &pill, &path);
            const SolidBrush dot(each.state == GM_ROUTE_READY && fits[index] ? kind_color(each.port.kind) : kWaiting);
            const POINT end = end_of(index);
            const int size = scaled(10);
            graphics.FillEllipse(&dot, static_cast<INT>(end.x) - size / 2, static_cast<INT>(end.y) - size / 2, size, size);
        }
        if (how.dragged) {
            const POINT start = end_of(*how.dragged);
            const bool left = ports_[*how.dragged].left;
            const Color color = kind_color(ports_[*how.dragged].port.kind);
            line(curve(left ? start : how.mouse, left ? how.mouse : start, false), color, static_cast<float>(scaled(3)), false);
            arrow(left ? how.mouse : start, true, color, scaled(15));
            if (ports_[*how.dragged].port.kind == GM_GROUP_CLIPBOARD) {
                arrow(start, false, color, scaled(15));
            }
        }
    }
    const HGDIOBJ before = SelectObject(target, heading);
    SetBkMode(target, TRANSPARENT);
    for (const Card &each : cards_) {
        const Membership::Known &known = view_.members[each.member];
        std::wstring title = name(each.member);
        const gm_group_member &member = view_.group->config().members[each.member];
        if (own(each.member)) {
            title += L"  (this computer)";
        }
        title += member.role == GM_GROUP_HUB ? L"  \u2022  hub" : L"";
        title += !known.reached ? L"  \u2022  away" : L"";
        SetTextColor(target, known.reached ? RGB(28, 28, 32) : RGB(110, 110, 118));
        RECT where{each.area.left + scaled(14), each.area.top + scaled(6), each.area.right - scaled(14), each.area.top + scaled(36)};
        DrawTextW(target, title.c_str(), static_cast<int>(title.size()), &where, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(target, text);
    SetTextColor(target, RGB(96, 96, 106));
    for (const Card &each : cards_) {
        const int inside = scaled(14), middle = (each.area.left + each.area.right) / 2;
        const std::wstring sends = L"What " + name(each.member) + L" sends", receives = L"What " + name(each.member) + L" receives";
        RECT left{each.area.left + inside, each.area.top + scaled(36), middle, each.area.top + scaled(60)};
        RECT right{middle, left.top, each.area.right - inside, left.bottom};
        DrawTextW(target, sends.c_str(), static_cast<int>(sends.size()), &left, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        DrawTextW(target, receives.c_str(), static_cast<int>(receives.size()), &right, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    for (size_t index = 0u; index < ports_.size(); ++index) {
        const Port &each = ports_[index];
        std::wstring label = each.label;
        label += each.state == GM_ROUTE_STOPPED         ? L" \u2013 stopped"
                 : each.state == GM_ROUTE_NOT_PERMITTED ? L" \u2013 needs permission"
                 : each.state == GM_ROUTE_MISSING       ? L" \u2013 missing"
                                                        : L"";
        SetTextColor(target, each.state == GM_ROUTE_READY && fits[index] ? RGB(28, 28, 32) : RGB(110, 110, 118));
        RECT where{each.area.left + scaled(12), each.area.top, each.area.right - scaled(12), each.area.bottom};
        DrawTextW(target, label.c_str(), static_cast<int>(label.size()), &where,
                  (each.left ? DT_LEFT : DT_RIGHT) | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(target, before);
    SetViewportOrgEx(target, 0, 0, nullptr);
}

}
