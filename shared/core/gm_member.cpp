#include <ghostmedia/gm_core.h>

#include "gm_json.h"
#include "gm_label.h"

#include <array>

// The control messages between members, docs/14. Decoding and encoding share one check, so
// that this side never sends what the other end would refuse.

namespace {
using namespace ghostmedia::json;
using Message = gm_member_message;

constexpr uint32_t kMaxU32 = std::numeric_limits<uint32_t>::max();
constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

struct Name {
    uint32_t value;
    std::string_view text;
};
constexpr std::array kKinds{
    Name{GM_MEMBER_SESSION_HELLO, "session.hello"},     Name{GM_MEMBER_TRANSPORT_BIND, "transport.bind"},
    Name{GM_MEMBER_GROUP_READ, "group.read"},           Name{GM_MEMBER_DEVICE_LIST, "device.list"},
    Name{GM_MEMBER_STREAM_OPEN, "stream.open"},         Name{GM_MEMBER_STREAM_START, "stream.start"},
    Name{GM_MEMBER_STREAM_STOP, "stream.stop"},         Name{GM_MEMBER_STREAM_CLOSE, "stream.close"},
    Name{GM_MEMBER_STREAM_REKEY, "stream.rekey"},       Name{GM_MEMBER_CAMERA_KEYFRAME, "camera.keyframe"},
    Name{GM_MEMBER_PING, "ping"},                       Name{GM_MEMBER_SESSION_CLOSE, "session.close"},
    Name{GM_MEMBER_EVENT_GROUP_CHANGED, "event.group.changed"},
    Name{GM_MEMBER_EVENT_DEVICE_CHANGED, "event.device.changed"},
    Name{GM_MEMBER_EVENT_STREAM_STOPPED, "event.stream.stopped"},
};
constexpr std::array kStreams{
    Name{GM_GROUP_SOUND, "sound"}, Name{GM_GROUP_MICROPHONE, "microphone"}, Name{GM_GROUP_CAMERA, "camera"},
    Name{GM_GROUP_INPUT, "input"}, Name{GM_GROUP_CLIPBOARD, "clipboard"},
};
constexpr std::array kDevices{
    Name{GM_GROUP_SOUND, "sound"}, Name{GM_GROUP_MICROPHONE, "microphone"}, Name{GM_GROUP_CAMERA, "camera"},
    Name{GM_GROUP_SCREEN, "screen"},
};
constexpr std::array kParts{Name{GM_MEMBER_PROVIDES, "provide"}, Name{GM_MEMBER_USES, "use"}};
constexpr std::array kDeviceStates{
    Name{GM_MEMBER_DEVICE_READY, "ready"}, Name{GM_MEMBER_DEVICE_MISSING, "missing"},
    Name{GM_MEMBER_DEVICE_NOT_PERMITTED, "not_permitted"}, Name{GM_MEMBER_DEVICE_STOPPED, "stopped"},
};
// The state in the result of a request about a stream.
constexpr std::array kStreamStates{
    Name{GM_MEMBER_STREAM_OPEN, "open"},   Name{GM_MEMBER_STREAM_START, "started"}, Name{GM_MEMBER_STREAM_STOP, "stopped"},
    Name{GM_MEMBER_STREAM_CLOSE, "closed"}, Name{GM_MEMBER_STREAM_REKEY, "rekeyed"}, Name{GM_MEMBER_CAMERA_KEYFRAME, "requested"},
};

template <size_t N> std::string_view name_of(const std::array<Name, N> &names, uint32_t value) {
    for (const Name &name : names) {
        if (name.value == value) {
            return name.text;
        }
    }
    return {};
}

template <size_t N> uint32_t value_of(const std::array<Name, N> &names, std::string_view text) {
    for (const Name &name : names) {
        if (name.text == text) {
            return name.value;
        }
    }
    return 0u;
}

template <size_t N> bool terminated(const char (&text)[N], size_t *size = nullptr) {
    const void *end = std::memchr(text, 0, N);
    if (end != nullptr && size != nullptr) {
        *size = static_cast<size_t>(static_cast<const char *>(end) - text);
    }
    return end != nullptr;
}

template <size_t N> bool any(const uint8_t (&bytes)[N]) {
    return std::any_of(bytes, bytes + N, [](uint8_t byte) { return byte != 0u; });
}

bool about_stream(uint32_t kind) {
    return !name_of(kStreamStates, kind).empty();
}

bool has_devices(uint32_t stream_kind) {
    return stream_kind == GM_GROUP_SOUND || stream_kind == GM_GROUP_MICROPHONE || stream_kind == GM_GROUP_CAMERA;
}

bool valid_port(uint32_t port) {
    return port != 0u && port <= 65535u;
}

bool valid_group(const gm_member_group &group) {
    return any(group.id) && group.term != 0u && group.revision != 0u;
}

bool valid_reason(const Message &m, bool required) {
    return terminated(m.reason) && ((m.reason[0] == '\0' && !required) || is_reason_string(m.reason));
}

bool valid_ping(const Message &m) {
    return terminated(m.token) && m.token[0] != '\0' && is_ascii(m.token);
}

bool valid_open(const Message &m) {
    if (name_of(kStreams, m.stream_kind).empty()) {
        return false;
    }
    if (has_devices(m.stream_kind) && (m.from_device == 0u || m.to_device == 0u)) {
        return false;
    }
    switch (m.stream_kind) {
    case GM_GROUP_SOUND:
        return gm_audio_profile_validate(&m.audio) == GM_OK && m.playout_target_ms >= 15u && m.playout_target_ms <= 120u;
    case GM_GROUP_MICROPHONE: return gm_microphone_profile_validate(&m.audio) == GM_OK;
    case GM_GROUP_CAMERA: return gm_video_profile_validate(&m.video) == GM_OK;
    default: return true;
    }
}

bool valid_devices(const Message &m) {
    if (m.device_count > GM_MEMBER_MAX_DEVICES || (m.more != 0u && m.device_count == 0u) ||
        name_of(kDeviceStates, m.input_state).empty() || name_of(kDeviceStates, m.clipboard_state).empty()) {
        return false;
    }
    size_t name_size = 0u;
    if (!terminated(m.name, &name_size) || !ghostmedia::valid_label(reinterpret_cast<const uint8_t *>(m.name), name_size)) {
        return false;
    }
    uint64_t last = 0u;
    for (uint32_t index = 0u; index < m.device_count; ++index) {
        const gm_member_device &device = m.devices[index];
        size_t size = 0u;
        if (device.id <= last || name_of(kDevices, device.kind).empty() || name_of(kParts, device.part).empty() ||
            name_of(kDeviceStates, device.state).empty() || !terminated(device.label, &size) ||
            !ghostmedia::valid_label(reinterpret_cast<const uint8_t *>(device.label), size)) {
            return false;
        }
        last = device.id;
    }
    return true;
}

bool valid_request(const Message &m) {
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO: return any(m.boot_id) && valid_port(m.udp_port) && (m.has_group == 0u || valid_group(m.group));
    case GM_MEMBER_TRANSPORT_BIND: return any(m.session_id) && valid_port(m.udp_port);
    case GM_MEMBER_GROUP_READ: return m.group.term != 0u && m.offset < GM_MEMBER_GROUP_MAX_BYTES;
    case GM_MEMBER_DEVICE_LIST: return true;
    case GM_MEMBER_STREAM_OPEN: return valid_open(m);
    case GM_MEMBER_STREAM_START: return m.stream_id != 0u && (m.has_token == 0u || m.has_timestamp == 0u);
    case GM_MEMBER_STREAM_STOP:
    case GM_MEMBER_STREAM_CLOSE:
    case GM_MEMBER_CAMERA_KEYFRAME: return m.stream_id != 0u;
    case GM_MEMBER_STREAM_REKEY: return m.stream_id != 0u && m.key_epoch > 1u;
    case GM_MEMBER_PING: return valid_ping(m);
    case GM_MEMBER_SESSION_CLOSE: return valid_reason(m, false);
    default: return false;
    }
}

