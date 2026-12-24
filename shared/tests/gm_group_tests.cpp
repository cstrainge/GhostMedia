#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

std::array<uint8_t, GM_GROUP_ID_BYTES> filled(uint8_t value) {
    std::array<uint8_t, GM_GROUP_ID_BYTES> id{};
    id.fill(value);
    return id;
}

struct Group {
    std::vector<gm_group_member> members;
    std::vector<gm_group_route> routes;
    std::vector<gm_group_place> places;
    uint32_t term = 1u;
    uint32_t revision = 1u;
    std::array<uint8_t, GM_GROUP_ID_BYTES> id = filled(7u);

    gm_group_config view() {
        gm_group_config config{};
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        std::copy(id.begin(), id.end(), config.group_id);
        config.term = term;
        config.revision = revision;
        config.members = members.data();
        config.member_count = members.size();
        config.routes = routes.data();
        config.route_count = routes.size();
        config.places = places.data();
        config.place_count = places.size();
        return config;
    }
};

gm_group_member member(uint8_t key, uint32_t role, const char *label) {
    gm_group_member result{};
    std::memset(result.public_key, key, sizeof(result.public_key));
    result.role = role;
    std::memcpy(result.label, label, std::min<size_t>(std::strlen(label), GM_GROUP_LABEL_BYTES));
    return result;
}

// The owner's example: a desktop as the hub, a Mac and a headless computer.
constexpr uint32_t kPc = 0u;
constexpr uint32_t kMac = 1u;
constexpr uint32_t kHeadless = 2u;

Group example() {
    Group group;
    group.members = {member(1u, GM_GROUP_HUB, "Desktop"), member(2u, GM_GROUP_BACKUP, "Mac"), member(3u, GM_GROUP_MEMBER, "Pi")};
    group.routes = {
        {GM_GROUP_SOUND, kPc, kMac, 11u, 21u},      {GM_GROUP_SOUND, kHeadless, kMac, 31u, 21u},
        {GM_GROUP_MICROPHONE, kMac, kPc, 22u, 12u}, {GM_GROUP_CAMERA, kMac, kPc, 23u, 13u},
        {GM_GROUP_INPUT, kPc, kMac, 0u, 0u},        {GM_GROUP_INPUT, kPc, kHeadless, 0u, 0u},
        {GM_GROUP_CLIPBOARD, kPc, GM_GROUP_NOBODY, 0u, 0u}, {GM_GROUP_CLIPBOARD, kMac, GM_GROUP_NOBODY, 0u, 0u},
        {GM_GROUP_SCREEN, kHeadless, kPc, 34u, 0u},
    };
    group.places = {{kPc, kMac, GM_INPUT_EDGE_RIGHT, 5u, 6u, -40}, {kPc, kHeadless, GM_INPUT_EDGE_LEFT, 5u, 7u, 0}};
    gm_group_config config = group.view();
    check(gm_group_sort(&config) == GM_OK, "the example sorts");
    return group;
}

gm_status validate(Group group) {
    const gm_group_config config = group.view();
    return gm_group_validate(&config);
}

std::vector<uint8_t> encode(Group group, const char *what) {
    const gm_group_config config = group.view();
    size_t size = 0u;
    check(gm_group_encode(&config, {nullptr, 0u}, &size) == GM_BUFFER_TOO_SMALL, std::string(what) + ": gives its size");
    std::vector<uint8_t> bytes(size);
    check(gm_group_encode(&config, {bytes.data(), bytes.size()}, &size) == GM_OK && size == bytes.size(), std::string(what) + ": encodes");
    return bytes;
}

gm_status decode(const std::vector<uint8_t> &bytes, Group &group) {
    group.members.assign(GM_GROUP_MAX_MEMBERS, {});
    group.routes.assign(GM_GROUP_MAX_ROUTES, {});
    group.places.assign(GM_GROUP_MAX_MEMBERS, {});
    gm_group_config config = group.view();
    const gm_status status = gm_group_decode({bytes.data(), bytes.size()}, &config);
    group.members.resize(config.member_count);
    group.routes.resize(config.route_count);
    group.places.resize(config.place_count);
    group.term = config.term;
    group.revision = config.revision;
    std::copy(std::begin(config.group_id), std::end(config.group_id), group.id.begin());
    return status;
}

