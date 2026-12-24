#pragma once

// The strict JSON reader for control messages, with its limits from docs/03 section 1.

#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace ghostmedia::json {
enum class JsonKind {
    object,
    array,
    string,
    number,
    boolean
};

struct JsonValue;

struct JsonMember {
    std::string name;
    JsonValue *value;
};

struct JsonValue {
    JsonKind kind = JsonKind::string;
    std::string string_value;
    uint64_t number_value = 0;
    bool bool_value = false;
    std::vector<std::pair<std::string, JsonValue>> object_values;
    std::vector<JsonValue> array_values;
};

inline bool has_readable_data(gm_bytes bytes) {
    return bytes.size == 0 || bytes.data != nullptr;
}

inline bool is_json_whitespace(uint8_t value) {
    return value == 0x20u || value == 0x09u || value == 0x0au || value == 0x0du;
}

inline bool is_digit(uint8_t value) {
    return value >= static_cast<uint8_t>('0') && value <= static_cast<uint8_t>('9');
}

inline bool is_hex_digit(uint8_t value) {
    return (value >= static_cast<uint8_t>('0') && value <= static_cast<uint8_t>('9')) ||
           (value >= static_cast<uint8_t>('a') && value <= static_cast<uint8_t>('f')) ||
           (value >= static_cast<uint8_t>('A') && value <= static_cast<uint8_t>('F'));
}

inline uint32_t hex_value(uint8_t value) {
    if (value >= static_cast<uint8_t>('0') && value <= static_cast<uint8_t>('9')) {
        return value - static_cast<uint8_t>('0');
    }
    if (value >= static_cast<uint8_t>('a') && value <= static_cast<uint8_t>('f')) {
        return 10u + value - static_cast<uint8_t>('a');
    }
    return 10u + value - static_cast<uint8_t>('A');
}

inline bool is_valid_utf8(gm_bytes bytes) {
    size_t index = 0;
    while (index < bytes.size) {
        const uint8_t first = bytes.data[index];
        if (first <= 0x7fu) {
            ++index;
            continue;
        }

        if (first >= 0xc2u && first <= 0xdfu) {
            if (index + 1 >= bytes.size || (bytes.data[index + 1] & 0xc0u) != 0x80u) {
                return false;
            }
            index += 2;
            continue;
        }

        if (first >= 0xe0u && first <= 0xefu) {
            if (index + 2 >= bytes.size) {
                return false;
            }
            const uint8_t second = bytes.data[index + 1];
            const uint8_t third = bytes.data[index + 2];
            if ((second & 0xc0u) != 0x80u || (third & 0xc0u) != 0x80u) {
                return false;
            }
            if ((first == 0xe0u && second < 0xa0u) || (first == 0xedu && second >= 0xa0u)) {
                return false;
            }
            index += 3;
            continue;
        }

        if (first >= 0xf0u && first <= 0xf4u) {
            if (index + 3 >= bytes.size) {
                return false;
            }
            const uint8_t second = bytes.data[index + 1];
            const uint8_t third = bytes.data[index + 2];
            const uint8_t fourth = bytes.data[index + 3];
            if ((second & 0xc0u) != 0x80u || (third & 0xc0u) != 0x80u ||
                (fourth & 0xc0u) != 0x80u) {
                return false;
            }
            if ((first == 0xf0u && second < 0x90u) || (first == 0xf4u && second > 0x8fu)) {
                return false;
            }
            index += 4;
            continue;
        }

        return false;
    }

    return true;
}

inline void append_utf8(uint32_t code_point, std::string &out) {
    if (code_point <= 0x7fu) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7ffu) {
        out.push_back(static_cast<char>(0xc0u | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3fu)));
    } else if (code_point <= 0xffffu) {
        out.push_back(static_cast<char>(0xe0u | (code_point >> 12)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3fu)));
    } else {
        out.push_back(static_cast<char>(0xf0u | (code_point >> 18)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 12) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | ((code_point >> 6) & 0x3fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3fu)));
    }
}

