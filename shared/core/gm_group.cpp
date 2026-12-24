// The group's configuration: who belongs to it, what goes where, and how the monitors stand.
// The hub signs the encoded bytes, so every configuration has exactly one encoding.

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>
#include <tuple>
#include <vector>

namespace {
constexpr uint8_t kMagic[4] = {'G', 'M', 'G', '1'};
// What comes before a raw Ed25519 key in a SubjectPublicKeyInfo.
constexpr uint8_t kSpkiPrefix[GM_GROUP_SPKI_BYTES - GM_GROUP_KEY_BYTES] = {0x30, 0x2a, 0x30, 0x05, 0x06, 0x03,
                                                                           0x2b, 0x65, 0x70, 0x03, 0x21, 0x00};

void write_u16(uint8_t *output, uint32_t value) {
    output[0] = static_cast<uint8_t>(value >> 8u);
    output[1] = static_cast<uint8_t>(value);
}

void write_u32(uint8_t *output, uint32_t value) {
    write_u16(output, value >> 16u);
    write_u16(output + 2u, value & 0xFFFFu);
}

void write_u64(uint8_t *output, uint64_t value) {
    write_u32(output, static_cast<uint32_t>(value >> 32u));
    write_u32(output + 4u, static_cast<uint32_t>(value));
}

uint32_t read_u16(const uint8_t *input) { return static_cast<uint32_t>(input[0]) << 8u | input[1]; }
uint32_t read_u32(const uint8_t *input) { return read_u16(input) << 16u | read_u16(input + 2u); }
uint64_t read_u64(const uint8_t *input) { return static_cast<uint64_t>(read_u32(input)) << 32u | read_u32(input + 4u); }

bool all_zero(const uint8_t *bytes, size_t size) {
    return std::all_of(bytes, bytes + size, [](uint8_t byte) { return byte == 0u; });
}

bool readable(const gm_group_config *config) {
    return config != nullptr && config->struct_size >= sizeof(gm_group_config) &&
           (config->member_count == 0u || config->members != nullptr) &&
           (config->route_count == 0u || config->routes != nullptr) &&
           (config->place_count == 0u || config->places != nullptr);
}

bool counts_fit(const gm_group_config &config) {
    return config.member_count <= GM_GROUP_MAX_MEMBERS && config.route_count <= GM_GROUP_MAX_ROUTES &&
           config.place_count < GM_GROUP_MAX_MEMBERS;
}

size_t encoded_size(const gm_group_config &config) {
    return GM_GROUP_HEADER_BYTES + config.member_count * GM_GROUP_MEMBER_BYTES +
           config.route_count * GM_GROUP_ROUTE_BYTES + config.place_count * GM_GROUP_PLACE_BYTES;
}

// Shown on every member's screen, so nothing that could disturb the text around it.
bool valid_label(const uint8_t *text, size_t size) {
    if (size == 0u || size > GM_GROUP_LABEL_BYTES) {
        return false;
    }
    for (size_t index = 0u; index < size;) {
        const uint8_t lead = text[index];
        const size_t length = lead < 0x80u ? 1u : (lead & 0xE0u) == 0xC0u ? 2u : (lead & 0xF0u) == 0xE0u ? 3u : (lead & 0xF8u) == 0xF0u ? 4u : 0u;
        if (length == 0u || length > size - index) {
            return false;
        }
        uint32_t point = length == 1u ? lead : lead & (0x7Fu >> length);
        for (size_t next = 1u; next < length; ++next) {
            const uint8_t byte = text[index + next];
            if ((byte & 0xC0u) != 0x80u) {
                return false;
            }
            point = point << 6u | (byte & 0x3Fu);
        }
        constexpr std::array<uint32_t, 5> kSmallest{0u, 0u, 0x80u, 0x800u, 0x10000u};
        const bool control = point < 0x20u || (point >= 0x7Fu && point < 0xA0u) || point == 0x2028u || point == 0x2029u;
        const bool turns_text = point == 0x061Cu || point == 0x200Eu || point == 0x200Fu ||
                                (point >= 0x202Au && point <= 0x202Eu) || (point >= 0x2066u && point <= 0x2069u);
        if (point < kSmallest[length] || point > 0x10FFFFu || (point >= 0xD800u && point <= 0xDFFFu) || control || turns_text) {
            return false;
        }
        index += length;
    }
    return true;
}

size_t label_size(const gm_group_member &member) {
    return static_cast<size_t>(std::find(member.label, member.label + sizeof(member.label), '\0') - member.label);
}

bool key_less(const gm_group_member &a, const gm_group_member &b) {
    return std::memcmp(a.public_key, b.public_key, sizeof(a.public_key)) < 0;
}

bool same_key(const gm_group_member &a, const gm_group_member &b) {
    return std::memcmp(a.public_key, b.public_key, sizeof(a.public_key)) == 0;
}

auto route_order(const gm_group_route &r) { return std::make_tuple(r.kind, r.to, r.to_device, r.from, r.from_device); }

bool valid_members(const gm_group_config &config) {
    size_t hubs = 0u;
    size_t backups = 0u;
    for (size_t index = 0u; index < config.member_count; ++index) {
        const gm_group_member &member = config.members[index];
        if (all_zero(member.public_key, sizeof(member.public_key)) || member.role > GM_GROUP_BACKUP ||
            !valid_label(reinterpret_cast<const uint8_t *>(member.label), label_size(member)) ||
            (index != 0u && !key_less(config.members[index - 1u], member))) {
            return false;
        }
        hubs += member.role == GM_GROUP_HUB ? 1u : 0u;
        backups += member.role == GM_GROUP_BACKUP ? 1u : 0u;
    }
    return hubs == 1u && backups <= 1u;
}

bool valid_route(const gm_group_route &route, size_t members) {
    if (route.from >= members) {
        return false;
    }
    if (route.kind == GM_GROUP_CLIPBOARD) {
        return route.to == GM_GROUP_NOBODY && route.from_device == 0u && route.to_device == 0u;
    }
    if (route.to >= members || route.to == route.from) {
        return false;
    }
    switch (route.kind) {
    case GM_GROUP_SOUND:
    case GM_GROUP_MICROPHONE:
    case GM_GROUP_CAMERA:
        return route.from_device != 0u && route.to_device != 0u;
    case GM_GROUP_INPUT:
        return route.from_device == 0u && route.to_device == 0u;
    case GM_GROUP_SCREEN:
        return route.from_device != 0u;
    default:
        return false;
    }
}

bool valid_routes(const gm_group_config &config) {
    for (size_t index = 0u; index < config.route_count; ++index) {
        const gm_group_route &route = config.routes[index];
        if (!valid_route(route, config.member_count)) {
            return false;
        }
        if (index == 0u) {
            continue;
        }
        const gm_group_route &before = config.routes[index - 1u];
        if (!(route_order(before) < route_order(route))) {
            return false;
        }
        // One virtual microphone or camera can show only one source. Sorted, two would be neighbours.
        if ((route.kind == GM_GROUP_MICROPHONE || route.kind == GM_GROUP_CAMERA) && before.kind == route.kind &&
            before.to == route.to && before.to_device == route.to_device) {
            return false;
        }
    }
    return true;
}

bool valid_places(const gm_group_config &config) {
    std::vector<size_t> beside(config.member_count, config.member_count); // Which one each is attached to.
    for (size_t index = 0u; index < config.place_count; ++index) {
        const gm_group_place &place = config.places[index];
        if (place.member >= config.member_count || place.other >= config.member_count || place.member == place.other ||
            place.edge < GM_INPUT_EDGE_LEFT || place.edge > GM_INPUT_EDGE_BOTTOM || place.monitor == 0u ||
            place.other_monitor == 0u || place.offset < -GM_MONITOR_MAX_POSITION || place.offset > GM_MONITOR_MAX_POSITION ||
            (index != 0u && config.places[index - 1u].other >= place.other)) {
            return false;
        }
        beside[place.other] = place.member;
    }
    for (size_t start = 0u; start < beside.size(); ++start) {
        size_t at = start;
        for (size_t steps = 0u; beside[at] < beside.size(); ++steps) {
            if (steps == beside.size()) {
                return false; // In a circle.
            }
            at = beside[at];
        }
    }
    return true;
}
}

