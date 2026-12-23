// The saved desk and the picture of it. With a file name it also writes pictures to look at.

#include "desk_keeper.h"
#include "desk_picture.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using namespace ghostmedia::win;

namespace {

int failures = 0;

void check(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

const std::vector<gm_monitor> kPc{{1u, 1u, 0, 0, 2560u, 1440u, 2560u, 1440u}};
const std::vector<gm_monitor> kTwo{{1u, 1u, 0, 0, 2560u, 1440u, 2560u, 1440u}, {2u, 0u, -1080, -200, 1080u, 1920u, 1080u, 1920u}};
const std::vector<gm_monitor> kMac{{101u, 1u, 0, 0, 1408u, 881u, 2408u, 1506u}};

bool same(const std::optional<gm_desk_place> &a, const gm_desk_place &b) {
    return a && a->revision == b.revision && a->edge == b.edge && a->monitor == b.monitor && a->other_monitor == b.other_monitor &&
           a->offset == b.offset;
}

void test_text() {
    const gm_desk_place place{7u, GM_INPUT_EDGE_TOP, 1u, 101u, -30};
    const SavedDesk back = desk_from_text(to_text({place, kTwo}));
    check(same(back.place, place) && back.monitors.size() == 2u && back.monitors[1].x == -1080 && back.monitors[1].pixel_height == 1920u,
          "a desk is read as it was written");
    for (const char *const text : {"", "place", "place 1 9 1 1 0", "place 0 1 1 1 0", "monitor 1 1 0 0 0 0 0 0", "monitor 1 1 0 0", "nonsense 5"}) {
        const SavedDesk nothing = desk_from_text(text);
        check(!nothing.place && nothing.monitors.empty(), "what is not valid is left out");
    }
}

void test_keeper() {
    std::map<std::string, std::string> disk;
    int saves = 0;
    const auto load = [&](const std::string &key) { return disk[key]; };
    const auto save = [&](const std::string &key, const std::string &text) {
        disk[key] = text;
        ++saves;
    };
    DeskKeeper keeper(load, save);
    keeper.arrange({0u, GM_INPUT_EDGE_TOP, 1u, 101u, 0});
    check(saves == 0 && !keeper.view().paired, "nothing is kept without a pairing");
    keeper.open("mac", "Mac");
    std::vector<gm_desk_place> sent;
    keeper.connected([&](const gm_desk_place &place) { sent.push_back(place); });
    keeper.learned({}, std::nullopt);
    check(!keeper.view().connected, "it counts as connected once its monitors are known");
    keeper.learned(kMac, gm_desk_place{0u, GM_INPUT_EDGE_RIGHT, 1u, 101u, 0});
    check(keeper.view().connected && !keeper.place() && saves == 1, "the usual place is not saved as the user's");
    keeper.learned(kMac, std::nullopt);
    check(saves == 1, "nor is the same thing saved twice");
    keeper.arrange({0u, GM_INPUT_EDGE_TOP, 1u, 101u, 40});
    check(sent.size() == 1u && sent[0].revision == 1u && same(keeper.place(), sent[0]), "a drag is saved and sent");
    keeper.learned(kMac, gm_desk_place{5u, GM_INPUT_EDGE_LEFT, 1u, 101u, 0});
    check(keeper.place()->revision == 5u, "a drag on the other computer is saved");
    keeper.disconnected();
    keeper.arrange({0u, GM_INPUT_EDGE_BOTTOM, 1u, 101u, 0});
    check(sent.size() == 1u && keeper.place()->revision == 6u && !keeper.view().connected, "a drag while apart is only saved");

    DeskKeeper restarted(load, save);
    restarted.open("mac", "Mac");
    check(restarted.place()->edge == GM_INPUT_EDGE_BOTTOM && restarted.view().desk.monitors.size() == 1u, "a restart changes nothing");
    restarted.open("another", "Another");
    check(!restarted.place(), "another computer has its own place");
    restarted.close();
    check(!restarted.view().paired, "and without a pairing there is none");
}

void test_picture() {
    const RECT area{20, 56, 780, 430};
    const DeskPicture picture({kPc, kMac, std::nullopt, L"Mac", true}, area);
    // This PC is in the middle, and the Mac starts at its right.
    int left = 0, right = 0;
    for (int x = area.left; x < area.right; ++x) {
        (x < 400 ? left : right) += picture.over_other({x, 230}) ? 1 : 0;
    }
    check(left == 0 && right > 100, "the other computer is at the right");
    check(picture.dropped(3, 0).edge == GM_INPUT_EDGE_RIGHT, "a small drag leaves it there");
    check(picture.dropped(-500, 0).edge == GM_INPUT_EDGE_LEFT, "a long one takes it to the left");
    check(picture.dropped(-200, -300).edge == GM_INPUT_EDGE_TOP && picture.dropped(-200, 300).edge == GM_INPUT_EDGE_BOTTOM, "above and below");
    check(picture.dropped(INT32_MAX, INT32_MIN).monitor == 1u, "even absurdly far");
    for (const uint32_t edge : {1u, 2u, 3u, 4u}) {
        check(picture.beside(edge).edge == edge && picture.beside(edge).offset == 0, "each arrow key puts it on its side");
    }
    bool threw = false;
    try {
        const DeskPicture nothing({kPc, {}, std::nullopt, L"", false}, area);
    } catch (const std::exception &) {
        threw = true;
    }
    check(threw, "nothing cannot be drawn");
}

void write_pictures(const std::string &path) {
    constexpr int width = 800, height = 500;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, 3 * height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *pixels = nullptr;
    const HDC memory = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0u);
    const HGDIOBJ before = SelectObject(memory, bitmap);
    RECT all{0, 0, width, 3 * height};
    const HBRUSH background = CreateSolidBrush(RGB(246, 246, 249));
    FillRect(memory, &all, background);
    DeleteObject(background);
    const auto area = [](int row) { return RECT{20, row * height + 20, width - 20, (row + 1) * height - 20}; };
    DeskPicture({kPc, kMac, std::nullopt, L"Mac", true}, area(0)).draw(memory, 96u);
    DeskPicture({kTwo, kMac, gm_desk_place{1u, GM_INPUT_EDGE_TOP, 1u, 101u, 200}, L"Mac", false}, area(1)).draw(memory, 96u);
    DeskPicture({kPc, kMac, std::nullopt, L"Mac", true}, area(2)).draw(memory, 96u, POINT{-430, 60});
    GdiFlush();
    const DWORD size = static_cast<DWORD>(width * 3 * height * 4);
    BITMAPFILEHEADER file{0x4D42, static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)) + size, 0, 0,
                          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER)};
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char *>(&file), sizeof(file));
    output.write(reinterpret_cast<const char *>(&info.bmiHeader), sizeof(info.bmiHeader));
    output.write(static_cast<const char *>(pixels), size);
    SelectObject(memory, before);
    DeleteObject(bitmap);
    DeleteDC(memory);
}

}

int main(int count, char **arguments) {
    test_text();
    test_keeper();
    test_picture();
    if (count > 1) {
        write_pictures(arguments[1]);
    }
    if (failures == 0) {
        std::puts("all desk screen tests passed");
    }
    return failures == 0 ? 0 : 1;
}