class JsonParser {
public:
    explicit JsonParser(gm_bytes input) : input_(input) {}

    gm_status parse(JsonValue &out) {
        skip_ws();
        gm_status status = parse_value(1u, out);
        if (status != GM_OK) {
            return status;
        }
        skip_ws();
        return position_ == input_.size ? GM_OK : GM_BAD_MESSAGE;
    }

private:
    gm_status parse_value(uint32_t depth, JsonValue &out) {
        if (depth > GM_CONTROL_MAX_DEPTH) {
            return GM_LIMIT_EXCEEDED;
        }
        if (position_ >= input_.size) {
            return GM_BAD_MESSAGE;
        }

        const uint8_t value = input_.data[position_];
        if (value == static_cast<uint8_t>('{')) {
            return parse_object(depth, out);
        }
        if (value == static_cast<uint8_t>('[')) {
            return parse_array(depth, out);
        }
        if (value == static_cast<uint8_t>('"')) {
            out.kind = JsonKind::string;
            return parse_string(out.string_value);
        }
        if (is_digit(value)) {
            out.kind = JsonKind::number;
            return parse_number(out.number_value);
        }
        if (match_literal("true")) {
            out.kind = JsonKind::boolean;
            out.bool_value = true;
            return GM_OK;
        }
        if (match_literal("false")) {
            out.kind = JsonKind::boolean;
            out.bool_value = false;
            return GM_OK;
        }

        return GM_BAD_MESSAGE;
    }

    gm_status parse_object(uint32_t depth, JsonValue &out) {
        out.kind = JsonKind::object;
        ++position_;
        skip_ws();
        if (position_ < input_.size && input_.data[position_] == static_cast<uint8_t>('}')) {
            ++position_;
            return GM_OK;
        }

        while (position_ < input_.size) {
            if (out.object_values.size() >= GM_CONTROL_MAX_OBJECT_MEMBERS ||
                total_members_ >= GM_CONTROL_MAX_MESSAGE_MEMBERS) {
                return GM_LIMIT_EXCEEDED;
            }

            std::string name;
            gm_status status = parse_string(name);
            if (status != GM_OK) {
                return status;
            }
            for (const auto &member : out.object_values) {
                if (member.first == name) {
                    return GM_BAD_MESSAGE;
                }
            }
            ++total_members_;

            skip_ws();
            if (position_ >= input_.size || input_.data[position_] != static_cast<uint8_t>(':')) {
                return GM_BAD_MESSAGE;
            }
            ++position_;
            skip_ws();

            JsonValue value;
            status = parse_value(depth + 1u, value);
            if (status != GM_OK) {
                return status;
            }
            out.object_values.emplace_back(std::move(name), std::move(value));

            skip_ws();
            if (position_ >= input_.size) {
                return GM_BAD_MESSAGE;
            }
            if (input_.data[position_] == static_cast<uint8_t>('}')) {
                ++position_;
                return GM_OK;
            }
            if (input_.data[position_] != static_cast<uint8_t>(',')) {
                return GM_BAD_MESSAGE;
            }
            ++position_;
            skip_ws();
        }

        return GM_BAD_MESSAGE;
    }

    gm_status parse_array(uint32_t depth, JsonValue &out) {
        out.kind = JsonKind::array;
        ++position_;
        skip_ws();
        if (position_ < input_.size && input_.data[position_] == static_cast<uint8_t>(']')) {
            ++position_;
            return GM_OK;
        }

        while (position_ < input_.size) {
            if (out.array_values.size() >= GM_CONTROL_MAX_ARRAY_ELEMENTS) {
                return GM_LIMIT_EXCEEDED;
            }
            JsonValue value;
            gm_status status = parse_value(depth + 1u, value);
            if (status != GM_OK) {
                return status;
            }
            out.array_values.emplace_back(std::move(value));

            skip_ws();
            if (position_ >= input_.size) {
                return GM_BAD_MESSAGE;
            }
            if (input_.data[position_] == static_cast<uint8_t>(']')) {
                ++position_;
                return GM_OK;
            }
            if (input_.data[position_] != static_cast<uint8_t>(',')) {
                return GM_BAD_MESSAGE;
            }
            ++position_;
            skip_ws();
        }

        return GM_BAD_MESSAGE;
    }