void test_round_trip() {
    check(validate(example()) == GM_OK, "the example is valid");
    const std::vector<uint8_t> bytes = encode(example(), "the example");
    check(bytes.size() == 40u + 3u * 100u + 9u * 24u + 2u * 20u, "its size is as documented");
    Group back;
    check(decode(bytes, back) == GM_OK && encode(back, "the copy") == bytes, "it comes back the same");
    check(std::string(back.members[kMac].label) == "Mac" && back.places[0].offset == -40, "with its label and offset");

    Group small;
    small.term = 0x01020304u;
    small.revision = 0x05060708u;
    small.members = {member(0xA1u, GM_GROUP_HUB, "PC"), member(0xB2u, GM_GROUP_MEMBER, "\xC3\x89")};
    small.routes = {{GM_GROUP_SOUND, 0u, 1u, 0x1112131415161718u, 0x2122232425262728u}};
    small.places = {{0u, 1u, GM_INPUT_EDGE_TOP, 0x31323334u, 0x41424344u, -2}};
    std::vector<uint8_t> expected = {'G', 'M', 'G', '1'};
    const auto add = [&](std::vector<uint8_t> more) { expected.insert(expected.end(), more.begin(), more.end()); };
    const auto repeat = [&](size_t count, uint8_t value) { expected.insert(expected.end(), count, value); };
    repeat(16u, 7u);
    add({1, 2, 3, 4, 5, 6, 7, 8, 0, 2, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0});
    repeat(32u, 0xA1u);
    add({1, 2, 0, 0, 'P', 'C'});
    repeat(62u, 0u);
    repeat(32u, 0xB2u);
    add({0, 2, 0, 0, 0xC3, 0x89});
    repeat(62u, 0u);
    add({1, 0, 0, 0, 0, 1, 0, 0, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28});
    add({0, 0, 0, 1, 3, 0, 0, 0, 0x31, 0x32, 0x33, 0x34, 0x41, 0x42, 0x43, 0x44, 0xFF, 0xFF, 0xFF, 0xFE});
    check(encode(small, "a small group") == expected, "the bytes are as documented");
}

void test_sort() {
    Group group = example();
    const std::vector<uint8_t> bytes = encode(example(), "sorted");
    std::mt19937 random(3u);
    for (int round = 0; round < 200; ++round) {
        std::vector<uint32_t> order{0u, 1u, 2u};
        std::shuffle(order.begin(), order.end(), random);
        Group mixed = group;
        for (uint32_t index = 0u; index < 3u; ++index) {
            mixed.members[order[index]] = group.members[index];
        }
        for (gm_group_route &route : mixed.routes) {
            route.from = order[route.from];
            route.to = route.to == GM_GROUP_NOBODY ? route.to : order[route.to];
        }
        for (gm_group_place &place : mixed.places) {
            place.member = order[place.member];
            place.other = order[place.other];
        }
        std::shuffle(mixed.routes.begin(), mixed.routes.end(), random);
        std::shuffle(mixed.places.begin(), mixed.places.end(), random);
        gm_group_config config = mixed.view();
        check(gm_group_sort(&config) == GM_OK && encode(mixed, "mixed") == bytes, "any order sorts to the same bytes");
    }
    group.routes[0].from = 3u;
    const Group before = group;
    gm_group_config config = group.view();
    check(gm_group_sort(&config) == GM_BAD_ARGUMENT, "a route from nobody does not sort");
    check(std::memcmp(group.members.data(), before.members.data(), sizeof(gm_group_member) * 3u) == 0, "and leaves the group alone");
}

template <typename Change> void refused(const char *what, Change change) {
    Group group = example();
    change(group);
    check(validate(group) == GM_BAD_ARGUMENT, what);
}

size_t route_at(const Group &group, uint32_t kind) {
    return static_cast<size_t>(std::find_if(group.routes.begin(), group.routes.end(), [&](const auto &r) { return r.kind == kind; }) - group.routes.begin());
}