bool valid_result(const Message &m) {
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO: return any(m.boot_id) && any(m.session_id) && valid_port(m.udp_port) && valid_group(m.group);
    case GM_MEMBER_TRANSPORT_BIND: return valid_port(m.udp_port);
    case GM_MEMBER_GROUP_READ:
        return m.group.revision != 0u && m.size != 0u && m.size <= GM_MEMBER_GROUP_MAX_BYTES && m.block_size != 0u &&
               m.block_size <= GM_MEMBER_BLOCK_BYTES && m.block_size <= m.size;
    case GM_MEMBER_DEVICE_LIST: return valid_devices(m);
    case GM_MEMBER_STREAM_START: return m.stream_id != 0u && (m.has_token == 0u || m.has_timestamp == 0u);
    case GM_MEMBER_PING: return valid_ping(m);
    case GM_MEMBER_SESSION_CLOSE: return true;
    default: return about_stream(m.kind) && m.stream_id != 0u;
    }
}

bool valid(const Message &m) {
    if ((m.form == GM_MEMBER_EVENT) != (m.id == 0u)) {
        return false;
    }
    switch (m.form) {
    case GM_MEMBER_REQUEST: return valid_request(m);
    case GM_MEMBER_RESULT: return valid_result(m);
    case GM_MEMBER_ERROR: {
        size_t size = 0u;
        return m.kind == 0u && terminated(m.error_code) && is_known_error_code(m.error_code) && terminated(m.error_text, &size) &&
               is_valid_utf8({reinterpret_cast<const uint8_t *>(m.error_text), size});
    }
    case GM_MEMBER_EVENT:
        return m.kind == GM_MEMBER_EVENT_DEVICE_CHANGED || (m.kind == GM_MEMBER_EVENT_GROUP_CHANGED && valid_group(m.group)) ||
               (m.kind == GM_MEMBER_EVENT_STREAM_STOPPED && m.stream_id != 0u && valid_reason(m, true));
    default: return false;
    }
}