    gm_status parse_string(std::string &out) {
        if (position_ >= input_.size || input_.data[position_] != static_cast<uint8_t>('"')) {
            return GM_BAD_MESSAGE;
        }
        ++position_;
        out.clear();

        while (position_ < input_.size) {
            const uint8_t value = input_.data[position_++];
            if (value == static_cast<uint8_t>('"')) {
                return GM_OK;
            }
            if (value < 0x20u) {
                return GM_BAD_MESSAGE;
            }
            if (value != static_cast<uint8_t>('\\')) {
                out.push_back(static_cast<char>(value));
                if (out.size() > GM_CONTROL_MAX_STRING_BYTES) {
                    return GM_LIMIT_EXCEEDED;
                }
                continue;
            }

            if (position_ >= input_.size) {
                return GM_BAD_MESSAGE;
            }
            const uint8_t escape = input_.data[position_++];
            switch (escape) {
            case static_cast<uint8_t>('"'):
            case static_cast<uint8_t>('\\'):
            case static_cast<uint8_t>('/'):
                out.push_back(static_cast<char>(escape));
                break;
            case static_cast<uint8_t>('b'):
                out.push_back('\b');
                break;
            case static_cast<uint8_t>('f'):
                out.push_back('\f');
                break;
            case static_cast<uint8_t>('n'):
                out.push_back('\n');
                break;
            case static_cast<uint8_t>('r'):
                out.push_back('\r');
                break;
            case static_cast<uint8_t>('t'):
                out.push_back('\t');
                break;
            case static_cast<uint8_t>('u'): {
                uint32_t code_unit = 0;
                gm_status status = parse_hex4(code_unit);
                if (status != GM_OK) {
                    return status;
                }
                if (code_unit >= 0xd800u && code_unit <= 0xdbffu) {
                    if (position_ + 6u > input_.size || input_.data[position_] != static_cast<uint8_t>('\\') ||
                        input_.data[position_ + 1u] != static_cast<uint8_t>('u')) {
                        return GM_BAD_MESSAGE;
                    }
                    position_ += 2u;
                    uint32_t low = 0;
                    status = parse_hex4(low);
                    if (status != GM_OK || low < 0xdc00u || low > 0xdfffu) {
                        return GM_BAD_MESSAGE;
                    }
                    const uint32_t high_ten = code_unit - 0xd800u;
                    const uint32_t low_ten = low - 0xdc00u;
                    append_utf8(0x10000u + ((high_ten << 10u) | low_ten), out);
                } else if (code_unit >= 0xdc00u && code_unit <= 0xdfffu) {
                    return GM_BAD_MESSAGE;
                } else {
                    append_utf8(code_unit, out);
                }
                break;
            }
            default:
                return GM_BAD_MESSAGE;
            }

            if (out.size() > GM_CONTROL_MAX_STRING_BYTES) {
                return GM_LIMIT_EXCEEDED;
            }
        }

        return GM_BAD_MESSAGE;
    }

    gm_status parse_hex4(uint32_t &out) {
        if (position_ + 4u > input_.size) {
            return GM_BAD_MESSAGE;
        }
        uint32_t value = 0;
        for (size_t count = 0; count < 4u; ++count) {
            const uint8_t digit = input_.data[position_++];
            if (!is_hex_digit(digit)) {
                return GM_BAD_MESSAGE;
            }
            value = (value << 4u) | hex_value(digit);
        }
        out = value;
        return GM_OK;
    }

