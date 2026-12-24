#include <ghostmedia/gm_core.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
int failures = 0;

void check(bool good, const char *what) {
    if (!good) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

gm_member_device device(uint64_t id, uint32_t kind, uint32_t part, uint32_t state = GM_MEMBER_DEVICE_READY) {
    gm_member_device made{};
    made.id = id;
    made.kind = kind;
    made.part = part;
    made.state = state;
    std::strcpy(made.label, "device");
    return made;
}

// Three computers: a PC, a Mac and a laptop, each with every kind of device.
struct Group {
    std::vector<gm_group_member> members;
    std::vector<gm_group_route> routes;
    std::vector<gm_member_device> devices[3];
    gm_route_member known[3]{};

    Group() {
        for (uint32_t index = 0u; index < 3u; ++index) {
            gm_group_member member{};
            member.public_key[0] = static_cast<uint8_t>(index + 1u);
            member.role = index == 0u ? GM_GROUP_HUB : GM_GROUP_MEMBER;
            std::strcpy(member.label, "computer");
            members.push_back(member);
            const uint64_t base = (index + 1u) * 10u;
            devices[index] = {device(base + 1u, GM_GROUP_SOUND, GM_MEMBER_PROVIDES), device(base + 2u, GM_GROUP_SOUND, GM_MEMBER_USES),
                              device(base + 3u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES), device(base + 4u, GM_GROUP_MICROPHONE, GM_MEMBER_USES)};
            known[index].reached = known[index].listed = 1u;
            known[index].input_state = known[index].clipboard_state = GM_MEMBER_DEVICE_READY;
        }
    }
    gm_group_config config() {
        gm_group_config made{};
        made.struct_size = sizeof(made);
        made.abi_version = GM_ABI_VERSION;
        made.group_id[0] = 1u;
        made.term = made.revision = 1u;
        made.members = members.data();
        made.member_count = members.size();
        made.routes = routes.data();
        made.route_count = routes.size();
        for (uint32_t index = 0u; index < 3u; ++index) {
            known[index].devices = devices[index].data();
            known[index].device_count = devices[index].size();
        }
        return made;
    }
    gm_route_edit join(const gm_route_port &a, const gm_route_port &b) {
        const gm_group_config now = config();
        gm_route_edit edit{};
        gm_route_edit back{};
        check(gm_route_join(&now, known, 3u, &a, &b, &edit) == GM_OK && gm_route_join(&now, known, 3u, &b, &a, &back) == GM_OK, "a join is judged");
        check(edit.verdict == back.verdict && edit.add_count == back.add_count, "the direction of the drag does not matter");
        return edit;
    }
    // As the hub does it. The result has to be a valid configuration.
    void apply(const gm_route_edit &edit) {
        if (edit.verdict == GM_ROUTE_REPLACES) {
            std::erase_if(routes, [&](const gm_group_route &each) {
                return each.kind == edit.remove.kind && each.to == edit.remove.to && each.to_device == edit.remove.to_device;
            });
        }
        routes.insert(routes.end(), edit.add, edit.add + edit.add_count);
        gm_group_config now = config();
        check(gm_group_sort(&now) == GM_OK && gm_group_validate(&now) == GM_OK, "the edit gives a valid configuration");
    }
    void expect(const gm_group_route &route, uint32_t state, uint32_t member, const char *what) {
        const gm_group_config now = config();
        uint32_t found = 0u;
        uint32_t who = 0u;
        check(gm_route_state(&now, known, 3u, &route, &found, &who) == GM_OK && found == state && who == member, what);
    }
};

void test_join() {
    Group group;
    const gm_route_port pc_sound{0u, GM_GROUP_SOUND, GM_MEMBER_PROVIDES, 11u};
    const gm_route_port mac_speakers{1u, GM_GROUP_SOUND, GM_MEMBER_USES, 22u};
    const gm_route_port laptop_sound{2u, GM_GROUP_SOUND, GM_MEMBER_PROVIDES, 31u};
    const gm_route_port pc_microphone{0u, GM_GROUP_MICROPHONE, GM_MEMBER_USES, 14u};
    const gm_route_port mac_microphone{1u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES, 23u};
    const gm_route_port laptop_microphone{2u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES, 33u};

    gm_route_edit edit = group.join(pc_sound, mac_speakers);
    check(edit.verdict == GM_ROUTE_FITS && edit.add_count == 1u && edit.add[0].from == 0u && edit.add[0].to == 1u && edit.add[0].from_device == 11u &&
              edit.add[0].to_device == 22u,
          "sound goes from the one that provides it");
    group.apply(edit);
    check(group.join(pc_sound, mac_speakers).verdict == GM_ROUTE_EXISTS, "the same route is not drawn twice");
    check(group.join(laptop_sound, mac_speakers).verdict == GM_ROUTE_FITS, "speakers mix several computers");
    check(group.join(pc_sound, laptop_sound).verdict == GM_ROUTE_SAME_SIDE, "two that provide do not fit");
    check(group.join(pc_sound, {0u, GM_GROUP_SOUND, GM_MEMBER_USES, 12u}).verdict == GM_ROUTE_SAME_COMPUTER, "a computer is not joined to itself");
    check(group.join(pc_sound, pc_microphone).verdict != GM_ROUTE_FITS && group.join(pc_microphone, mac_speakers).verdict == GM_ROUTE_OTHER_KIND, "kinds do not mix");

    group.apply(group.join(pc_microphone, mac_microphone));
    edit = group.join(laptop_microphone, pc_microphone);
    check(edit.verdict == GM_ROUTE_REPLACES && edit.remove.from == 1u && edit.remove.from_device == 23u && edit.add[0].from == 2u, "a new source replaces the old one");
    group.apply(edit);
    check(group.join(mac_microphone, {2u, GM_GROUP_MICROPHONE, GM_MEMBER_USES, 34u}).verdict == GM_ROUTE_FITS, "one microphone feeds several computers");

    edit = group.join({0u, GM_GROUP_INPUT, GM_MEMBER_PROVIDES, 0u}, {1u, GM_GROUP_INPUT, GM_MEMBER_USES, 0u});
    check(edit.verdict == GM_ROUTE_FITS && edit.add[0].from == 0u && edit.add[0].to == 1u, "the PC may control the Mac");
    group.apply(edit);
    check(group.join({1u, GM_GROUP_INPUT, GM_MEMBER_PROVIDES, 0u}, {0u, GM_GROUP_INPUT, GM_MEMBER_USES, 0u}).verdict == GM_ROUTE_FITS, "and the other way is its own route");

    const gm_route_port clipboards[] = {{0u, GM_GROUP_CLIPBOARD, 0u, 0u}, {1u, GM_GROUP_CLIPBOARD, 0u, 0u}, {2u, GM_GROUP_CLIPBOARD, 0u, 0u}};
    edit = group.join(clipboards[0], clipboards[1]);
    check(edit.verdict == GM_ROUTE_FITS && edit.add_count == 2u, "two computers share a clipboard");
    group.apply(edit);
    check(group.join(clipboards[0], clipboards[1]).verdict == GM_ROUTE_EXISTS, "they already share it");
    edit = group.join(clipboards[2], clipboards[1]);
    check(edit.verdict == GM_ROUTE_FITS && edit.add_count == 1u && edit.add[0].from == 2u, "a third one joins them");
    group.apply(edit);

    const gm_group_config now = group.config();
    const gm_route_port gone{1u, GM_GROUP_SOUND, GM_MEMBER_USES, 99u};
    const gm_route_port nobody{3u, GM_GROUP_CLIPBOARD, 0u, 0u};
    check(gm_route_join(&now, group.known, 3u, &pc_sound, &gone, &edit) == GM_BAD_ARGUMENT, "an unknown device is refused");
    check(gm_route_join(&now, group.known, 3u, &clipboards[0], &nobody, &edit) == GM_BAD_ARGUMENT, "an unknown computer is refused");
    check(gm_route_join(&now, group.known, 2u, &pc_sound, &mac_speakers, &edit) == GM_BAD_ARGUMENT, "a list of another group is refused");
}

void test_full() {
    Group group;
    for (uint64_t id = 1u; id <= GM_GROUP_MAX_ROUTES; ++id) {
        group.routes.push_back({GM_GROUP_SOUND, 2u, 1u, 1000u + id, 22u});
    }
    check(group.join({0u, GM_GROUP_SOUND, GM_MEMBER_PROVIDES, 11u}, {1u, GM_GROUP_SOUND, GM_MEMBER_USES, 22u}).verdict == GM_ROUTE_FULL, "there is a limit");
    group.routes.back() = {GM_GROUP_MICROPHONE, 1u, 0u, 23u, 14u};
    gm_group_config now = group.config();
    check(gm_group_sort(&now) == GM_OK, "the full list is sorted");
    check(group.join({2u, GM_GROUP_MICROPHONE, GM_MEMBER_PROVIDES, 33u}, {0u, GM_GROUP_MICROPHONE, GM_MEMBER_USES, 14u}).verdict == GM_ROUTE_REPLACES, "replacing one still fits");
}

void test_state() {
    Group group;
    const gm_group_route sound{GM_GROUP_SOUND, 0u, 1u, 11u, 22u};
    const gm_group_route microphone{GM_GROUP_MICROPHONE, 1u, 0u, 23u, 14u};
    const gm_group_route input{GM_GROUP_INPUT, 0u, 1u, 0u, 0u};
    const gm_group_route clipboard{GM_GROUP_CLIPBOARD, 1u, GM_GROUP_NOBODY, 0u, 0u};
    group.routes = {sound, microphone, input, clipboard};
    for (const gm_group_route &each : group.routes) {
        group.expect(each, GM_ROUTE_READY, GM_GROUP_NOBODY, "nothing is in the way");
    }
    group.devices[1][2].state = GM_MEMBER_DEVICE_STOPPED;
    group.expect(microphone, GM_ROUTE_STOPPED, 1u, "the Mac's user stopped its microphone");
    group.expect(sound, GM_ROUTE_READY, GM_GROUP_NOBODY, "which does not stop its speakers");
    group.devices[0][3].state = GM_MEMBER_DEVICE_MISSING;
    group.expect(microphone, GM_ROUTE_MISSING, 0u, "a missing device comes before that");
    group.devices[1][2].state = GM_MEMBER_DEVICE_NOT_PERMITTED;
    group.devices[0][3].state = GM_MEMBER_DEVICE_READY;
    group.expect(microphone, GM_ROUTE_NOT_PERMITTED, 1u, "macOS does not allow it");
    group.known[1].input_state = GM_MEMBER_DEVICE_NOT_PERMITTED;
    group.known[1].clipboard_state = GM_MEMBER_DEVICE_STOPPED;
    group.expect(input, GM_ROUTE_NOT_PERMITTED, 1u, "nor being controlled");
    group.expect(clipboard, GM_ROUTE_STOPPED, 1u, "the clipboard is stopped there");
    group.known[0].input_state = GM_MEMBER_DEVICE_STOPPED;
    group.known[1].input_state = GM_MEMBER_DEVICE_READY;
    group.expect(input, GM_ROUTE_READY, GM_GROUP_NOBODY, "a computer that is not to be controlled can still control");
    group.devices[1].erase(group.devices[1].begin() + 1);
    group.expect(sound, GM_ROUTE_MISSING, 1u, "a device that is no longer listed is missing");
    group.known[1].listed = 0u;
    group.expect(sound, GM_ROUTE_UNKNOWN, 1u, "nothing is claimed before the list has come");
    group.known[1].reached = 0u;
    group.expect(sound, GM_ROUTE_AWAY, 1u, "the Mac is away");
    group.expect(clipboard, GM_ROUTE_AWAY, 1u, "with its clipboard");

    const gm_group_config now = group.config();
    const gm_group_route none{GM_GROUP_SOUND, 1u, 0u, 21u, 12u};
    uint32_t state = 0u;
    uint32_t member = 0u;
    check(gm_route_state(&now, group.known, 3u, &none, &state, &member) == GM_BAD_ARGUMENT, "only a route of the group has a state");
}
}

int main() {
    test_join();
    test_full();
    test_state();
    std::puts(failures == 0 ? "all route tests passed" : "route tests failed");
    return failures == 0 ? 0 : 1;
}