// Writes the members of one object after another.
class Writer {
public:
    std::string out;

    Writer &raw(std::string_view name, std::string_view value) {
        if (!out.empty() && out.back() != '{' && out.back() != '[') {
            out += ',';
        }
        if (!name.empty()) {
            out.append("\"").append(name).append("\":");
        }
        out += value;
        return *this;
    }
    Writer &number(std::string_view name, uint64_t value) { return raw(name, std::to_string(value)); }
    Writer &decimal(std::string_view name, uint64_t value) { return raw(name, '"' + std::to_string(value) + '"'); }
    Writer &flag(std::string_view name, bool value) { return raw(name, value ? "true" : "false"); }
    Writer &text(std::string_view name, std::string_view value) {
        std::string quoted = "\"";
        for (const char character : value) {
            constexpr std::string_view kHex = "0123456789abcdef";
            const auto byte = static_cast<uint8_t>(character);
            if (character == '"' || character == '\\') {
                quoted.append("\\").push_back(character);
            } else if (byte < 0x20u) {
                quoted.append("\\u00").push_back(kHex[byte >> 4u]);
                quoted.push_back(kHex[byte & 15u]);
            } else {
                quoted.push_back(character);
            }
        }
        return raw(name, quoted + '"');
    }
    Writer &hex(std::string_view name, const uint8_t *bytes, size_t size, bool uuid = false) {
        constexpr std::string_view kHex = "0123456789abcdef";
        std::string value;
        for (size_t index = 0u; index < size; ++index) {
            if (uuid && (index == 4u || index == 6u || index == 8u || index == 10u)) {
                value += '-';
            }
            value += kHex[bytes[index] >> 4u];
            value += kHex[bytes[index] & 15u];
        }
        return text(name, value);
    }
    Writer &base64(std::string_view name, const uint8_t *bytes, size_t size) {
        std::string value;
        for (size_t index = 0u; index < size; index += 3u) {
            const size_t left = std::min<size_t>(3u, size - index);
            const uint32_t three = uint32_t{bytes[index]} << 16u | (left > 1u ? uint32_t{bytes[index + 1u]} << 8u : 0u) |
                                   (left > 2u ? uint32_t{bytes[index + 2u]} : 0u);
            for (size_t part = 0u; part < 4u; ++part) {
                value += part <= left ? kBase64[three >> (18u - 6u * part) & 63u] : '=';
            }
        }
        return text(name, value);
    }
    Writer &open(std::string_view name, char bracket) { return raw(name, std::string(1u, bracket)); }
    Writer &close(char bracket) {
        out += bracket;
        return *this;
    }
    Writer &group(const gm_member_group &group) {
        return open("group", '{').hex("id", group.id, sizeof(group.id)).number("term", group.term).number("revision", group.revision)
            .hex("sha256", group.sha256, sizeof(group.sha256)).close('}');
    }
    Writer &secrets(const Message &m) {
        if (m.has_timestamp != 0u) {
            decimal("first_media_timestamp", m.first_media_timestamp);
        }
        if (m.has_token != 0u) {
            hex("attach_token", m.attach_token, sizeof(m.attach_token));
        }
        return *this;
    }
};