    gm_status parse_number(uint64_t &out) {
        if (position_ >= input_.size || !is_digit(input_.data[position_])) {
            return GM_BAD_MESSAGE;
        }

        uint64_t value = 0;
        if (input_.data[position_] == static_cast<uint8_t>('0')) {
            ++position_;
            if (position_ < input_.size && is_digit(input_.data[position_])) {
                return GM_BAD_MESSAGE;
            }
            out = 0;
        } else {
            while (position_ < input_.size && is_digit(input_.data[position_])) {
                const uint64_t digit = input_.data[position_] - static_cast<uint8_t>('0');
                if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10u) {
                    return GM_BAD_MESSAGE;
                }
                value = (value * 10u) + digit;
                ++position_;
            }
            out = value;
        }

        if (position_ < input_.size && (input_.data[position_] == static_cast<uint8_t>('.') ||
                                       input_.data[position_] == static_cast<uint8_t>('e') ||
                                       input_.data[position_] == static_cast<uint8_t>('E'))) {
            return GM_BAD_MESSAGE;
        }

        return GM_OK;
    }

    bool match_literal(const char *literal) {
        const size_t length = std::strlen(literal);
        if (position_ + length > input_.size) {
            return false;
        }
        if (std::memcmp(input_.data + position_, literal, length) != 0) {
            return false;
        }
        position_ += length;
        return true;
    }

    void skip_ws() {
        while (position_ < input_.size && is_json_whitespace(input_.data[position_])) {
            ++position_;
        }
    }

    gm_bytes input_{};
    size_t position_ = 0;
    uint32_t total_members_ = 0;
};

inline gm_status parse_json(gm_bytes json_text, JsonValue &root) {
    if (!has_readable_data(json_text)) {
        return GM_BAD_ARGUMENT;
    }
    if (json_text.size < GM_CONTROL_FRAME_MIN_PAYLOAD_BYTES) {
        return GM_BAD_MESSAGE;
    }
    if (json_text.size > GM_CONTROL_HELLO_MAX_BYTES) {
        return GM_LIMIT_EXCEEDED;
    }
    if (json_text.size >= 3u && json_text.data[0] == 0xefu && json_text.data[1] == 0xbbu &&
        json_text.data[2] == 0xbfu) {
        return GM_BAD_MESSAGE;
    }
    if (!is_valid_utf8(json_text)) {
        return GM_BAD_MESSAGE;
    }

    JsonParser parser(json_text);
    gm_status status = parser.parse(root);
    if (status != GM_OK) {
        return status;
    }
    if (root.kind != JsonKind::object) {
        return GM_BAD_MESSAGE;
    }
    return GM_OK;
}

inline const JsonValue *find_member(const JsonValue &object, std::string_view name) {
    if (object.kind != JsonKind::object) {
        return nullptr;
    }
    for (const auto &member : object.object_values) {
        if (member.first == name) {
            return &member.second;
        }
    }
    return nullptr;
}

inline bool object_has_exact_keys(const JsonValue &object, std::initializer_list<std::string_view> keys) {
    if (object.kind != JsonKind::object || object.object_values.size() != keys.size()) {
        return false;
    }
    for (const auto &member : object.object_values) {
        bool found = false;
        for (std::string_view key : keys) {
            if (member.first == key) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

// The same, with keys that may also be missing.
inline bool object_has_keys(const JsonValue &object, std::initializer_list<std::string_view> required,
                     std::initializer_list<std::string_view> optional) {
    if (object.kind != JsonKind::object) {
        return false;
    }
    size_t found = 0u;
    for (const auto &member : object.object_values) {
        if (std::find(required.begin(), required.end(), member.first) != required.end()) {
            ++found;
        } else if (std::find(optional.begin(), optional.end(), member.first) == optional.end()) {
            return false;
        }
    }
    return found == required.size(); // The parser rejects repeated keys.
}

inline bool get_required_string(const JsonValue &object, std::string_view name, const std::string **out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr || value->kind != JsonKind::string) {
        return false;
    }
    *out = &value->string_value;
    return true;
}

inline bool get_optional_string(const JsonValue &object, std::string_view name, const std::string **out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr) {
        *out = nullptr;
        return true;
    }
    if (value->kind != JsonKind::string) {
        return false;
    }
    *out = &value->string_value;
    return true;
}

inline bool get_required_object(const JsonValue &object, std::string_view name, const JsonValue **out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr || value->kind != JsonKind::object) {
        return false;
    }
    *out = value;
    return true;
}

