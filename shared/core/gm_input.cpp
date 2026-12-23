// The input connection: how it attaches to a session, and its fixed-size messages.

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr uint8_t kAttachMagic[4] = {'G', 'M', 'I', '2'};
constexpr uint32_t kKeyboardPage = 0x07u;
constexpr uint32_t kConsumerPage = 0x0Cu;

void write_u16(uint8_t *output, uint32_t value) {
    output[0] = static_cast<uint8_t>(value >> 8u);
    output[1] = static_cast<uint8_t>(value);
}

void write_u32(uint8_t *output, uint32_t value) {
    write_u16(output, value >> 16u);
    write_u16(output + 2u, value & 0xFFFFu);
}

uint32_t read_u16(const uint8_t *input) {
    return static_cast<uint32_t>(input[0]) << 8u | input[1];
}

uint32_t read_u32(const uint8_t *input) {
    return read_u16(input) << 16u | read_u16(input + 2u);
}

template <typename T> bool valid(const T *value) {
    return value != nullptr && value->struct_size >= sizeof(T);
}

template <typename T> void clear(T *value) {
    const size_t caller_size = value->struct_size;
    std::memset(value, 0, sizeof(T));
    value->struct_size = caller_size;
    value->abi_version = GM_ABI_VERSION;
}

bool within(uint32_t value, uint32_t first, uint32_t last) {
    return value >= first && value <= last;
}

bool valid_usage(uint32_t page, uint32_t usage) {
    // Usages 1 through 3 of the keyboard page are error reports, not keys.
    return (page == kKeyboardPage && within(usage, 4u, 0xE7u)) || (page == kConsumerPage && within(usage, 1u, 0x3FFu));
}

bool valid_message(const gm_input_message &m) {
    if (m.control == 0u || m.sequence == 0u) {
        return false;
    }
    bool state = m.state == 0u;
    bool code = m.code == 0u;
    bool page = m.usage_page == 0u;
    bool totals = m.total_x == 0 && m.total_y == 0;
    bool wheel = m.wheel_vertical == 0 && m.wheel_horizontal == 0;
    bool time = m.time_us == 0u;
    bool place = m.monitor == 0u && m.edge == 0u;
    switch (m.kind) {
    case GM_INPUT_ENTER:
        state = within(m.state, GM_INPUT_EDGE_LEFT, GM_INPUT_EDGE_BOTTOM);
        code = m.code <= 0xFFFFu;
        place = m.monitor != 0u && m.edge == 0u;
        break;
    case GM_INPUT_ACCEPT:
        break;
    case GM_INPUT_REFUSE:
        state = within(m.state, GM_INPUT_REFUSED_PERMISSION, GM_INPUT_REFUSED_UNAVAILABLE);
        break;
    case GM_INPUT_MOVE:
        totals = true;
        break;
    case GM_INPUT_BUTTON:
        state = m.state <= 1u;
        code = within(m.code, 1u, GM_INPUT_MAX_BUTTON);
        totals = true;
        break;
    case GM_INPUT_WHEEL:
        state = m.state <= GM_INPUT_SCROLL_FINE;
        totals = true;
        wheel = !wheel && within(static_cast<uint32_t>(m.wheel_vertical) + GM_INPUT_MAX_WHEEL, 0u, 2u * GM_INPUT_MAX_WHEEL) &&
                within(static_cast<uint32_t>(m.wheel_horizontal) + GM_INPUT_MAX_WHEEL, 0u, 2u * GM_INPUT_MAX_WHEEL);
        break;
    case GM_INPUT_KEY:
        state = m.state <= 1u;
        code = page = valid_usage(m.usage_page, m.code);
        break;
    case GM_INPUT_LEAVE:
        state = within(m.state, GM_INPUT_LEAVE_EDGE, GM_INPUT_LEAVE_ENDING);
        if (m.state == GM_INPUT_LEAVE_EDGE) {
            code = m.code <= 0xFFFFu;
            place = m.monitor != 0u && within(m.edge, GM_INPUT_EDGE_LEFT, GM_INPUT_EDGE_BOTTOM);
        }
        break;
    case GM_INPUT_ALIVE:
    case GM_INPUT_ALIVE_REPLY:
        time = true;
        break;
    default:
        return false;
    }
    return state && code && page && totals && wheel && time && place;
}