void write_open(Writer &to, const Message &m) {
    to.text("kind", name_of(kStreams, m.stream_kind));
    if (!has_devices(m.stream_kind)) {
        return;
    }
    to.decimal("from_device", m.from_device).decimal("to_device", m.to_device).open("profile", '{');
    if (m.stream_kind == GM_GROUP_CAMERA) {
        to.text("codec", "h264").number("width", m.video.width).number("height", m.video.height)
            .number("frames_per_second", m.video.frames_per_second).close('}');
        return;
    }
    to.text("codec", m.audio.codec == GM_AUDIO_CODEC_OPUS ? "opus" : "pcm_s16le").number("sample_rate_hz", m.audio.sample_rate_hz)
        .number("channels", m.audio.channels).text("channel_layout", m.audio.channel_layout == GM_CHANNEL_LAYOUT_MONO ? "mono" : "stereo")
        .number("frames_per_packet", m.audio.frames_per_packet).close('}');
    if (m.stream_kind == GM_GROUP_SOUND) {
        to.number("playout_target_ms", m.playout_target_ms);
    }
}

void write_request(Writer &to, const Message &m) {
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO:
        to.open("versions", '[').number("", GM_MEMBER_PROTOCOL).close(']').hex("boot_id", m.boot_id, sizeof(m.boot_id), true)
            .number("udp_port", m.udp_port);
        if (m.has_group != 0u) {
            to.group(m.group);
        }
        break;
    case GM_MEMBER_TRANSPORT_BIND: to.hex("session_id", m.session_id, sizeof(m.session_id)).number("udp_port", m.udp_port); break;
    case GM_MEMBER_GROUP_READ: to.number("term", m.group.term).number("revision", m.group.revision).number("offset", m.offset); break;
    case GM_MEMBER_DEVICE_LIST: to.decimal("after", m.after); break;
    case GM_MEMBER_STREAM_OPEN: write_open(to, m); break;
    case GM_MEMBER_STREAM_START: to.number("stream_id", m.stream_id).secrets(m); break;
    case GM_MEMBER_STREAM_REKEY: to.number("stream_id", m.stream_id).number("key_epoch", m.key_epoch); break;
    case GM_MEMBER_PING: to.text("token", m.token); break;
    case GM_MEMBER_SESSION_CLOSE:
        if (m.reason[0] != '\0') {
            to.text("reason", m.reason);
        }
        break;
    default: to.number("stream_id", m.stream_id); break;
    }
}

void write_result(Writer &to, const Message &m) {
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO:
        to.number("version", GM_MEMBER_PROTOCOL).hex("boot_id", m.boot_id, sizeof(m.boot_id), true).number("udp_port", m.udp_port)
            .hex("session_id", m.session_id, sizeof(m.session_id)).group(m.group);
        break;
    case GM_MEMBER_TRANSPORT_BIND: to.number("udp_port", m.udp_port).text("path_state", "bound"); break;
    case GM_MEMBER_GROUP_READ:
        to.number("revision", m.group.revision).number("size", m.size).base64("data", m.block, m.block_size)
            .base64("signature", m.signature, sizeof(m.signature));
        break;
    case GM_MEMBER_DEVICE_LIST:
        to.text("name", m.name).text("input", name_of(kDeviceStates, m.input_state)).text("clipboard", name_of(kDeviceStates, m.clipboard_state))
            .flag("more", m.more != 0u).open("devices", '[');
        for (uint32_t index = 0u; index < m.device_count; ++index) {
            const gm_member_device &device = m.devices[index];
            to.open("", '{').decimal("id", device.id).text("kind", name_of(kDevices, device.kind)).text("part", name_of(kParts, device.part))
                .text("label", device.label).text("state", name_of(kDeviceStates, device.state)).close('}');
        }
        to.close(']');
        break;
    case GM_MEMBER_PING: to.text("token", m.token).decimal("monotonic_ns", m.monotonic_ns); break;
    case GM_MEMBER_SESSION_CLOSE: to.text("state", "closed"); break;
    default: to.number("stream_id", m.stream_id).text("state", name_of(kStreamStates, m.kind)).secrets(m); break;
    }
}

bool read_u32(const JsonValue &from, std::string_view name, uint32_t &value) {
    return get_required_u32(from, name, 0u, kMaxU32, &value);
}

bool read_u64(const JsonValue &from, std::string_view name, uint64_t &value) {
    const std::string *text = nullptr;
    return get_required_string(from, name, &text) && parse_decimal_u64_string(*text, &value);
}

template <size_t N> bool read_text(const JsonValue &from, std::string_view name, char (&value)[N]) {
    const std::string *text = nullptr;
    if (!get_required_string(from, name, &text) || text->size() >= N || text->find('\0') != std::string::npos) {
        return false;
    }
    copy_string_field(value, N, *text);
    return true;
}