extern "C" {

gm_status gm_group_validate(const gm_group_config *config) {
    if (!readable(config)) {
        return GM_BAD_ARGUMENT;
    }
    if (!counts_fit(*config)) {
        return GM_LIMIT_EXCEEDED;
    }
    return !all_zero(config->group_id, sizeof(config->group_id)) && config->term != 0u && config->revision != 0u &&
                   valid_members(*config) && valid_routes(*config) && valid_places(*config)
               ? GM_OK
               : GM_BAD_ARGUMENT;
}

gm_status gm_group_sort(gm_group_config *config) {
    if (!readable(config)) {
        return GM_BAD_ARGUMENT;
    }
    if (!counts_fit(*config)) {
        return GM_LIMIT_EXCEEDED;
    }
    const size_t count = config->member_count;
    const auto known = [count](uint32_t position) { return position < count; };
    // Check first, so that a refused configuration is left as it was.
    if (!std::all_of(config->routes, config->routes + config->route_count, [&](const gm_group_route &r) {
            return known(r.from) && (known(r.to) || (r.kind == GM_GROUP_CLIPBOARD && r.to == GM_GROUP_NOBODY));
        }) ||
        !std::all_of(config->places, config->places + config->place_count,
                     [&](const gm_group_place &p) { return known(p.member) && known(p.other); })) {
        return GM_BAD_ARGUMENT;
    }
    std::vector<uint32_t> order(count);
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(),
                     [&](uint32_t a, uint32_t b) { return key_less(config->members[a], config->members[b]); });
    std::vector<uint32_t> moved_to(count);
    std::vector<gm_group_member> members(count);
    for (uint32_t index = 0u; index < count; ++index) {
        members[index] = config->members[order[index]];
        moved_to[order[index]] = index;
    }
    std::copy(members.begin(), members.end(), config->members);
    for (size_t index = 0u; index < config->route_count; ++index) {
        gm_group_route &route = config->routes[index];
        route.from = moved_to[route.from];
        route.to = route.to == GM_GROUP_NOBODY ? route.to : moved_to[route.to];
    }
    for (size_t index = 0u; index < config->place_count; ++index) {
        config->places[index].member = moved_to[config->places[index].member];
        config->places[index].other = moved_to[config->places[index].other];
    }
    std::sort(config->routes, config->routes + config->route_count,
              [](const gm_group_route &a, const gm_group_route &b) { return route_order(a) < route_order(b); });
    std::sort(config->places, config->places + config->place_count,
              [](const gm_group_place &a, const gm_group_place &b) { return a.other < b.other; });
    return GM_OK;
}