void test_invalid() {
    refused("term 0", [](Group &g) { g.term = 0u; });
    refused("revision 0", [](Group &g) { g.revision = 0u; });
    refused("no group ID", [](Group &g) { g.id = filled(0u); });
    refused("no hub", [](Group &g) { g.members[kPc].role = GM_GROUP_MEMBER; });
    refused("two hubs", [](Group &g) { g.members[kMac].role = GM_GROUP_HUB; });
    refused("two backups", [](Group &g) { g.members[kHeadless].role = GM_GROUP_BACKUP; });
    refused("an unknown role", [](Group &g) { g.members[kHeadless].role = 3u; });
    refused("the same key twice", [](Group &g) { std::memset(g.members[kHeadless].public_key, 2, 32u); });
    refused("members out of order", [](Group &g) { std::memset(g.members[kPc].public_key, 9, 32u); });
    refused("a key of zeros", [](Group &g) { std::memset(g.members[kPc].public_key, 0, 32u); });
    for (const char *label : {"", "two\nlines", "\x7F", "\xC2\x85", "\xC3", "\xC0\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xE2\x80\xAE" "cP", "\xE2\x80\xA8"}) {
        refused("a bad label", [&](Group &g) { g.members[kMac] = member(2u, GM_GROUP_BACKUP, label); });
    }
    Group longest = example();
    longest.members[kMac] = member(2u, GM_GROUP_BACKUP, std::string(GM_GROUP_LABEL_BYTES, 'x').c_str());
    check(validate(longest) == GM_OK, "the longest label");
    refused("a label without an end", [](Group &g) { std::memset(g.members[kMac].label, 'x', sizeof(g.members[kMac].label)); });

    refused("an unknown kind", [](Group &g) { g.routes.back().kind = 7u; });
    refused("routes out of order", [](Group &g) { std::swap(g.routes[0], g.routes[1]); });
    refused("the same route twice", [](Group &g) { g.routes[1] = g.routes[0]; });
    refused("a route to itself", [](Group &g) { g.routes[0].to = g.routes[0].from; });
    refused("a route to nobody", [](Group &g) { g.routes[0].to = GM_GROUP_NOBODY; });
    refused("sound without a device", [](Group &g) { g.routes[0].from_device = 0u; });
    refused("sound to no device", [](Group &g) { g.routes[0].to_device = 0u; });
    refused("input with a device", [](Group &g) { g.routes[route_at(g, GM_GROUP_INPUT)].to_device = 1u; });
    refused("a clipboard for one other", [](Group &g) { g.routes[route_at(g, GM_GROUP_CLIPBOARD)].to = kMac; });
    refused("a screen without a device", [](Group &g) { g.routes[route_at(g, GM_GROUP_SCREEN)].from_device = 0u; });
    refused("two sources for one virtual microphone", [](Group &g) {
        g.routes.insert(g.routes.begin() + static_cast<std::ptrdiff_t>(route_at(g, GM_GROUP_MICROPHONE)) + 1, {GM_GROUP_MICROPHONE, kHeadless, kPc, 32u, 12u});
    });

    refused("a place beside itself", [](Group &g) { g.places[0].member = g.places[0].other; });
    refused("a place for nobody", [](Group &g) { g.places[1].other = 3u; });
    refused("a computer in two places", [](Group &g) { g.places[1] = g.places[0]; });
    refused("no such edge", [](Group &g) { g.places[0].edge = 5u; });
    refused("no monitor", [](Group &g) { g.places[0].monitor = 0u; });
    refused("a place too far away", [](Group &g) { g.places[0].offset = GM_MONITOR_MAX_POSITION + 1; });
    refused("two computers beside each other in a circle", [](Group &g) {
        g.places = {{kMac, kPc, GM_INPUT_EDGE_LEFT, 6u, 5u, 0}, {kPc, kMac, GM_INPUT_EDGE_RIGHT, 5u, 6u, 0}};
    });
    refused("three in a circle", [](Group &g) {
        g.places = {{kHeadless, kPc, 1u, 7u, 5u, 0}, {kPc, kMac, 1u, 5u, 6u, 0}, {kMac, kHeadless, 1u, 6u, 7u, 0}};
    });
    check(gm_group_validate(nullptr) == GM_BAD_ARGUMENT, "no group");
}

void test_allows() {
    Group group = example();
    const gm_group_config config = group.view();
    const auto allows = [&](gm_group_route route) { return gm_group_allows(&config, &route) == 1u; };
    for (const gm_group_route &route : group.routes) {
        check(allows(route), "a route allows itself");
    }
    check(!allows({GM_GROUP_MICROPHONE, kMac, kHeadless, 22u, 12u}), "the Mac's microphone does not go to the headless one");
    check(!allows({GM_GROUP_MICROPHONE, kMac, kPc, 24u, 12u}), "nor does another microphone");
    check(!allows({GM_GROUP_INPUT, kMac, kPc, 0u, 0u}), "control goes one way only");
    check(!allows({GM_GROUP_INPUT, kHeadless, kPc, 0u, 0u}), "the headless one controls nobody");
    check(!allows({GM_GROUP_CLIPBOARD, kHeadless, GM_GROUP_NOBODY, 0u, 0u}), "it does not share the clipboard");
    check(gm_group_allows(nullptr, &group.routes[0]) == 0u, "without a group nothing is allowed");
    std::vector<uint8_t> key(GM_GROUP_KEY_BYTES, uint8_t{2});
    check(gm_group_find(&config, {key.data(), key.size()}) == kMac && gm_group_hub(&config) == kPc, "finding members");
    key[0] = 9u;
    check(gm_group_find(&config, {key.data(), key.size()}) == GM_GROUP_NOBODY, "a stranger");
}