template <size_t N> bool read_name(const JsonValue &from, std::string_view name, const std::array<Name, N> &names, uint32_t &value) {
    const std::string *text = nullptr;
    value = get_required_string(from, name, &text) ? value_of(names, *text) : 0u;
    return value != 0u;
}

bool read_exactly(const JsonValue &from, std::string_view name, std::string_view expected) {
    const std::string *text = nullptr;
    return get_required_string(from, name, &text) && *text == expected;
}

bool lower_hex(const std::string &text, uint8_t *bytes, size_t size) {
    if (text.size() != size * 2u) {
        return false;
    }
    for (size_t index = 0u; index < text.size(); ++index) {
        const auto character = static_cast<uint8_t>(text[index]);
        if (!is_hex_digit(character) || (character >= 'A' && character <= 'F')) {
            return false;
        }
        bytes[index / 2u] = static_cast<uint8_t>(index % 2u == 0u ? hex_value(character) << 4u : bytes[index / 2u] | hex_value(character));
    }
    return true;
}

template <size_t N> bool read_hex(const JsonValue &from, std::string_view name, uint8_t (&bytes)[N]) {
    const std::string *text = nullptr;
    return get_required_string(from, name, &text) && lower_hex(*text, bytes, N);
}

bool read_uuid(const JsonValue &from, std::string_view name, uint8_t (&bytes)[16]) {
    const std::string *text = nullptr;
    if (!get_required_string(from, name, &text) || !is_lower_uuid(*text)) {
        return false;
    }
    std::string digits = *text;
    digits.erase(std::remove(digits.begin(), digits.end(), '-'), digits.end());
    return lower_hex(digits, bytes, 16u);
}

// Only the one encoding that the writer makes: full groups, padding, and no stray bits.
bool read_base64(const JsonValue &from, std::string_view name, uint8_t *bytes, size_t capacity, size_t &size) {
    const std::string *text = nullptr;
    if (!get_required_string(from, name, &text) || text->empty() || text->size() % 4u != 0u) {
        return false;
    }
    const size_t padding = text->back() != '=' ? 0u : (*text)[text->size() - 2u] != '=' ? 1u : 2u;
    size = text->size() / 4u * 3u - padding;
    if (size > capacity) {
        return false;
    }
    uint32_t bits = 0u;
    size_t written = 0u;
    for (size_t index = 0u; index < text->size(); ++index) {
        const bool padded = index >= text->size() - padding;
        const size_t value = padded ? 0u : kBase64.find((*text)[index]);
        if (value == std::string_view::npos) {
            return false;
        }
        bits = bits << 6u | static_cast<uint32_t>(value);
        if (index % 4u == 3u) {
            for (uint32_t shift : {16u, 8u, 0u}) {
                const auto byte = static_cast<uint8_t>(bits >> shift);
                if (written < size) {
                    bytes[written++] = byte;
                } else if (byte != 0u) {
                    return false;
                }
            }
            bits = 0u;
        }
    }
    return true;
}

bool read_group(const JsonValue &from, gm_member_group &group) {
    return read_hex(from, "id", group.id) && read_u32(from, "term", group.term) && read_u32(from, "revision", group.revision) &&
           read_hex(from, "sha256", group.sha256);
}

bool read_group_object(const JsonValue &from, Message &m) {
    const JsonValue *group = nullptr;
    m.has_group = 1u;
    return get_required_object(from, "group", &group) && object_has_exact_keys(*group, {"id", "term", "revision", "sha256"}) &&
           read_group(*group, m.group);
}

bool read_secrets(const JsonValue &from, Message &m) {
    m.has_timestamp = find_member(from, "first_media_timestamp") != nullptr ? 1u : 0u;
    m.has_token = find_member(from, "attach_token") != nullptr ? 1u : 0u;
    return (m.has_timestamp == 0u || read_u64(from, "first_media_timestamp", m.first_media_timestamp)) &&
           (m.has_token == 0u || read_hex(from, "attach_token", m.attach_token));
}

bool read_versions(const JsonValue &from) {
    const JsonValue *versions = nullptr;
    if (!get_required_array(from, "versions", &versions) || versions->array_values.empty()) {
        return false;
    }
    uint64_t last = 256u;
    bool ours = false;
    for (const JsonValue &version : versions->array_values) {
        if (version.kind != JsonKind::number || version.number_value == 0u || version.number_value >= last) {
            return false;
        }
        last = version.number_value;
        ours = ours || last == GM_MEMBER_PROTOCOL;
    }
    return ours;
}