gm_status gm_group_encode(const gm_group_config *config, gm_mut_bytes output, size_t *written) {
    if (written == nullptr || (output.size != 0u && output.data == nullptr)) {
        return GM_BAD_ARGUMENT;
    }
    *written = 0u;
    if (const gm_status status = gm_group_validate(config); status != GM_OK) {
        return status;
    }
    const size_t size = encoded_size(*config);
    *written = size;
    if (output.size < size) {
        return GM_BUFFER_TOO_SMALL;
    }
    uint8_t *at = output.data;
    std::memset(at, 0, size);
    std::memcpy(at, kMagic, sizeof(kMagic));
    std::memcpy(at + 4u, config->group_id, GM_GROUP_ID_BYTES);
    write_u32(at + 20u, config->term);
    write_u32(at + 24u, config->revision);
    write_u16(at + 28u, static_cast<uint32_t>(config->member_count));
    write_u16(at + 30u, static_cast<uint32_t>(config->route_count));
    write_u16(at + 32u, static_cast<uint32_t>(config->place_count));
    at += GM_GROUP_HEADER_BYTES;
    for (size_t index = 0u; index < config->member_count; ++index, at += GM_GROUP_MEMBER_BYTES) {
        const gm_group_member &member = config->members[index];
        const size_t length = label_size(member);
        std::memcpy(at, member.public_key, GM_GROUP_KEY_BYTES);
        at[32] = static_cast<uint8_t>(member.role);
        at[33] = static_cast<uint8_t>(length);
        std::memcpy(at + 36u, member.label, length);
    }
    for (size_t index = 0u; index < config->route_count; ++index, at += GM_GROUP_ROUTE_BYTES) {
        const gm_group_route &route = config->routes[index];
        at[0] = static_cast<uint8_t>(route.kind);
        write_u16(at + 2u, route.from);
        write_u16(at + 4u, route.to);
        write_u64(at + 8u, route.from_device);
        write_u64(at + 16u, route.to_device);
    }
    for (size_t index = 0u; index < config->place_count; ++index, at += GM_GROUP_PLACE_BYTES) {
        const gm_group_place &place = config->places[index];
        write_u16(at, place.member);
        write_u16(at + 2u, place.other);
        at[4] = static_cast<uint8_t>(place.edge);
        write_u32(at + 8u, place.monitor);
        write_u32(at + 12u, place.other_monitor);
        write_u32(at + 16u, static_cast<uint32_t>(place.offset));
    }
    return GM_OK;
}

