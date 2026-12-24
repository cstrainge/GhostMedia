#pragma once

#include "membership.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// The group as the routing screen shows it: a card for each computer, with what it sends on the
// left and what it receives on the right, and a line for each connection, with an arrow where it
// arrives. The clipboard goes both ways, so it is there once, on the left. It has no window.
class RoutePicture {
public:
    struct Port {
        gm_route_port port{};
        std::wstring label;
        uint32_t state = GM_ROUTE_READY; // gm_route_condition, of this end alone.
        bool left = false;
        RECT area{};
    };
    struct Line {
        std::vector<gm_group_route> routes; // All that end when the user deletes it.
        size_t from = 0u; // Positions in ports().
        size_t to = 0u;
        uint32_t state = GM_ROUTE_READY;
        std::wstring text; // All of it in words, for the list.
    };

    explicit RoutePicture(Membership::View view);

    const Membership::View &view() const { return view_; }
    const std::vector<Port> &ports() const { return ports_; }
    const std::vector<Line> &lines() const { return lines_; }
    std::wstring name(uint32_t member) const;
    std::wstring describe(const Port &port) const; // With its computer, for the lists.

    // With a moved line, as if that were gone already.
    gm_route_edit join(size_t a, size_t b, std::optional<size_t> moved = {}) const;
    // Why two ports cannot be connected, or what connecting them replaces. Empty if nothing is to say.
    std::wstring remark(const gm_route_edit &edit) const;

    // Places everything for this width, and returns the height that it needs.
    int lay_out(int width, UINT dpi);
    std::optional<size_t> port_at(POINT at) const;
    std::optional<size_t> line_at(POINT at) const;
    // The line that a press here takes hold of, rather than starting a new one: any line in the open,
    // or one that ends in the dot of something that uses it. The preferred one if there are several.
    std::optional<size_t> grip_at(POINT at, std::optional<size_t> preferred) const;
    // Which end of the line comes loose there: the nearer one.
    size_t loose_end(size_t line, POINT at) const;
    POINT end_of(size_t port) const; // Where its lines begin.

    struct Drawing {
        std::optional<size_t> selected; // A line.
        std::optional<size_t> dragged;  // A port, with the line to where the mouse is.
        std::optional<size_t> moved;    // The line whose other end was there before.
        POINT mouse{};
        int scroll = 0;
    };
    void draw(HDC target, const Drawing &how, HFONT text, HFONT heading) const;

private:
    struct Card {
        RECT area{};
        uint32_t member = 0u;
    };
    size_t port_index(const gm_route_port &wanted);
    void add_ports(uint32_t member);
    void add_lines();
    bool own(uint32_t member) const;
    std::wstring in_words(uint32_t state, uint32_t member) const;
    // The four points of a Bezier curve. Between two clipboards it bends around like a bracket.
    std::vector<POINT> curve(POINT from, POINT to, bool bracket) const;
    std::vector<POINT> curve(const Line &line) const;

    Membership::View view_;
    std::vector<gm_route_member> known_;
    std::vector<Port> ports_;
    std::vector<Line> lines_;
    std::vector<Card> cards_;
    UINT dpi_ = 96u;
};

}