bool read_open(const JsonValue &from, Message &m) {
    if (!read_name(from, "kind", kStreams, m.stream_kind)) {
        return false;
    }
    if (!has_devices(m.stream_kind)) {
        return object_has_exact_keys(from, {"v", "id", "type", "kind"});
    }
    const bool sound = m.stream_kind == GM_GROUP_SOUND;
    const JsonValue *profile = nullptr;
    if (!(sound ? object_has_exact_keys(from, {"v", "id", "type", "kind", "from_device", "to_device", "profile", "playout_target_ms"})
                : object_has_exact_keys(from, {"v", "id", "type", "kind", "from_device", "to_device", "profile"})) ||
        !read_u64(from, "from_device", m.from_device) || !read_u64(from, "to_device", m.to_device) ||
        !get_required_object(from, "profile", &profile) || (sound && !read_u32(from, "playout_target_ms", m.playout_target_ms))) {
        return false;
    }
    return (m.stream_kind == GM_GROUP_CAMERA ? parse_video_profile(*profile, &m.video) : parse_profile(*profile, &m.audio)) == GM_OK;
}

bool read_request(const JsonValue &from, Message &m) {
    const auto only = [&](std::initializer_list<std::string_view> names) {
        std::vector<std::string_view> all{"v", "id", "type"};
        all.insert(all.end(), names);
        return from.object_values.size() == all.size() &&
               std::all_of(all.begin(), all.end(), [&](std::string_view name) { return find_member(from, name) != nullptr; });
    };
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO: {
        const bool grouped = find_member(from, "group") != nullptr;
        return (grouped ? only({"versions", "boot_id", "udp_port", "group"}) : only({"versions", "boot_id", "udp_port"})) &&
               read_versions(from) && read_uuid(from, "boot_id", m.boot_id) && read_u32(from, "udp_port", m.udp_port) &&
               (!grouped || read_group_object(from, m));
    }
    case GM_MEMBER_TRANSPORT_BIND:
        return only({"session_id", "udp_port"}) && read_hex(from, "session_id", m.session_id) && read_u32(from, "udp_port", m.udp_port);
    case GM_MEMBER_GROUP_READ:
        return only({"term", "revision", "offset"}) && read_u32(from, "term", m.group.term) &&
               read_u32(from, "revision", m.group.revision) && read_u32(from, "offset", m.offset);
    case GM_MEMBER_DEVICE_LIST: return only({"after"}) && read_u64(from, "after", m.after);
    case GM_MEMBER_STREAM_OPEN: return read_open(from, m);
    case GM_MEMBER_STREAM_START:
        return object_has_keys(from, {"v", "id", "type", "stream_id"}, {"first_media_timestamp", "attach_token"}) &&
               read_u32(from, "stream_id", m.stream_id) && read_secrets(from, m);
    case GM_MEMBER_STREAM_REKEY:
        return only({"stream_id", "key_epoch"}) && read_u32(from, "stream_id", m.stream_id) && read_u32(from, "key_epoch", m.key_epoch);
    case GM_MEMBER_PING: return only({"token"}) && read_text(from, "token", m.token);
    case GM_MEMBER_SESSION_CLOSE:
        return only({}) || (only({"reason"}) && read_text(from, "reason", m.reason) && m.reason[0] != '\0');
    default: return only({"stream_id"}) && read_u32(from, "stream_id", m.stream_id);
    }
}

bool read_devices(const JsonValue &from, Message &m) {
    const JsonValue *devices = nullptr;
    bool more = false;
    if (!read_text(from, "name", m.name) || !read_name(from, "input", kDeviceStates, m.input_state) || !read_name(from, "clipboard", kDeviceStates, m.clipboard_state) ||
        !get_required_bool(from, "more", &more) || !get_required_array(from, "devices", &devices) ||
        devices->array_values.size() > GM_MEMBER_MAX_DEVICES) {
        return false;
    }
    m.more = more ? 1u : 0u;
    for (const JsonValue &each : devices->array_values) {
        gm_member_device &device = m.devices[m.device_count++];
        if (!object_has_exact_keys(each, {"id", "kind", "part", "label", "state"}) || !read_u64(each, "id", device.id) ||
            !read_name(each, "kind", kDevices, device.kind) || !read_name(each, "part", kParts, device.part) ||
            !read_name(each, "state", kDeviceStates, device.state) || !read_text(each, "label", device.label)) {
            return false;
        }
    }
    return true;
}