void test_next() {
    const auto next = [](const char *what, gm_status expected, auto change) {
        Group current = example();
        current.term = 2u;
        current.revision = 5u;
        Group candidate = current;
        change(candidate);
        const gm_group_config a = current.view();
        const gm_group_config b = candidate.view();
        const gm_status status = gm_group_check_next(&a, &b);
        check(status == expected, std::string(what) + ": " + gm_status_string(status));
    };
    const auto take_over = [](Group &g, uint32_t who) {
        for (gm_group_member &m : g.members) {
            m.role = GM_GROUP_MEMBER;
        }
        g.members[who].role = GM_GROUP_HUB;
    };
    next("a higher revision", GM_OK, [](Group &g) { g.revision = 6u; });
    next("the same again", GM_STATE_CONFLICT, [](Group &) {});
    next("an older one", GM_STATE_CONFLICT, [](Group &g) { g.revision = 4u; });
    next("an older term with a higher revision", GM_STATE_CONFLICT, [](Group &g) { g.term = 1u; g.revision = 99u; });
    next("a new term by the hub", GM_OK, [](Group &g) { g.term = 3u; g.revision = 1u; });
    next("the backup takes over", GM_OK, [&](Group &g) { take_over(g, kMac); g.term = 3u; g.revision = 1u; });
    next("the backup without a new term", GM_UNAUTHORIZED, [&](Group &g) { take_over(g, kMac); g.revision = 6u; });
    next("an ordinary member takes over", GM_UNAUTHORIZED, [&](Group &g) { take_over(g, kHeadless); g.term = 3u; });
    next("a stranger", GM_UNAUTHORIZED, [](Group &g) { std::memset(g.members[kPc].public_key, 0, 31u); g.revision = 6u; });
    next("another group", GM_UNAUTHORIZED, [](Group &g) { g.id[15] = 8u; g.revision = 6u; });
}

void test_hostile_input() {
    const std::vector<uint8_t> good = encode(example(), "good");
    Group back;
    for (size_t size = 0u; size < good.size(); ++size) {
        check(decode({good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)}, back) == GM_BAD_MESSAGE, "cut short");
    }
    std::vector<uint8_t> longer = good;
    longer.push_back(0u);
    check(decode(longer, back) == GM_BAD_MESSAGE, "a byte too many");

    gm_group_config narrow = back.view();
    gm_group_member two[2]{};
    narrow.members = two;
    narrow.member_count = 2u;
    narrow.route_count = narrow.place_count = 0u;
    check(gm_group_decode({good.data(), good.size()}, &narrow) == GM_BUFFER_TOO_SMALL && narrow.member_count == 3u &&
              narrow.route_count == 9u && narrow.place_count == 2u,
          "lists that are too short learn the size");

    // Whatever arrives is either rejected or encodes to the same bytes again.
    std::mt19937 random(11u);
    size_t accepted = 0u;
    for (int round = 0; round < 20000; ++round) {
        std::vector<uint8_t> noise = good;
        for (uint32_t change = random() % 3u; change < 3u; ++change) {
            noise[random() % noise.size()] = random() % 2u == 0u ? static_cast<uint8_t>(random()) : static_cast<uint8_t>(random() % 4u);
        }
        const gm_status status = decode(noise, back);
        if (status == GM_OK) {
            ++accepted;
            check(encode(back, "noise") == noise, "an accepted group is unambiguous");
        } else {
            check(status == GM_BAD_MESSAGE && back.members.empty() && back.term == 0u, "a rejected one leaves no group behind");
        }
    }
    check(accepted > 100u && accepted < 19000u, "the noise reached both outcomes");
}

void test_largest() {
    Group group;
    for (uint32_t index = 0u; index < GM_GROUP_MAX_MEMBERS; ++index) {
        gm_group_member each = member(0u, index == 0u ? GM_GROUP_HUB : GM_GROUP_MEMBER, "x");
        each.public_key[0] = 1u;
        each.public_key[1] = static_cast<uint8_t>(index);
        group.members.push_back(each);
        if (index != 0u) {
            group.places.push_back({index - 1u, index, GM_INPUT_EDGE_RIGHT, 1u, 1u, 0});
        }
    }
    for (uint32_t index = 0u; index < GM_GROUP_MAX_ROUTES; ++index) {
        group.routes.push_back({GM_GROUP_SOUND, 1u, 0u, index + 1u, 1u});
    }
    Group back;
    const std::vector<uint8_t> bytes = encode(group, "the largest");
    check(decode(bytes, back) == GM_OK && back.members.size() == 256u && back.routes.size() == 1024u, "the largest comes back");
    group.routes.push_back({GM_GROUP_SOUND, 1u, 0u, 5000u, 1u});
    check(validate(group) == GM_LIMIT_EXCEEDED, "one route too many");
}
}

int main() {
    test_round_trip();
    test_sort();
    test_invalid();
    test_allows();
    test_next();
    test_hostile_input();
    test_largest();
    if (failures == 0) {
        std::puts("all group tests passed");
    }
    return failures == 0 ? 0 : 1;
}
