#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <ghostmedia/gm_core.h>

#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// Two computers' monitors drawn to one scale, by their size in real pixels.
class DeskPicture {
public:
    struct Scene {
        std::vector<gm_monitor> own;
        std::vector<gm_monitor> other; // Must not be empty; nor may own.
        std::optional<gm_desk_place> place; // The usual one if it was never set.
        std::wstring other_name;
        bool connected = false;
    };

    DeskPicture(Scene scene, const RECT &area);

    // Whether the other computer, which can be dragged, is there.
    bool over_other(POINT at) const;
    // The place nearest to it once it was moved by that much on the screen.
    gm_desk_place dropped(int dx, int dy) const;
    // The place beside that edge of this computer.
    gm_desk_place beside(uint32_t edge) const;

    // drag is how far it is being moved now.
    void draw(HDC target, UINT dpi, std::optional<POINT> drag = {}) const;

private:
    RECT on_screen(const gm_desk_rect &rect, POINT moved = {}) const;
    std::vector<gm_desk_rect> other_at(const gm_desk_place &place) const;
    void draw_monitor(HDC target, UINT dpi, const RECT &rect, const gm_monitor &monitor, size_t number, const std::wstring &name,
                      COLORREF color) const;
    void draw_crossings(HDC target, UINT dpi) const;

    Scene scene_;
    gm_desk_place place_{};
    std::vector<gm_desk_rect> own_;
    std::vector<gm_desk_rect> other_;
    double scale_ = 1.0;
    double left_ = 0.0; // Where the desk's 0, 0 is on the screen.
    double top_ = 0.0;
};

}