gm_status gm_group_decode(gm_bytes input, gm_group_config *config) {
    if (!readable(config) || (input.size != 0u && input.data == nullptr)) {
        return GM_BAD_ARGUMENT;
    }
    const size_t member_capacity = config->member_count;
    const size_t route_capacity = config->route_count;
    const size_t place_capacity = config->place_count;
    config->abi_version = GM_ABI_VERSION;
    std::memset(config->group_id, 0, sizeof(config->group_id));
    config->term = config->revision = 0u;
    config->member_count = config->route_count = config->place_count = 0u;
    if (input.size < GM_GROUP_HEADER_BYTES || std::memcmp(input.data, kMagic, sizeof(kMagic)) != 0 ||
        !all_zero(input.data + 34u, GM_GROUP_HEADER_BYTES - 34u)) {
        return GM_BAD_MESSAGE;
    }
    gm_group_config found = *config;
    std::memcpy(found.group_id, input.data + 4u, GM_GROUP_ID_BYTES);
    found.term = read_u32(input.data + 20u);
    found.revision = read_u32(input.data + 24u);
    found.member_count = read_u16(input.data + 28u);
    found.route_count = read_u16(input.data + 30u);
    found.place_count = read_u16(input.data + 32u);
    if (!counts_fit(found) || input.size != encoded_size(found)) {
        return GM_BAD_MESSAGE;
    }
    if (found.member_count > member_capacity || found.route_count > route_capacity || found.place_count > place_capacity) {
        config->member_count = found.member_count;
        config->route_count = found.route_count;
        config->place_count = found.place_count;
        return GM_BUFFER_TOO_SMALL;
    }
    const uint8_t *at = input.data + GM_GROUP_HEADER_BYTES;
    bool good = true;
    for (size_t index = 0u; index < found.member_count; ++index, at += GM_GROUP_MEMBER_BYTES) {
        gm_group_member &member = found.members[index];
        member = {};
        std::memcpy(member.public_key, at, GM_GROUP_KEY_BYTES);
        member.role = at[32];
        const size_t length = at[33];
        if (length > GM_GROUP_LABEL_BYTES || at[34] != 0u || at[35] != 0u ||
            !all_zero(at + 36u + length, GM_GROUP_LABEL_BYTES - length) ||
            std::memchr(at + 36u, 0, length) != nullptr) {
            good = false;
            continue;
        }
        std::memcpy(member.label, at + 36u, length);
    }
    for (size_t index = 0u; index < found.route_count; ++index, at += GM_GROUP_ROUTE_BYTES) {
        found.routes[index] = gm_group_route{at[0], read_u16(at + 2u), read_u16(at + 4u), read_u64(at + 8u), read_u64(at + 16u)};
        good = good && at[1] == 0u && at[6] == 0u && at[7] == 0u;
    }
    for (size_t index = 0u; index < found.place_count; ++index, at += GM_GROUP_PLACE_BYTES) {
        found.places[index] = gm_group_place{read_u16(at), read_u16(at + 2u), at[4], read_u32(at + 8u), read_u32(at + 12u),
                                             static_cast<int32_t>(read_u32(at + 16u))};
        good = good && at[5] == 0u && at[6] == 0u && at[7] == 0u;
    }
    if (!good || gm_group_validate(&found) != GM_OK) {
        return GM_BAD_MESSAGE;
    }
    *config = found;
    return GM_OK;
}