bool valid_desk_message(const gm_desk_message &m) {
    const auto in_list = [&m](uint32_t longest) { return within(m.count, 1u, longest) && within(m.number, 1u, m.count); };
    if (m.sequence == 0u) {
        return false;
    }
    switch (m.kind) {
    case GM_INPUT_MONITOR: {
        // Alone it must be a valid list, but for which one is the main one.
        gm_monitor alone = m.monitor;
        alone.main = 1u;
        return in_list(GM_MAX_MONITORS) && m.monitor.main <= 1u && gm_desk_validate_monitors(&alone, 1u) == GM_OK;
    }
    case GM_INPUT_EXIT: {
        const gm_desk_exit &exit = m.exit;
        if (m.number == 0u && m.count == 0u) {
            return exit.edge == 0u && exit.monitor == 0u && exit.first == 0u && exit.last == 0u;
        }
        return in_list(GM_MAX_DESK_EXITS) && within(exit.edge, GM_INPUT_EDGE_LEFT, GM_INPUT_EDGE_BOTTOM) && exit.monitor != 0u &&
               exit.first <= exit.last && exit.last <= 0xFFFFu;
    }
    case GM_INPUT_PLACE: {
        const gm_desk_place &place = m.place;
        const bool none = place.revision == 0u && place.edge == 0u && place.monitor == 0u && place.other_monitor == 0u && place.offset == 0;
        return m.number == 0u && m.count == 0u && (none || gm_desk_validate_place(&place) == GM_OK);
    }
    default:
        return false;
    }
}
}

gm_status gm_desk_encode_message(const gm_desk_message *message, gm_mut_bytes output) {
    if (!valid(message) || message->abi_version != GM_ABI_VERSION || output.data == nullptr || !valid_desk_message(*message)) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_INPUT_MESSAGE_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    uint8_t *const wire = output.data;
    std::memset(wire, 0, GM_INPUT_MESSAGE_BYTES);
    wire[0] = static_cast<uint8_t>(message->kind);
    write_u32(wire + 8u, message->sequence);
    if (message->kind == GM_INPUT_PLACE) {
        wire[1] = static_cast<uint8_t>(message->place.edge);
        write_u32(wire + 4u, message->place.monitor);
        write_u32(wire + 12u, static_cast<uint32_t>(message->place.offset));
        write_u32(wire + 16u, message->place.revision);
        write_u32(wire + 20u, message->place.other_monitor);
        return GM_OK;
    }
    wire[2] = static_cast<uint8_t>(message->number);
    wire[3] = static_cast<uint8_t>(message->count);
    if (message->kind == GM_INPUT_EXIT) {
        wire[1] = static_cast<uint8_t>(message->exit.edge);
        write_u32(wire + 4u, message->exit.monitor);
        write_u16(wire + 20u, message->exit.first);
        write_u16(wire + 22u, message->exit.last);
        return GM_OK;
    }
    wire[1] = static_cast<uint8_t>(message->monitor.main);
    write_u32(wire + 4u, message->monitor.id);
    write_u32(wire + 12u, static_cast<uint32_t>(message->monitor.x));
    write_u32(wire + 16u, static_cast<uint32_t>(message->monitor.y));
    write_u16(wire + 20u, message->monitor.width);
    write_u16(wire + 22u, message->monitor.height);
    write_u16(wire + 24u, message->monitor.pixel_width);
    write_u16(wire + 26u, message->monitor.pixel_height);
    return GM_OK;
}

gm_status gm_desk_decode_message(gm_bytes input, gm_desk_message *out_message) {
    if (!valid(out_message) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_message);
    if (input.size != GM_INPUT_MESSAGE_BYTES) {
        return GM_BAD_MESSAGE;
    }
    const uint8_t *const wire = input.data;
    gm_desk_message m{};
    m.struct_size = out_message->struct_size;
    m.abi_version = GM_ABI_VERSION;
    m.kind = wire[0];
    m.sequence = read_u32(wire + 8u);
    if (m.kind == GM_INPUT_PLACE) {
        m.place = gm_desk_place{read_u32(wire + 16u), wire[1], read_u32(wire + 4u), read_u32(wire + 20u),
                                static_cast<int32_t>(read_u32(wire + 12u))};
    } else {
        m.number = wire[2];
        m.count = wire[3];
        if (m.kind == GM_INPUT_EXIT) {
            m.exit = gm_desk_exit{wire[1], read_u32(wire + 4u), read_u16(wire + 20u), read_u16(wire + 22u)};
        } else {
            m.monitor = gm_monitor{read_u32(wire + 4u), wire[1], static_cast<int32_t>(read_u32(wire + 12u)),
                                   static_cast<int32_t>(read_u32(wire + 16u)), read_u16(wire + 20u), read_u16(wire + 22u),
                                   read_u16(wire + 24u), read_u16(wire + 26u)};
        }
    }
    // Encoding it again shows whether any byte that it does not use is set.
    uint8_t again[GM_INPUT_MESSAGE_BYTES];
    if (gm_desk_encode_message(&m, gm_mut_bytes{again, sizeof(again)}) != GM_OK || !std::equal(again, again + sizeof(again), wire)) {
        return GM_BAD_MESSAGE;
    }
    *out_message = m;
    return GM_OK;
}

