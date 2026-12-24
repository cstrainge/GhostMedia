// What a routing screen may offer, and why a route does nothing. The same rules for every app.

#include <ghostmedia/gm_core.h>

#include <algorithm>

namespace {

bool usable(const gm_group_config *config, const gm_route_member *known, size_t count) {
    return gm_group_validate(config) == GM_OK && known != nullptr && count == config->member_count &&
           std::all_of(known, known + count, [](const gm_route_member &each) { return each.device_count == 0u || each.devices != nullptr; });
}

bool has_devices(uint32_t kind) {
    return kind == GM_GROUP_SOUND || kind == GM_GROUP_MICROPHONE || kind == GM_GROUP_CAMERA || kind == GM_GROUP_SCREEN;
}

const gm_member_device *find_device(const gm_route_member &member, uint32_t kind, uint32_t part, uint64_t id) {
    const auto end = member.devices + member.device_count;
    const auto found = std::find_if(member.devices, end, [&](const gm_member_device &each) {
        return each.id == id && each.kind == kind && each.part == part;
    });
    return found == end ? nullptr : found;
}

uint32_t from_state(uint32_t state) {
    switch (state) {
    case GM_MEMBER_DEVICE_READY: return GM_ROUTE_READY;
    case GM_MEMBER_DEVICE_NOT_PERMITTED: return GM_ROUTE_NOT_PERMITTED;
    case GM_MEMBER_DEVICE_STOPPED: return GM_ROUTE_STOPPED;
    case GM_MEMBER_DEVICE_MISSING: return GM_ROUTE_MISSING;
    default: return GM_ROUTE_UNKNOWN;
    }
}

uint32_t end_state(const gm_route_member &member, uint32_t kind, uint32_t part, uint64_t device) {
    if (member.reached == 0u) {
        return GM_ROUTE_AWAY;
    }
    if (member.listed == 0u) {
        return GM_ROUTE_UNKNOWN;
    }
    if (kind == GM_GROUP_CLIPBOARD) {
        return from_state(member.clipboard_state);
    }
    if (kind == GM_GROUP_INPUT) {
        return part == GM_MEMBER_PROVIDES ? GM_ROUTE_READY : from_state(member.input_state);
    }
    if (device == 0u) {
        return GM_ROUTE_READY; // A screen, shown wherever the settings there say.
    }
    const gm_member_device *const found = find_device(member, kind, part, device);
    return found == nullptr ? GM_ROUTE_MISSING : from_state(found->state);
}

bool same_route(const gm_group_route &a, const gm_group_route &b) {
    return a.kind == b.kind && a.from == b.from && a.to == b.to && a.from_device == b.from_device && a.to_device == b.to_device;
}

bool has_route(const gm_group_config &config, const gm_group_route &wanted) {
    return std::any_of(config.routes, config.routes + config.route_count, [&](const gm_group_route &each) { return same_route(each, wanted); });
}

bool real_port(const gm_group_config &config, const gm_route_member *known, const gm_route_port &port) {
    if (port.member >= config.member_count) {
        return false;
    }
    if (has_devices(port.kind)) {
        return (port.part == GM_MEMBER_PROVIDES || port.part == GM_MEMBER_USES) &&
               find_device(known[port.member], port.kind, port.part, port.device) != nullptr;
    }
    return port.device == 0u && (port.kind == GM_GROUP_CLIPBOARD ||
                                 (port.kind == GM_GROUP_INPUT && (port.part == GM_MEMBER_PROVIDES || port.part == GM_MEMBER_USES)));
}
}

extern "C" {

gm_status gm_route_state(const gm_group_config *config, const gm_route_member *known, size_t count, const gm_group_route *route,
                         uint32_t *state, uint32_t *member) {
    if (state == nullptr || member == nullptr || route == nullptr || !usable(config, known, count) || !has_route(*config, *route)) {
        return GM_BAD_ARGUMENT;
    }
    *state = end_state(known[route->from], route->kind, GM_MEMBER_PROVIDES, route->from_device);
    *member = route->from;
    if (route->to != GM_GROUP_NOBODY) {
        // The worse of the two ends, since fixing the other one alone would not help.
        const uint32_t other = end_state(known[route->to], route->kind, GM_MEMBER_USES, route->to_device);
        if (other > *state) {
            *state = other;
            *member = route->to;
        }
    }
    if (*state == GM_ROUTE_READY) {
        *member = GM_GROUP_NOBODY;
    }
    return GM_OK;
}

gm_status gm_route_join(const gm_group_config *config, const gm_route_member *known, size_t count, const gm_route_port *a,
                        const gm_route_port *b, gm_route_edit *edit) {
    if (a == nullptr || b == nullptr || edit == nullptr || !usable(config, known, count) || !real_port(*config, known, *a) ||
        !real_port(*config, known, *b)) {
        return GM_BAD_ARGUMENT;
    }
    *edit = {};
    const auto verdict = [edit](gm_route_verdict value) {
        edit->verdict = value;
        return GM_OK;
    };
    if (a->kind != b->kind) {
        return verdict(GM_ROUTE_OTHER_KIND);
    }
    if (a->member == b->member) {
        return verdict(GM_ROUTE_SAME_COMPUTER);
    }
    gm_group_route wanted[2]{};
    uint32_t wanted_count = 1u;
    if (a->kind == GM_GROUP_CLIPBOARD) {
        wanted[0] = {GM_GROUP_CLIPBOARD, a->member, GM_GROUP_NOBODY, 0u, 0u};
        wanted[1] = {GM_GROUP_CLIPBOARD, b->member, GM_GROUP_NOBODY, 0u, 0u};
        wanted_count = 2u;
    } else {
        if (a->part == b->part) {
            return verdict(GM_ROUTE_SAME_SIDE);
        }
        const gm_route_port &from = a->part == GM_MEMBER_PROVIDES ? *a : *b;
        const gm_route_port &to = a->part == GM_MEMBER_PROVIDES ? *b : *a;
        wanted[0] = {a->kind, from.member, to.member, from.device, to.device};
    }
    gm_route_edit found{};
    for (uint32_t index = 0u; index < wanted_count; ++index) {
        if (!has_route(*config, wanted[index])) {
            found.add[found.add_count++] = wanted[index];
        }
    }
    if (found.add_count == 0u) {
        return verdict(GM_ROUTE_EXISTS);
    }
    found.verdict = GM_ROUTE_FITS;
    if (a->kind == GM_GROUP_MICROPHONE || a->kind == GM_GROUP_CAMERA) {
        // A virtual microphone or camera shows one source.
        for (size_t index = 0u; index < config->route_count; ++index) {
            const gm_group_route &each = config->routes[index];
            if (each.kind == a->kind && each.to == wanted[0].to && each.to_device == wanted[0].to_device) {
                found.remove = each;
                found.verdict = GM_ROUTE_REPLACES;
            }
        }
    }
    if (config->route_count + found.add_count - (found.verdict == GM_ROUTE_REPLACES ? 1u : 0u) > GM_GROUP_MAX_ROUTES) {
        return verdict(GM_ROUTE_FULL);
    }
    *edit = found;
    return GM_OK;
}
}