inline bool get_required_array(const JsonValue &object, std::string_view name, const JsonValue **out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr || value->kind != JsonKind::array) {
        return false;
    }
    *out = value;
    return true;
}

inline bool get_required_bool(const JsonValue &object, std::string_view name, bool *out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr || value->kind != JsonKind::boolean) {
        return false;
    }
    *out = value->bool_value;
    return true;
}

inline bool get_required_u32(const JsonValue &object, std::string_view name, uint32_t min, uint32_t max, uint32_t *out) {
    const JsonValue *value = find_member(object, name);
    if (value == nullptr || value->kind != JsonKind::number || value->number_value < min ||
        value->number_value > max) {
        return false;
    }
    *out = static_cast<uint32_t>(value->number_value);
    return true;
}

inline bool is_ascii(const std::string &value) {
    for (unsigned char character : value) {
        if (character > 0x7fu) {
            return false;
        }
    }
    return true;
}

inline bool is_type_string(const std::string &value) {
    if (value.empty() || value.size() > GM_CONTROL_TYPE_MAX_BYTES) {
        return false;
    }
    for (char character : value) {
        if (!((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') ||
              character == '.')) {
            return false;
        }
    }
    return true;
}

inline bool is_lower_hex_session_id(const std::string &value) {
    if (value.size() != GM_CONTROL_SESSION_ID_HEX_BYTES) {
        return false;
    }
    for (char character : value) {
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'))) {
            return false;
        }
    }
    return true;
}

inline bool is_lower_uuid(const std::string &value) {
    if (value.size() != GM_CONTROL_UUID_BYTES) {
        return false;
    }

    for (size_t index = 0; index < value.size(); ++index) {
        const char character = value[index];
        if (index == 8u || index == 13u || index == 18u || index == 23u) {
            if (character != '-') {
                return false;
            }
            continue;
        }
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'))) {
            return false;
        }
    }

    return true;
}

inline bool is_reason_string(const std::string &value) {
    if (value.empty() || value.size() > GM_CONTROL_REASON_MAX_BYTES || !is_ascii(value)) {
        return false;
    }
    for (unsigned char character : value) {
        if (character < 0x20u || character == 0x7fu) {
            return false;
        }
    }
    return true;
}