uint32_t gm_group_find(const gm_group_config *config, gm_bytes public_key) {
    if (!readable(config) || public_key.data == nullptr || public_key.size != GM_GROUP_KEY_BYTES) {
        return GM_GROUP_NOBODY;
    }
    for (uint32_t index = 0u; index < config->member_count; ++index) {
        if (std::memcmp(config->members[index].public_key, public_key.data, GM_GROUP_KEY_BYTES) == 0) {
            return index;
        }
    }
    return GM_GROUP_NOBODY;
}

uint32_t gm_group_hub(const gm_group_config *config) {
    if (!readable(config)) {
        return GM_GROUP_NOBODY;
    }
    for (uint32_t index = 0u; index < config->member_count; ++index) {
        if (config->members[index].role == GM_GROUP_HUB) {
            return index;
        }
    }
    return GM_GROUP_NOBODY;
}

uint32_t gm_group_allows(const gm_group_config *config, const gm_group_route *wanted) {
    if (!readable(config) || wanted == nullptr) {
        return 0u;
    }
    return std::any_of(config->routes, config->routes + config->route_count,
                       [&](const gm_group_route &route) { return route_order(route) == route_order(*wanted); })
               ? 1u
               : 0u;
}

gm_status gm_group_check_next(const gm_group_config *current, const gm_group_config *next) {
    if (gm_group_validate(current) != GM_OK || gm_group_validate(next) != GM_OK) {
        return GM_BAD_ARGUMENT;
    }
    if (std::memcmp(current->group_id, next->group_id, GM_GROUP_ID_BYTES) != 0) {
        return GM_UNAUTHORIZED;
    }
    if (std::tie(next->term, next->revision) <= std::tie(current->term, current->revision)) {
        return GM_STATE_CONFLICT;
    }
    const gm_group_member &signer = next->members[gm_group_hub(next)];
    for (size_t index = 0u; index < current->member_count; ++index) {
        const gm_group_member &member = current->members[index];
        if (same_key(member, signer)) {
            // Only a new term can make the backup the hub.
            const bool allowed = member.role == GM_GROUP_HUB || (member.role == GM_GROUP_BACKUP && next->term > current->term);
            return allowed ? GM_OK : GM_UNAUTHORIZED;
        }
    }
    return GM_UNAUTHORIZED;
}

gm_status gm_group_key_spki(gm_bytes public_key, gm_mut_bytes output) {
    if (public_key.data == nullptr || public_key.size != GM_GROUP_KEY_BYTES || output.data == nullptr ||
        output.size != GM_GROUP_SPKI_BYTES) {
        return GM_BAD_ARGUMENT;
    }
    std::memcpy(output.data, kSpkiPrefix, sizeof(kSpkiPrefix));
    std::memcpy(output.data + sizeof(kSpkiPrefix), public_key.data, GM_GROUP_KEY_BYTES);
    return GM_OK;
}
}