bool read_result(const JsonValue &root, Message &m) {
    const JsonValue *found = nullptr;
    if (!object_has_exact_keys(root, {"v", "id", "type", "result"}) || !get_required_object(root, "result", &found)) {
        return false;
    }
    const JsonValue &from = *found;
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO: {
        uint32_t version = 0u;
        return object_has_exact_keys(from, {"version", "boot_id", "udp_port", "session_id", "group"}) && read_u32(from, "version", version) &&
               version == GM_MEMBER_PROTOCOL && read_uuid(from, "boot_id", m.boot_id) && read_u32(from, "udp_port", m.udp_port) &&
               read_hex(from, "session_id", m.session_id) && read_group_object(from, m);
    }
    case GM_MEMBER_TRANSPORT_BIND:
        return object_has_exact_keys(from, {"udp_port", "path_state"}) && read_u32(from, "udp_port", m.udp_port) &&
               read_exactly(from, "path_state", "bound");
    case GM_MEMBER_GROUP_READ: {
        size_t block = 0u;
        size_t signature = 0u;
        const bool read = object_has_exact_keys(from, {"revision", "size", "data", "signature"}) &&
                          read_u32(from, "revision", m.group.revision) && read_u32(from, "size", m.size) &&
                          read_base64(from, "data", m.block, sizeof(m.block), block) &&
                          read_base64(from, "signature", m.signature, sizeof(m.signature), signature) && signature == sizeof(m.signature);
        m.block_size = static_cast<uint32_t>(block);
        return read;
    }
    case GM_MEMBER_DEVICE_LIST: return object_has_exact_keys(from, {"name", "input", "clipboard", "more", "devices"}) && read_devices(from, m);
    case GM_MEMBER_PING:
        return object_has_exact_keys(from, {"token", "monotonic_ns"}) && read_text(from, "token", m.token) &&
               read_u64(from, "monotonic_ns", m.monotonic_ns);
    case GM_MEMBER_SESSION_CLOSE: return object_has_exact_keys(from, {"state"}) && read_exactly(from, "state", "closed");
    case GM_MEMBER_STREAM_START:
        return object_has_keys(from, {"stream_id", "state"}, {"first_media_timestamp", "attach_token"}) &&
               read_u32(from, "stream_id", m.stream_id) && read_exactly(from, "state", "started") && read_secrets(from, m);
    default:
        return object_has_exact_keys(from, {"stream_id", "state"}) && read_u32(from, "stream_id", m.stream_id) &&
               read_exactly(from, "state", name_of(kStreamStates, m.kind));
    }
}

bool read_error(const JsonValue &root, Message &m) {
    const JsonValue *error = nullptr;
    bool retryable = false;
    const bool read = object_has_exact_keys(root, {"v", "id", "type", "error"}) && get_required_object(root, "error", &error) &&
                      object_has_exact_keys(*error, {"code", "message", "retryable"}) && read_text(*error, "code", m.error_code) &&
                      read_text(*error, "message", m.error_text) && get_required_bool(*error, "retryable", &retryable);
    m.retryable = retryable ? 1u : 0u;
    return read;
}

bool read_event(const JsonValue &root, Message &m) {
    switch (m.kind) {
    case GM_MEMBER_EVENT_GROUP_CHANGED:
        return object_has_exact_keys(root, {"v", "type", "id", "term", "revision", "sha256"}) && read_group(root, m.group);
    case GM_MEMBER_EVENT_DEVICE_CHANGED: return object_has_exact_keys(root, {"v", "type"});
    case GM_MEMBER_EVENT_STREAM_STOPPED:
        return object_has_exact_keys(root, {"v", "type", "stream_id", "reason"}) && read_u32(root, "stream_id", m.stream_id) &&
               read_text(root, "reason", m.reason);
    default: return false;
    }
}

gm_status read_envelope(gm_bytes json, JsonValue &root, const std::string *&type, uint32_t &form, uint32_t &id) {
    if (json.size > GM_MEMBER_MESSAGE_MAX_BYTES) {
        return GM_LIMIT_EXCEEDED;
    }
    if (const gm_status status = parse_json(json, root); status != GM_OK) {
        return status;
    }
    uint32_t version = 0u;
    if (!get_required_u32(root, "v", 1u, 255u, &version) || !get_required_string(root, "type", &type) || !is_type_string(*type)) {
        return GM_BAD_MESSAGE;
    }
    if (version != GM_MEMBER_PROTOCOL) {
        return GM_UNSUPPORTED_VERSION;
    }
    id = 0u;
    if (type->rfind("event.", 0u) == 0u) {
        form = GM_MEMBER_EVENT;
        return GM_OK;
    }
    form = *type == "result" ? GM_MEMBER_RESULT : *type == "error" ? GM_MEMBER_ERROR : GM_MEMBER_REQUEST;
    return get_required_u32(root, "id", 1u, kMaxU32, &id) ? GM_OK : GM_BAD_MESSAGE;
}