inline bool parse_decimal_u64_string(const std::string &value, uint64_t *out) {
    if (value.empty() || value.size() > 20u) {
        return false;
    }
    if (value.size() > 1u && value[0] == '0') {
        return false;
    }

    uint64_t parsed = 0;
    for (char character : value) {
        if (character < '0' || character > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(character - '0');
        if (parsed > (std::numeric_limits<uint64_t>::max() - digit) / 10u) {
            return false;
        }
        parsed = (parsed * 10u) + digit;
    }

    if (out != nullptr) {
        *out = parsed;
    }
    return true;
}

inline void copy_string_field(char *destination, size_t destination_size, const std::string &value) {
    std::memset(destination, 0, destination_size);
    if (destination_size == 0u) {
        return;
    }
    const size_t copy_size = value.size() < destination_size - 1u ? value.size() : destination_size - 1u;
    std::memcpy(destination, value.data(), copy_size);
}

inline gm_status parse_profile(const JsonValue &object, gm_audio_profile *out_profile) {
    if (!object_has_exact_keys(object, {"codec", "sample_rate_hz", "channels", "channel_layout", "frames_per_packet"})) {
        return GM_BAD_MESSAGE;
    }

    const std::string *codec_text = nullptr;
    const std::string *layout_text = nullptr;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    uint32_t frames_per_packet = 0;
    if (!get_required_string(object, "codec", &codec_text) ||
        !get_required_u32(object, "sample_rate_hz", 0u, std::numeric_limits<uint32_t>::max(), &sample_rate) ||
        !get_required_u32(object, "channels", 0u, std::numeric_limits<uint16_t>::max(), &channels) ||
        !get_required_string(object, "channel_layout", &layout_text) ||
        !get_required_u32(object, "frames_per_packet", 0u, std::numeric_limits<uint16_t>::max(), &frames_per_packet)) {
        return GM_BAD_MESSAGE;
    }

    gm_audio_profile profile{};
    profile.struct_size = sizeof(gm_audio_profile);
    profile.abi_version = GM_ABI_VERSION;
    profile.sample_rate_hz = sample_rate;
    profile.channels = static_cast<uint16_t>(channels);
    profile.frames_per_packet = static_cast<uint16_t>(frames_per_packet);

    if (*codec_text == "pcm_s16le") {
        profile.codec = GM_AUDIO_CODEC_PCM_S16LE;
        profile.packet_interval_us = 5000u;
        profile.payload_bytes = GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES;
    } else if (*codec_text == "opus") {
        profile.codec = GM_AUDIO_CODEC_OPUS;
        profile.packet_interval_us = 10000u;
        profile.payload_bytes = GM_AUDIO_OPUS_MAX_PAYLOAD_BYTES;
    } else {
        return GM_BAD_MESSAGE;
    }

    gm_status status = GM_BAD_MESSAGE;
    if (*layout_text == "stereo") {
        profile.channel_layout = GM_CHANNEL_LAYOUT_STEREO;
        status = gm_audio_profile_validate(&profile);
    } else if (*layout_text == "mono") {
        profile.channel_layout = GM_CHANNEL_LAYOUT_MONO;
        if (profile.codec == GM_AUDIO_CODEC_PCM_S16LE) {
            profile.payload_bytes = GM_MICROPHONE_PAYLOAD_BYTES;
        }
        status = gm_microphone_profile_validate(&profile);
    }
    if (status != GM_OK) {
        return status;
    }

    *out_profile = profile;
    return GM_OK;
}

inline gm_status parse_video_profile(const JsonValue &object, gm_video_profile *out_profile) {
    const std::string *codec = nullptr;
    gm_video_profile profile{};
    if (!object_has_exact_keys(object, {"codec", "width", "height", "frames_per_second"}) ||
        !get_required_string(object, "codec", &codec) || *codec != "h264" ||
        !get_required_u32(object, "width", 1u, std::numeric_limits<uint32_t>::max(), &profile.width) ||
        !get_required_u32(object, "height", 1u, std::numeric_limits<uint32_t>::max(), &profile.height) ||
        !get_required_u32(object, "frames_per_second", 1u, std::numeric_limits<uint32_t>::max(),
                          &profile.frames_per_second)) {
        return GM_BAD_MESSAGE;
    }
    profile.codec = GM_VIDEO_CODEC_H264;
    const gm_status status = gm_video_profile_validate(&profile);
    if (status == GM_OK) {
        *out_profile = profile;
    }
    return status;
}

inline bool is_known_error_code(const std::string &code) {
    return code == "BAD_REQUEST" || code == "UNSUPPORTED_VERSION" || code == "UNAUTHORIZED" ||
           code == "FORBIDDEN" || code == "NOT_FOUND" || code == "STATE_CONFLICT" ||
           code == "RESOURCE_BUSY" || code == "DEVICE_UNAVAILABLE" || code == "PATH_UNVALIDATED" ||
           code == "UNSUPPORTED_PROFILE" || code == "LIMIT_EXCEEDED" || code == "TIMEOUT" ||
           code == "INTERNAL";
}
}
