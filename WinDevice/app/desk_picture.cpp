#include "desk_picture.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr COLORREF kOwn = RGB(84, 76, 196);
constexpr COLORREF kOther = RGB(0, 121, 107);
constexpr COLORREF kOffline = RGB(117, 117, 122);
constexpr COLORREF kCrossing = RGB(255, 176, 32);
constexpr COLORREF kTarget = RGB(60, 60, 67);

struct Box {
    int64_t left, top, right, bottom;
};

Box around(const std::vector<gm_desk_rect> &rects) {
    Box box{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
    for (const gm_desk_rect &rect : rects) {
        box.left = std::min<int64_t>(box.left, rect.x);
        box.top = std::min<int64_t>(box.top, rect.y);
        box.right = std::max<int64_t>(box.right, int64_t{rect.x} + rect.width);
        box.bottom = std::max<int64_t>(box.bottom, int64_t{rect.y} + rect.height);
    }
    return box;
}

// Selects a GDI object for as long as it exists, then deletes it.
class Selected {
public:
    Selected(HDC target, HGDIOBJ object) : target_(target), object_(object), before_(SelectObject(target, object)) {}
    ~Selected() {
        SelectObject(target_, before_);
        DeleteObject(object_);
    }
    Selected(const Selected &) = delete;
    Selected &operator=(const Selected &) = delete;

private:
    HDC target_;
    HGDIOBJ object_;
    HGDIOBJ before_;
};

HFONT font(int height, int weight) {
    return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

}

DeskPicture::DeskPicture(Scene scene, const RECT &area) : scene_(std::move(scene)), own_(scene_.own.size()), other_(scene_.other.size()) {
    const auto &own = scene_.own;
    const auto &other = scene_.other;
    if (scene_.place) {
        place_ = *scene_.place;
    } else if (gm_desk_default_place(own.data(), own.size(), other.data(), other.size(), 1u, &place_) != GM_OK) {
        throw std::invalid_argument("the monitors cannot be drawn");
    }
    if (gm_desk_layout(own.data(), own.size(), other.data(), other.size(), &place_, own_.data(), other_.data()) != GM_OK) {
        throw std::invalid_argument("the monitors cannot be drawn");
    }
    // Leave room for the other computer on every side, so that nothing changes size in a drag.
    const Box mine = around(own_), its = around(other_);
    const double width = static_cast<double>(mine.right - mine.left + 2 * (its.right - its.left));
    const double height = static_cast<double>(mine.bottom - mine.top + 2 * (its.bottom - its.top));
    scale_ = std::min((area.right - area.left) / width, (area.bottom - area.top) / height);
    left_ = (area.left + area.right) / 2.0 - scale_ * static_cast<double>(mine.left + mine.right) / 2.0;
    top_ = (area.top + area.bottom) / 2.0 - scale_ * static_cast<double>(mine.top + mine.bottom) / 2.0;
}

RECT DeskPicture::on_screen(const gm_desk_rect &rect, POINT moved) const {
    const auto at = [this](double start, double value) { return static_cast<LONG>(std::lround(start + scale_ * value)); };
    return {at(left_, rect.x) + moved.x, at(top_, rect.y) + moved.y, at(left_, static_cast<double>(rect.x) + rect.width) + moved.x,
            at(top_, static_cast<double>(rect.y) + rect.height) + moved.y};
}

bool DeskPicture::over_other(POINT at) const {
    return std::any_of(other_.begin(), other_.end(), [&](const gm_desk_rect &rect) {
        const RECT area = on_screen(rect);
        return PtInRect(&area, at) != FALSE;
    });
}

gm_desk_place DeskPicture::dropped(int dx, int dy) const {
    constexpr double kFar = 1 << 23;
    const Box box = around(other_);
    const auto to = [&](int64_t from, int moved) {
        return static_cast<int32_t>(std::clamp(static_cast<double>(from) + moved / scale_, -kFar, kFar));
    };
    gm_desk_place result = place_;
    (void)gm_desk_drop(scene_.own.data(), scene_.own.size(), scene_.other.data(), scene_.other.size(), to(box.left, dx), to(box.top, dy),
                       place_.revision, &result); // If it fails, the place stays.
    return result;
}

gm_desk_place DeskPicture::beside(uint32_t edge) const {
    const Box mine = around(own_), its = around(other_);
    int64_t x = mine.left, y = mine.top;
    switch (edge) {
    case GM_INPUT_EDGE_LEFT: x = mine.left - (its.right - its.left); break;
    case GM_INPUT_EDGE_RIGHT: x = mine.right; break;
    case GM_INPUT_EDGE_TOP: y = mine.top - (its.bottom - its.top); break;
    default: y = mine.bottom; break;
    }
    gm_desk_place result = place_;
    (void)gm_desk_drop(scene_.own.data(), scene_.own.size(), scene_.other.data(), scene_.other.size(), static_cast<int32_t>(x),
                       static_cast<int32_t>(y), place_.revision, &result);
    return result;
}

std::vector<gm_desk_rect> DeskPicture::other_at(const gm_desk_place &place) const {
    std::vector<gm_desk_rect> own(own_.size()), other(other_.size());
    (void)gm_desk_layout(scene_.own.data(), scene_.own.size(), scene_.other.data(), scene_.other.size(), &place, own.data(), other.data());
    return other;
}

void DeskPicture::draw(HDC target, UINT dpi, std::optional<POINT> drag) const {
    SetBkMode(target, TRANSPARENT);
    for (size_t index = 0u; index < own_.size(); ++index) {
        draw_monitor(target, dpi, on_screen(own_[index]), scene_.own[index], index + 1u, L"This PC", kOwn);
    }
    if (drag) { // Where it would land.
        const Selected pen(target, CreatePen(PS_DASH, 1, kTarget));
        const HGDIOBJ before = SelectObject(target, GetStockObject(NULL_BRUSH));
        for (const gm_desk_rect &rect : other_at(dropped(drag->x, drag->y))) {
            const RECT area = on_screen(rect);
            Rectangle(target, area.left, area.top, area.right, area.bottom);
        }
        SelectObject(target, before);
    }
    for (size_t index = 0u; index < other_.size(); ++index) {
        draw_monitor(target, dpi, on_screen(other_[index], drag.value_or(POINT{})), scene_.other[index], index + 1u, scene_.other_name,
                     scene_.connected ? kOther : kOffline);
    }
    if (!drag && scene_.connected) {
        draw_crossings(target, dpi);
    }
}

void DeskPicture::draw_monitor(HDC target, UINT dpi, const RECT &rect, const gm_monitor &monitor, size_t number, const std::wstring &name,
                               COLORREF color) const {
    {
        const Selected brush(target, CreateSolidBrush(color));
        const Selected pen(target, CreatePen(PS_SOLID, std::max(1, MulDiv(2, static_cast<int>(dpi), 96)), RGB(255, 255, 255)));
        Rectangle(target, rect.left, rect.top, rect.right, rect.bottom);
    }
    const int width = rect.right - rect.left, height = rect.bottom - rect.top;
    const int small_text = std::min(MulDiv(13, static_cast<int>(dpi), 96), std::max(1, height / 6));
    const int large_text = std::min(MulDiv(30, static_cast<int>(dpi), 96), std::max(1, height / 3));
    const int margin = std::max(2, width / 24);
    const int total = 2 * (small_text * 3 / 2) + large_text * 5 / 4;
    RECT line{rect.left + margin, rect.top + (height - total) / 2, rect.right - margin, 0};
    SetTextColor(target, RGB(255, 255, 255));
    const auto write = [&](const std::wstring &text, int size, int weight, int line_height) {
        const Selected chosen(target, font(size, weight));
        line.bottom = line.top + line_height;
        DrawTextW(target, text.c_str(), static_cast<int>(text.size()), &line, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        line.top = line.bottom;
    };
    write(name, small_text, FW_SEMIBOLD, small_text * 3 / 2);
    write(std::to_wstring(number), large_text, FW_SEMIBOLD, large_text * 5 / 4);
    write(std::to_wstring(monitor.pixel_width) + L" \u00D7 " + std::to_wstring(monitor.pixel_height), small_text, FW_NORMAL, small_text * 3 / 2);
}

// The parts of this computer's edges that lead across.
void DeskPicture::draw_crossings(HDC target, UINT dpi) const {
    std::vector<gm_desk_crossing> ways(GM_MAX_DESK_EXITS);
    size_t count = 0u;
    if (gm_desk_crossings(scene_.own.data(), scene_.own.size(), scene_.other.data(), scene_.other.size(), &place_, ways.data(), ways.size(),
                          &count) != GM_OK) {
        return;
    }
    const Selected brush(target, CreateSolidBrush(kCrossing));
    const HGDIOBJ before = SelectObject(target, GetStockObject(NULL_PEN));
    const LONG half = std::max(2, MulDiv(3, static_cast<int>(dpi), 96));
    for (size_t index = 0u; index < count; ++index) {
        const gm_desk_crossing &way = ways[index];
        for (size_t own = 0u; own < own_.size(); ++own) {
            if (scene_.own[own].id != way.monitor) {
                continue;
            }
            const RECT all = on_screen(own_[own]);
            RECT part = all;
            if (way.edge == GM_INPUT_EDGE_LEFT || way.edge == GM_INPUT_EDGE_RIGHT) {
                part.top = all.top + MulDiv(static_cast<int>(way.first), all.bottom - all.top, 65'535);
                part.bottom = all.top + MulDiv(static_cast<int>(way.last), all.bottom - all.top, 65'535);
                const LONG x = way.edge == GM_INPUT_EDGE_LEFT ? all.left : all.right;
                part.left = x - half;
                part.right = x + half;
            } else {
                part.left = all.left + MulDiv(static_cast<int>(way.first), all.right - all.left, 65'535);
                part.right = all.left + MulDiv(static_cast<int>(way.last), all.right - all.left, 65'535);
                const LONG y = way.edge == GM_INPUT_EDGE_TOP ? all.top : all.bottom;
                part.top = y - half;
                part.bottom = y + half;
            }
            Rectangle(target, part.left, part.top, part.right + 1, part.bottom + 1);
        }
    }
    SelectObject(target, before);
}

}
