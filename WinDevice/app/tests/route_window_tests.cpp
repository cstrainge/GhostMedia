// Uses the routing screen as a user would, without showing it. With a file name it saves a picture.

#include "route_picture.h"
#include "route_window.h"
#include "window_picture.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using namespace ghostmedia::win;

int failures = 0;

void check(bool good, const char *what) {
    if (!good) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

struct Identity {
    Identity() {
        if (gm_runtime_identity_generate(&identity) != GM_OK || gm_runtime_identity_public_key(identity, {key.data(), key.size()}) != GM_OK) {
            throw std::runtime_error("no identity");
        }
    }
    ~Identity() { gm_runtime_identity_destroy(identity); }
    gm_runtime_identity *identity = nullptr;
    MemberKey key{};
};

gm_member_device device(uint64_t id, uint32_t kind, uint32_t part, const char *label, uint32_t state = GM_MEMBER_DEVICE_READY) {
    gm_member_device made{};
    made.id = id;
    made.kind = kind;
    made.part = part;
    made.state = state;
    strcpy_s(made.label, label);
    return made;
}

struct Screen {
    explicit Screen(HWND opened, const std::function<std::optional<Membership::View>()> &from) : window(opened), view(from) {}
    HWND canvas() const { return GetDlgItem(window, kRouteCanvas); }
    RoutePicture picture() const {
        RECT area{};
        GetClientRect(canvas(), &area);
        RoutePicture made(*view());
        made.lay_out(area.right, GetDpiForWindow(window));
        return made;
    }
    static size_t port(const RoutePicture &picture, uint32_t member, uint32_t kind, bool left) {
        for (size_t index = 0u; index < picture.ports().size(); ++index) {
            const RoutePicture::Port &each = picture.ports()[index];
            if (each.port.member == member && each.port.kind == kind && each.left == left) {
                return index;
            }
        }
        throw std::runtime_error("no such port");
    }
    static LPARAM middle(const RoutePicture &picture, size_t port) {
        const RECT &area = picture.ports()[port].area;
        return MAKELPARAM((area.left + area.right) / 2, (area.top + area.bottom) / 2 - 0);
    }
    void press(size_t port) const { SendMessageW(canvas(), WM_LBUTTONDOWN, MK_LBUTTON, middle(picture(), port)); }
    void move(size_t port) const { SendMessageW(canvas(), WM_MOUSEMOVE, MK_LBUTTON, middle(picture(), port)); }
    void drag(size_t from, size_t to) const {
        const LPARAM end = middle(picture(), to);
        press(from);
        move(to);
        SendMessageW(canvas(), WM_LBUTTONUP, 0u, end);
    }
    void tick() const { SendMessageW(window, WM_TIMER, 1u, 0); }
    void command(int control, int code = 0) const { SendMessageW(window, WM_COMMAND, MAKEWPARAM(control, code), 0); }
    LRESULT rows() const { return SendDlgItemMessageW(window, kRouteList, LB_GETCOUNT, 0, 0); }
    std::wstring row(int index) const {
        wchar_t text[512]{};
        SendDlgItemMessageW(window, kRouteList, LB_GETTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(text));
        return text;
    }
    std::wstring hint() const {
        wchar_t text[512]{};
        GetDlgItemTextW(window, kRouteHint, text, 512);
        return text;
    }
    bool offers(int control) const {
        const HWND each = GetDlgItem(window, control);
        return (GetWindowLongPtrW(each, GWL_STYLE) & WS_VISIBLE) != 0 && IsWindowEnabled(each);
    }

    HWND window;
    std::function<std::optional<Membership::View>()> view;
};

void run(const char *file) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / ("ghostmedia-routes-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        const std::filesystem::path &path;
        ~Clean() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } const clean{folder};
    const Identity pc, mac, laptop;
    const GroupStore store(folder);
    LocalDevices own;
    own.speakers = 11u;
    own.microphone = 12u;
    own.camera = 13u;
    MembershipConfig config;
    config.identity = pc.identity;
    config.label = "STUDIO-PC";
    config.find = [](const std::atomic<bool> &) { return std::vector<ServerAddress>{}; };
    Membership group(config, store, own);
    bool paired = false, stale = false, as_member = false;
    std::vector<gm_member_device> devices{device(21u, GM_GROUP_SOUND, GM_MEMBER_USES, "Speakers"), device(22u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES, "Microphone"),
                                          device(23u, GM_GROUP_CAMERA, GM_MEMBER_PROVIDES, "Camera", GM_MEMBER_DEVICE_STOPPED)};
    const auto view = [&]() -> std::optional<Membership::View> {
        if (!paired) {
            return std::nullopt;
        }
        Membership::View made = group.view();
        for (size_t index = 0u; index < made.members.size(); ++index) {
            if (index == made.group->place_of(mac.key)) {
                made.members[index] = {true, true, {"MacBook Pro", GM_MEMBER_DEVICE_READY, GM_MEMBER_DEVICE_READY, devices}};
            }
        }
        made.hub = !as_member;
        return made;
    };
    int pairings = 0, arrangements = 0;
    RouteWindowActions actions;
    actions.view = view;
    int applied = 0;
    actions.apply = [&](const SignedGroup::Ptr &seen, const gm_route_edit &edit, const std::vector<gm_group_route> &moved) {
        ++applied;
        return stale ? GM_STATE_CONFLICT : group.apply(seen, edit, moved);
    };
    actions.erase = [&](const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes) { return group.erase(seen, routes); };
    actions.pair = [&] { ++pairings; };
    actions.arrange = [&] { ++arrangements; };
    const Screen screen(open_route_window(GetModuleHandleW(nullptr), actions, SW_HIDE), view);
    check(screen.window != nullptr, "the window opens");
    check(screen.hint().find(L"not paired") != std::wstring::npos && !screen.offers(kRouteConnect), "it says that there is no pairing");
    screen.command(kRoutePair);
    screen.command(kRouteArrange);
    check(pairings == 1 && arrangements == 1, "the way to pairing and to the monitors");

    paired = true;
    check(group.change([&](GroupDraft &draft) {
              draft.members.push_back({mac.key, GM_GROUP_MEMBER, "MacBook Pro"});
              draft.members.push_back({laptop.key, GM_GROUP_MEMBER, "Old laptop"});
          }) == GM_OK, "two computers join");
    screen.tick();
    const uint32_t pc_at = group.group()->place_of(pc.key), mac_at = group.group()->place_of(mac.key), laptop_at = group.group()->place_of(laptop.key);
    check(screen.rows() == 0 && screen.offers(kRouteFrom) && !screen.offers(kRouteDisconnect), "nothing is connected yet");
    const RoutePicture picture = screen.picture();
    const auto port = [&](uint32_t member, uint32_t kind, bool left) { return Screen::port(picture, member, kind, left); };
    const auto routes = [&] { return GroupDraft(*group.group()).routes; };

    screen.drag(port(pc_at, GM_GROUP_SOUND, true), port(mac_at, GM_GROUP_SOUND, false));
    check(routes() == std::vector<GroupDraft::Route>{{GM_GROUP_SOUND, pc.key, mac.key, 11u, 21u}}, "dragging connects the sound");
    check(screen.rows() == 1 && screen.row(0) == L"Sound: STUDIO-PC, Sound of this computer, to MacBook Pro, Speakers (ready)", "and the list has it in words");
    screen.drag(port(pc_at, GM_GROUP_CAMERA, false), port(mac_at, GM_GROUP_CAMERA, true));
    check(screen.rows() == 2 && screen.row(1).find(L"stopped on MacBook Pro") != std::wstring::npos, "from right to left as well, and it says who stopped it");

    screen.press(port(pc_at, GM_GROUP_SOUND, true));
    screen.move(port(pc_at, GM_GROUP_MICROPHONE, false));
    check(screen.hint().find(L"different kinds") != std::wstring::npos, "it says why something does not fit");
    screen.tick();
    SendMessageW(screen.canvas(), WM_LBUTTONUP, 0u, Screen::middle(picture, port(pc_at, GM_GROUP_MICROPHONE, false)));
    check(routes().size() == 2u, "and does not connect it");
    screen.press(port(pc_at, GM_GROUP_INPUT, true));
    ReleaseCapture();
    SendMessageW(screen.canvas(), WM_CAPTURECHANGED, 0u, 0);
    SendMessageW(screen.canvas(), WM_LBUTTONUP, 0u, Screen::middle(picture, port(mac_at, GM_GROUP_INPUT, false)));
    check(routes().size() == 2u, "a drag that was interrupted does nothing");

    screen.drag(port(mac_at, GM_GROUP_CLIPBOARD, true), port(pc_at, GM_GROUP_CLIPBOARD, true));
    check(routes().size() == 4u && screen.rows() == 3, "the clipboard of both is one line");
    screen.drag(port(pc_at, GM_GROUP_CLIPBOARD, true), port(laptop_at, GM_GROUP_CLIPBOARD, true));
    check(routes().size() == 5u && screen.rows() == 4, "a third one joins it");

    // With the keyboard alone: the lists instead of the picture.
    const auto count = [&](int box) { return SendDlgItemMessageW(screen.window, box, CB_GETCOUNT, 0, 0); };
    bool found = false;
    for (LRESULT index = 0; index < count(kRouteFrom) && !found; ++index) {
        wchar_t text[256]{};
        SendDlgItemMessageW(screen.window, kRouteFrom, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(text));
        if (std::wstring(text) == L"STUDIO-PC: Mouse and keyboard") {
            SendDlgItemMessageW(screen.window, kRouteFrom, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
            found = true;
        }
    }
    screen.command(kRouteFrom, CBN_SELCHANGE);
    check(found && count(kRouteTo) == 2, "the second list has only what fits");
    screen.command(kRouteConnect);
    check(routes().size() == 6u && count(kRouteTo) == 1, "connecting from the lists");

    if (file != nullptr) {
        SendDlgItemMessageW(screen.window, kRouteList, LB_SETCURSEL, 0, 0);
        screen.command(kRouteList, LBN_SELCHANGE);
        check(save_picture(screen.window, file), "the picture is saved");
    }

    const auto choose = [&](const wchar_t *start) {
        for (int index = 0; index < screen.rows(); ++index) {
            if (screen.row(index).rfind(start, 0u) == 0u) {
                SendDlgItemMessageW(screen.window, kRouteList, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
                screen.command(kRouteList, LBN_SELCHANGE);
                return true;
            }
        }
        return false;
    };
    check(choose(L"Clipboard") && screen.offers(kRouteDisconnect), "a line can be chosen");
    screen.command(kRouteDisconnect);
    check(routes().size() == 5u, "one computer leaves the clipboard");
    check(choose(L"Clipboard"), "two still share it");
    check(SendMessageW(screen.window, WM_VKEYTOITEM, MAKEWPARAM(VK_DELETE, 0), reinterpret_cast<LPARAM>(GetDlgItem(screen.window, kRouteList))) == -2, "Delete is taken");
    check(routes().size() == 3u, "and the last two leave it together");

    // A line can be taken by either end, as if it were a cable.
    const auto line_of = [&](uint32_t kind) {
        const RoutePicture made = screen.picture();
        for (size_t index = 0u; index < made.lines().size(); ++index) {
            if (made.lines()[index].routes.front().kind == kind) {
                return index;
            }
        }
        throw std::runtime_error("no such line");
    };
    const auto pull = [&](POINT from, POINT to, bool let_go = true) {
        SendMessageW(screen.canvas(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(from.x, from.y));
        SendMessageW(screen.canvas(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(to.x, to.y));
        if (let_go) {
            SendMessageW(screen.canvas(), WM_LBUTTONUP, 0u, MAKELPARAM(to.x, to.y));
        }
    };
    const auto end = [&](size_t port) { return screen.picture().end_of(port); };
    const auto input = [&](const Identity &from, const Identity &to) { return GroupDraft::Route{GM_GROUP_INPUT, from.key, to.key}; };
    const auto has = [&](const GroupDraft::Route &route) {
        const std::vector<GroupDraft::Route> all = routes();
        return std::find(all.begin(), all.end(), route) != all.end();
    };
    const size_t laptop_input = Screen::port(screen.picture(), laptop_at, GM_GROUP_INPUT, false), mac_input = Screen::port(screen.picture(), mac_at, GM_GROUP_INPUT, false);
    const bool to_mac = has(input(pc, mac));
    const size_t here = to_mac ? mac_input : laptop_input, there = to_mac ? laptop_input : mac_input;
    applied = 0;
    pull(end(here), end(here));
    check(applied == 0 && routes().size() == 3u && screen.offers(kRouteDisconnect), "a click on the dot only chooses the line");
    pull(end(here), end(there));
    check(applied == 1 && routes().size() == 3u && has(input(pc, to_mac ? laptop : mac)) && !has(input(pc, to_mac ? mac : laptop)), "its end moves to another computer in one step");
    pull(end(there), end(Screen::port(screen.picture(), pc_at, GM_GROUP_MICROPHONE, false)));
    check(applied == 1 && routes().size() == 3u && screen.hint().find(L"different kinds") != std::wstring::npos, "a place that does not fit leaves it as it was");
    {
        const RoutePicture made = screen.picture();
        const RoutePicture::Line &line = made.lines()[line_of(GM_GROUP_INPUT)];
        const POINT start = made.end_of(line.from);
        pull({start.x + 14, start.y}, end(Screen::port(made, to_mac ? mac_at : laptop_at, GM_GROUP_INPUT, true)));
        check(routes().size() == 3u && has(input(to_mac ? mac : laptop, to_mac ? laptop : mac)), "its beginning moves as well");
    }
    const POINT empty{end(there).x - 60, 12}; // In the first card's title, which is always in view.
    pull(end(there), empty, false);
    check(screen.hint().find(L"disconnect") != std::wstring::npos, "it says that letting go ends it");
    screen.tick();
    screen.command(IDCANCEL);
    SendMessageW(screen.canvas(), WM_LBUTTONUP, 0u, MAKELPARAM(empty.x, empty.y));
    check(routes().size() == 3u, "Escape puts it back");
    pull(end(there), {empty.x, 30000});
    check(routes().size() == 3u, "so does letting go outside the picture");
    pull(end(there), empty);
    check(routes().size() == 2u, "letting go in an empty place disconnects it");
    screen.drag(Screen::port(screen.picture(), pc_at, GM_GROUP_INPUT, true), mac_input);
    check(routes().size() == 3u, "and it can be drawn again");

    const RoutePicture now = screen.picture();
    const RoutePicture::Line &sound = now.lines()[0];
    const POINT a = now.end_of(sound.from), b = now.end_of(sound.to);
    SendMessageW(screen.canvas(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((a.x + b.x) / 2, (a.y + b.y) / 2));
    SendMessageW(screen.canvas(), WM_LBUTTONUP, 0u, MAKELPARAM((a.x + b.x) / 2, (a.y + b.y) / 2));
    check(SendDlgItemMessageW(screen.window, kRouteList, LB_GETCURSEL, 0, 0) == 0, "clicking a line chooses it in the list");
    devices.erase(devices.begin());
    screen.tick();
    check(screen.row(0).find(L"missing on MacBook Pro") != std::wstring::npos, "a device that is gone keeps its line, which says so");
    check(SendDlgItemMessageW(screen.window, kRouteList, LB_GETCURSEL, 0, 0) == 0, "and stays chosen");

    stale = true;
    screen.command(kRouteConnect);
    check(screen.hint().find(L"try again") != std::wstring::npos && routes().size() == 3u, "an edit that came too late says so");
    as_member = true;
    screen.tick();
    check(!screen.offers(kRouteConnect) && !screen.offers(kRouteDisconnect) && screen.rows() == 3, "a member sees everything and changes nothing");
    const RoutePicture last = screen.picture();
    screen.drag(Screen::port(last, laptop_at, GM_GROUP_INPUT, true), Screen::port(last, pc_at, GM_GROUP_INPUT, false));
    check(routes().size() == 3u, "also not by dragging");
    close_route_window();
}

}

int main(int count, char **arguments) {
    try {
        run(count > 1 ? arguments[1] : nullptr);
    } catch (const std::exception &error) {
        std::printf("FAIL: %s\n", error.what());
        ++failures;
    }
    if (failures == 0) {
        std::puts("all routing screen tests passed");
    }
    return failures == 0 ? 0 : 1;
}