gm_status gm_input_encode_attach(const gm_input_attach *attach, gm_mut_bytes output) {
    if (!valid(attach) || attach->abi_version != GM_ABI_VERSION || attach->stream_id == 0u || output.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_INPUT_ATTACH_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    std::memcpy(output.data, kAttachMagic, sizeof(kAttachMagic));
    std::memcpy(output.data + 4u, attach->session_id, sizeof(attach->session_id));
    write_u32(output.data + 20u, attach->stream_id);
    std::memcpy(output.data + 24u, attach->token, sizeof(attach->token));
    return GM_OK;
}

gm_status gm_input_decode_attach(gm_bytes input, gm_input_attach *out_attach) {
    if (!valid(out_attach) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_attach);
    if (input.size != GM_INPUT_ATTACH_BYTES || !std::equal(kAttachMagic, kAttachMagic + 4, input.data) ||
        read_u32(input.data + 20u) == 0u) {
        return GM_BAD_MESSAGE;
    }
    std::memcpy(out_attach->session_id, input.data + 4u, sizeof(out_attach->session_id));
    out_attach->stream_id = read_u32(input.data + 20u);
    std::memcpy(out_attach->token, input.data + 24u, sizeof(out_attach->token));
    return GM_OK;
}

gm_status gm_input_encode_message(const gm_input_message *message, gm_mut_bytes output) {
    if (!valid(message) || message->abi_version != GM_ABI_VERSION || output.data == nullptr || !valid_message(*message)) {
        return GM_BAD_ARGUMENT;
    }
    if (output.size < GM_INPUT_MESSAGE_BYTES) {
        return GM_BUFFER_TOO_SMALL;
    }
    const bool wheel = message->kind == GM_INPUT_WHEEL;
    output.data[0] = static_cast<uint8_t>(message->kind);
    output.data[1] = static_cast<uint8_t>(message->state);
    write_u16(output.data + 2u, message->code);
    write_u32(output.data + 4u, message->control);
    write_u32(output.data + 8u, message->sequence);
    write_u32(output.data + 12u, static_cast<uint32_t>(message->total_x));
    write_u32(output.data + 16u, static_cast<uint32_t>(message->total_y));
    write_u32(output.data + 20u, message->usage_page);
    write_u32(output.data + 24u, wheel ? static_cast<uint32_t>(message->wheel_vertical) : static_cast<uint32_t>(message->time_us >> 32u));
    write_u32(output.data + 28u, wheel ? static_cast<uint32_t>(message->wheel_horizontal) : static_cast<uint32_t>(message->time_us));
    if (message->kind == GM_INPUT_ENTER) {
        write_u32(output.data + 20u, message->monitor);
    } else if (message->kind == GM_INPUT_LEAVE) {
        output.data[20] = static_cast<uint8_t>(message->edge);
        write_u32(output.data + 24u, message->monitor);
    }
    return GM_OK;
}

gm_status gm_input_decode_message(gm_bytes input, gm_input_message *out_message) {
    if (!valid(out_message) || input.data == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    clear(out_message);
    if (input.size != GM_INPUT_MESSAGE_BYTES) {
        return GM_BAD_MESSAGE;
    }
    gm_input_message m{};
    m.kind = input.data[0];
    m.state = input.data[1];
    m.code = read_u16(input.data + 2u);
    m.control = read_u32(input.data + 4u);
    m.sequence = read_u32(input.data + 8u);
    m.total_x = static_cast<int32_t>(read_u32(input.data + 12u));
    m.total_y = static_cast<int32_t>(read_u32(input.data + 16u));
    if (m.kind == GM_INPUT_ENTER) {
        m.monitor = read_u32(input.data + 20u);
    } else if (m.kind == GM_INPUT_LEAVE) {
        m.edge = input.data[20];
        m.usage_page = read_u32(input.data + 20u) & 0xFFFFFFu; // Unused, so anything here is rejected.
    } else {
        m.usage_page = read_u32(input.data + 20u);
    }
    if (m.kind == GM_INPUT_LEAVE) {
        m.monitor = read_u32(input.data + 24u);
        m.time_us = read_u32(input.data + 28u);
    } else if (m.kind == GM_INPUT_WHEEL) {
        m.wheel_vertical = static_cast<int32_t>(read_u32(input.data + 24u));
        m.wheel_horizontal = static_cast<int32_t>(read_u32(input.data + 28u));
    } else {
        m.time_us = static_cast<uint64_t>(read_u32(input.data + 24u)) << 32u | read_u32(input.data + 28u);
    }
    if (!valid_message(m)) {
        return GM_BAD_MESSAGE;
    }
    m.struct_size = out_message->struct_size;
    m.abi_version = GM_ABI_VERSION;
    *out_message = m;
    return GM_OK;
}