gm_status decode(gm_bytes json, uint32_t answered, Message &m) {
    JsonValue root;
    const std::string *type = nullptr;
    if (const gm_status status = read_envelope(json, root, type, m.form, m.id); status != GM_OK) {
        return status;
    }
    bool read = false;
    switch (m.form) {
    case GM_MEMBER_RESULT:
        m.kind = answered;
        read = read_result(root, m);
        break;
    case GM_MEMBER_ERROR: read = read_error(root, m); break;
    default:
        m.kind = value_of(kKinds, *type);
        if (m.kind == 0u) {
            return GM_BAD_MESSAGE;
        }
        read = m.form == GM_MEMBER_EVENT ? read_event(root, m) : read_request(root, m);
        break;
    }
    return read && valid(m) ? GM_OK : GM_BAD_MESSAGE;
}

void clear(Message &m) {
    const size_t size = m.struct_size;
    m = Message{};
    m.struct_size = size;
    m.abi_version = GM_ABI_VERSION;
}
}

gm_status gm_member_peek(gm_bytes json, uint32_t *out_form, uint32_t *out_id) {
    if (out_form == nullptr || out_id == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    *out_form = *out_id = 0u;
    try {
        JsonValue root;
        const std::string *type = nullptr;
        uint32_t form = 0u;
        uint32_t id = 0u;
        const gm_status status = read_envelope(json, root, type, form, id);
        if (status == GM_OK) {
            *out_form = form;
            *out_id = id;
        }
        return status;
    } catch (const std::bad_alloc &) {
        return GM_INTERNAL;
    }
}

gm_status gm_member_decode(gm_bytes json, uint32_t answered, gm_member_message *out_message) {
    if (out_message == nullptr || out_message->struct_size < sizeof(Message)) {
        return GM_BAD_ARGUMENT;
    }
    clear(*out_message);
    try {
        const gm_status status = decode(json, answered, *out_message);
        if (status != GM_OK) {
            clear(*out_message);
        }
        return status;
    } catch (const std::bad_alloc &) {
        clear(*out_message);
        return GM_INTERNAL;
    }
}

gm_status gm_member_encode(const gm_member_message *message, gm_mut_bytes output, size_t *written) {
    if (message == nullptr || message->struct_size < sizeof(Message) || written == nullptr ||
        (output.data == nullptr && output.size != 0u)) {
        return GM_BAD_ARGUMENT;
    }
    *written = 0u;
    if (!valid(*message)) {
        return GM_BAD_ARGUMENT;
    }
    try {
        const Message &m = *message;
        Writer to;
        to.out = "{";
        to.number("v", GM_MEMBER_PROTOCOL);
        if (m.form != GM_MEMBER_EVENT) {
            to.number("id", m.id);
        }
        switch (m.form) {
        case GM_MEMBER_RESULT:
            to.text("type", "result").open("result", '{');
            write_result(to, m);
            to.close('}');
            break;
        case GM_MEMBER_ERROR:
            to.text("type", "error").open("error", '{').text("code", m.error_code).text("message", m.error_text)
                .flag("retryable", m.retryable != 0u).close('}');
            break;
        case GM_MEMBER_EVENT:
            to.text("type", name_of(kKinds, m.kind));
            if (m.kind == GM_MEMBER_EVENT_GROUP_CHANGED) {
                to.hex("id", m.group.id, sizeof(m.group.id)).number("term", m.group.term).number("revision", m.group.revision)
                    .hex("sha256", m.group.sha256, sizeof(m.group.sha256));
            } else if (m.kind == GM_MEMBER_EVENT_STREAM_STOPPED) {
                to.number("stream_id", m.stream_id).text("reason", m.reason);
            }
            break;
        default:
            to.text("type", name_of(kKinds, m.kind));
            write_request(to, m);
            break;
        }
        to.close('}');
        if (to.out.size() > GM_MEMBER_MESSAGE_MAX_BYTES) {
            return GM_LIMIT_EXCEEDED;
        }
        *written = to.out.size();
        if (output.size < to.out.size()) {
            return GM_BUFFER_TOO_SMALL;
        }
        std::memcpy(output.data, to.out.data(), to.out.size());
        return GM_OK;
    } catch (const std::bad_alloc &) {
        return GM_INTERNAL;
    }
}
