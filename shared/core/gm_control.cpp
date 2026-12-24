#include "gm_json.h"

namespace {
using namespace ghostmedia::json;

gm_status enforce_v1_message_size(gm_bytes json_text, const JsonValue &root) {
    const JsonValue *type = find_member(root, "type");
    const bool is_hello = type != nullptr && type->kind == JsonKind::string && type->string_value == "session.hello";
    if (!is_hello && json_text.size > GM_CONTROL_MESSAGE_MAX_BYTES) {
        return GM_LIMIT_EXCEEDED;
    }
    return GM_OK;
}

bool is_attach_token(const std::string &token) {
    return token.size() == GM_VIDEO_TOKEN_HEX_BYTES && token.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool validate_capabilities(const JsonValue &object, uint8_t *out_microphone, uint8_t *out_camera, uint8_t *out_input, uint8_t *out_clipboard) {
    if (!object_has_keys(object, {"audio_send", "audio_receive", "microphone", "camera", "audio_profiles"}, {"input", "clipboard"})) {
        return false;
    }

    bool audio_send = false;
    bool audio_receive = false;
    bool microphone = false;
    bool camera = false;
    const JsonValue *profiles = nullptr;
    if (!get_required_bool(object, "audio_send", &audio_send) ||
        !get_required_bool(object, "audio_receive", &audio_receive) ||
        !get_required_bool(object, "microphone", &microphone) || !get_required_bool(object, "camera", &camera) ||
        !get_required_array(object, "audio_profiles", &profiles)) {
        return false;
    }

    if (audio_send) {
        return false;
    }
    bool input = false;
    if (find_member(object, "input") != nullptr && !get_required_bool(object, "input", &input)) {
        return false;
    }
    bool clipboard = false;
    if (find_member(object, "clipboard") != nullptr && !get_required_bool(object, "clipboard", &clipboard)) {
        return false;
    }
    *out_clipboard = clipboard ? 1u : 0u;
    *out_input = input ? 1u : 0u;
    *out_camera = camera ? 1u : 0u;
    *out_microphone = microphone ? 1u : 0u;

    if (audio_receive) {
        if (profiles->array_values.empty() || profiles->array_values.size() > 2u) {
            return false;
        }
    } else if (!profiles->array_values.empty()) {
        return false;
    }

    for (const JsonValue &profile : profiles->array_values) {
        gm_audio_profile parsed{};
        // These are speaker profiles; the microphone has only one, so it is not listed.
        if (parse_profile(profile, &parsed) != GM_OK || parsed.channel_layout != GM_CHANNEL_LAYOUT_STEREO) {
            return false;
        }
    }

    return true;
}

bool validate_limits(const JsonValue &object) {
    uint32_t max_audio_subscribers = 0;
    uint32_t playout_min = 0;
    uint32_t playout_max = 0;
    return object_has_exact_keys(object, {"max_audio_subscribers", "playout_target_ms_min", "playout_target_ms_max"}) &&
           get_required_u32(object, "max_audio_subscribers", 0u, std::numeric_limits<uint32_t>::max(),
                            &max_audio_subscribers) &&
           get_required_u32(object, "playout_target_ms_min", 0u, std::numeric_limits<uint32_t>::max(), &playout_min) &&
           get_required_u32(object, "playout_target_ms_max", 0u, std::numeric_limits<uint32_t>::max(), &playout_max) &&
           playout_min <= playout_max;
}

gm_status validate_versions(const JsonValue &array, gm_control_message_info *out_info) {
    if (array.array_values.empty() || array.array_values.size() > GM_CONTROL_MAX_ARRAY_ELEMENTS) {
        return GM_BAD_MESSAGE;
    }

    uint64_t previous = 256u;
    bool saw_v1 = false;
    out_info->versions_count = static_cast<uint8_t>(array.array_values.size());
    for (size_t index = 0; index < array.array_values.size(); ++index) {
        const JsonValue &value = array.array_values[index];
        if (value.kind != JsonKind::number || value.number_value < 1u || value.number_value > 255u ||
            value.number_value >= previous) {
            return GM_BAD_MESSAGE;
        }
        previous = value.number_value;
        saw_v1 = saw_v1 || value.number_value == 1u;
        out_info->versions[index] = static_cast<uint8_t>(value.number_value);
    }

    return saw_v1 ? GM_OK : GM_UNSUPPORTED_VERSION;
}

bool is_endpoint_state(const std::string &state) {
    return state == "available" || state == "unavailable" || state == "faulted";
}

bool is_state_token(const std::string &state) {
    return is_reason_string(state);
}

bool is_path_state(const std::string &state) {
    return state == "bound" || state == "probing";
}

gm_status validate_required_decimal_string(const JsonValue &object, std::string_view name) {
    const std::string *value = nullptr;
    if (!get_required_string(object, name, &value) || !parse_decimal_u64_string(*value, nullptr)) {
        return GM_BAD_MESSAGE;
    }
    return GM_OK;
}

gm_status validate_request(const JsonValue &root, const std::string &type, gm_control_message_info *out_info) {
    if (type == "session.hello") {
        const bool has_microphone = find_member(root, "microphone") != nullptr;
        const bool has_camera = find_member(root, "camera") != nullptr;
        if (!object_has_keys(root, {"v", "id", "type", "role", "client_name", "versions", "udp_port"},
                             {"microphone", "camera", "input", "clipboard"})) {
            return GM_BAD_MESSAGE;
        }
        bool input = false;
        if (find_member(root, "input") != nullptr && (!get_required_bool(root, "input", &input) || !input)) {
            return GM_BAD_MESSAGE; // It is left out rather than sent as false.
        }
        out_info->input = input ? 1u : 0u;
        bool clipboard = false;
        if (find_member(root, "clipboard") != nullptr && (!get_required_bool(root, "clipboard", &clipboard) || !clipboard)) {
            return GM_BAD_MESSAGE;
        }
        out_info->clipboard = clipboard ? 1u : 0u;
        bool camera = false;
        if (has_camera && !get_required_bool(root, "camera", &camera)) {
            return GM_BAD_MESSAGE;
        }
        out_info->camera = camera ? 1u : 0u;
        bool microphone = false;
        if (has_microphone && !get_required_bool(root, "microphone", &microphone)) {
            return GM_BAD_MESSAGE;
        }
        out_info->microphone = microphone ? 1u : 0u;
        const std::string *role = nullptr;
        const std::string *client_name = nullptr;
        const JsonValue *versions = nullptr;
        if (!get_required_string(root, "role", &role) || *role != "win-client" ||
            !get_required_string(root, "client_name", &client_name) ||
            client_name->size() > GM_CONTROL_CLIENT_NAME_MAX_BYTES ||
            !get_required_array(root, "versions", &versions) ||
            !get_required_u32(root, "udp_port", 1u, 65535u, &out_info->udp_port)) {
            return GM_BAD_MESSAGE;
        }
        gm_status status = validate_versions(*versions, out_info);
        if (status != GM_OK) {
            return status;
        }
        out_info->kind = GM_CONTROL_REQUEST_SESSION_HELLO;
        out_info->mutating = 1u;
        copy_string_field(out_info->role, sizeof(out_info->role), *role);
        copy_string_field(out_info->client_name, sizeof(out_info->client_name), *client_name);
        return GM_OK;
    }

    if (type == "transport.bind") {
        if (!object_has_exact_keys(root, {"v", "id", "type", "session_id", "udp_port"})) {
            return GM_BAD_MESSAGE;
        }
        const std::string *session_id = nullptr;
        if (!get_required_string(root, "session_id", &session_id) || !is_lower_hex_session_id(*session_id) ||
            !get_required_u32(root, "udp_port", 1u, 65535u, &out_info->udp_port)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_TRANSPORT_BIND;
        out_info->mutating = 1u;
        copy_string_field(out_info->session_id, sizeof(out_info->session_id), *session_id);
        return GM_OK;
    }

    if (type == "stream.open") {
        const std::string *kind = nullptr;
        const std::string *direction = nullptr;
        const JsonValue *profile = nullptr;
        if (get_required_string(root, "kind", &kind) && (*kind == "input" || *kind == "clipboard")) {
            if (!object_has_exact_keys(root, {"v", "id", "type", "kind"})) {
                return GM_BAD_MESSAGE;
            }
            out_info->kind = GM_CONTROL_REQUEST_STREAM_OPEN;
            out_info->mutating = 1u;
            (*kind == "input" ? out_info->input_stream : out_info->clipboard_stream) = 1u;
            return GM_OK;
        }
        if (!get_required_string(root, "kind", &kind) || !get_required_string(root, "direction", &direction) ||
            !get_required_object(root, "profile", &profile)) {
            return GM_BAD_MESSAGE;
        }
        if (*kind == "video") {
            if (!object_has_exact_keys(root, {"v", "id", "type", "kind", "direction", "profile"}) ||
                *direction != "apple_to_win") {
                return GM_BAD_MESSAGE;
            }
            out_info->kind = GM_CONTROL_REQUEST_STREAM_OPEN;
            out_info->mutating = 1u;
            out_info->direction = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
            return parse_video_profile(*profile, &out_info->video_profile);
        }
        if (*kind != "audio") {
            return GM_BAD_MESSAGE;
        }
        uint32_t layout = GM_CHANNEL_LAYOUT_UNKNOWN;
        if (*direction == "win_to_apple") {
            if (!object_has_exact_keys(root, {"v", "id", "type", "kind", "direction", "profile", "playout_target_ms"}) ||
                !get_required_u32(root, "playout_target_ms", 15u, 120u, &out_info->playout_target_ms)) {
                return GM_BAD_MESSAGE;
            }
            out_info->direction = GM_MEDIA_DIRECTION_WIN_TO_APPLE;
            layout = GM_CHANNEL_LAYOUT_STEREO;
        } else if (*direction == "apple_to_win") {
            if (!object_has_exact_keys(root, {"v", "id", "type", "kind", "direction", "profile"})) {
                return GM_BAD_MESSAGE;
            }
            out_info->direction = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
            layout = GM_CHANNEL_LAYOUT_MONO;
        } else {
            return GM_BAD_MESSAGE;
        }
        gm_status status = parse_profile(*profile, &out_info->profile);
        if (status != GM_OK) {
            return status;
        }
        if (out_info->profile.channel_layout != layout) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_STREAM_OPEN;
        out_info->mutating = 1u;
        return GM_OK;
    }

    if (type == "stream.start") {
        // The microphone's and the camera's start name their direction instead of a
        // timestamp, because the Apple side owns those timelines. Input and the clipboard run both ways.
        out_info->kind = GM_CONTROL_REQUEST_STREAM_START;
        out_info->mutating = 1u;
        if (object_has_exact_keys(root, {"v", "id", "type", "stream_id", "direction"})) {
            const std::string *direction = nullptr;
            if (!get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
                !get_required_string(root, "direction", &direction) || (*direction != "apple_to_win" && *direction != "both")) {
                return GM_BAD_MESSAGE;
            }
            if (*direction == "both") {
                out_info->input_stream = 1u;
                return GM_OK;
            }
            out_info->direction = GM_MEDIA_DIRECTION_APPLE_TO_WIN;
            return GM_OK;
        }
        if (!object_has_exact_keys(root, {"v", "id", "type", "stream_id", "first_media_timestamp"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id)) {
            return GM_BAD_MESSAGE;
        }
        const std::string *first_media_timestamp = nullptr;
        if (!get_required_string(root, "first_media_timestamp", &first_media_timestamp) ||
            !parse_decimal_u64_string(*first_media_timestamp, nullptr)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->first_media_timestamp, sizeof(out_info->first_media_timestamp), *first_media_timestamp);
        return GM_OK;
    }

    if (type == "stream.stop" || type == "stream.close") {
        if (!object_has_exact_keys(root, {"v", "id", "type", "stream_id"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = type == "stream.stop" ? GM_CONTROL_REQUEST_STREAM_STOP : GM_CONTROL_REQUEST_STREAM_CLOSE;
        out_info->mutating = 1u;
        return GM_OK;
    }

    if (type == "camera.keyframe") {
        if (!object_has_exact_keys(root, {"v", "id", "type", "stream_id"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_CAMERA_KEYFRAME;
        out_info->mutating = 1u;
        return GM_OK;
    }

    if (type == "stream.rekey") {
        if (!object_has_exact_keys(root, {"v", "id", "type", "stream_id", "key_epoch"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
            !get_required_u32(root, "key_epoch", 1u, std::numeric_limits<uint32_t>::max(), &out_info->key_epoch)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_STREAM_REKEY;
        out_info->mutating = 1u;
        return GM_OK;
    }

    if (type == "status.get") {
        if (!object_has_exact_keys(root, {"v", "id", "type"})) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_STATUS_GET;
        out_info->mutating = 0u;
        return GM_OK;
    }

    if (type == "ping") {
        if (!object_has_exact_keys(root, {"v", "id", "type", "token"})) {
            return GM_BAD_MESSAGE;
        }
        const std::string *token = nullptr;
        if (!get_required_string(root, "token", &token) || token->empty() || token->size() > GM_CONTROL_TOKEN_MAX_BYTES ||
            !is_ascii(*token)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_REQUEST_PING;
        out_info->mutating = 0u;
        copy_string_field(out_info->token, sizeof(out_info->token), *token);
        return GM_OK;
    }

    if (type == "session.close") {
        const bool has_reason = find_member(root, "reason") != nullptr;
        if (!(has_reason ? object_has_exact_keys(root, {"v", "id", "type", "reason"})
                         : object_has_exact_keys(root, {"v", "id", "type"}))) {
            return GM_BAD_MESSAGE;
        }
        const std::string *reason = nullptr;
        if (!get_optional_string(root, "reason", &reason)) {
            return GM_BAD_MESSAGE;
        }
        if (reason != nullptr) {
            if (!is_reason_string(*reason)) {
                return GM_BAD_MESSAGE;
            }
            out_info->has_reason = 1u;
            copy_string_field(out_info->reason, sizeof(out_info->reason), *reason);
        }
        out_info->kind = GM_CONTROL_REQUEST_SESSION_CLOSE;
        out_info->mutating = 1u;
        return GM_OK;
    }

    return GM_BAD_MESSAGE;
}

gm_status validate_error(const JsonValue &root, gm_control_message_info *out_info) {
    if (!object_has_exact_keys(root, {"v", "id", "type", "error"})) {
        return GM_BAD_MESSAGE;
    }
    const JsonValue *error = nullptr;
    const std::string *code = nullptr;
    const std::string *message = nullptr;
    bool retryable = false;
    if (!get_required_object(root, "error", &error) ||
        !object_has_exact_keys(*error, {"code", "message", "retryable"}) ||
        !get_required_string(*error, "code", &code) || !is_known_error_code(*code) ||
        !get_required_string(*error, "message", &message) || message->size() > 256u ||
        !get_required_bool(*error, "retryable", &retryable)) {
        return GM_BAD_MESSAGE;
    }
    (void)retryable;
    copy_string_field(out_info->error_code, sizeof(out_info->error_code), *code);
    out_info->kind = GM_CONTROL_RESPONSE_ERROR;
    return GM_OK;
}

gm_status validate_result(const JsonValue &root, gm_control_message_info *out_info) {
    const JsonValue *result = nullptr;
    if (!object_has_exact_keys(root, {"v", "id", "type", "result"}) ||
        !get_required_object(root, "result", &result)) {
        return GM_BAD_MESSAGE;
    }

    if (object_has_exact_keys(*result, {"version", "role", "server_id", "session_id", "boot_id", "udp_port", "capabilities", "limits"})) {
        uint32_t version = 0;
        uint32_t udp_port = 0;
        const std::string *role = nullptr;
        const std::string *server_id = nullptr;
        const std::string *session_id = nullptr;
        const std::string *boot_id = nullptr;
        const JsonValue *capabilities = nullptr;
        const JsonValue *limits = nullptr;
        if (!get_required_u32(*result, "version", 1u, 255u, &version) || version != GM_PROTOCOL_MAJOR ||
            !get_required_string(*result, "role", &role) || *role != "apple-output-server" ||
            !get_required_string(*result, "server_id", &server_id) || !is_lower_uuid(*server_id) ||
            !get_required_string(*result, "session_id", &session_id) || !is_lower_hex_session_id(*session_id) ||
            !get_required_string(*result, "boot_id", &boot_id) || !is_lower_uuid(*boot_id) ||
            !get_required_u32(*result, "udp_port", 1u, 65535u, &udp_port) ||
            !get_required_object(*result, "capabilities", &capabilities) || !validate_capabilities(*capabilities, &out_info->microphone, &out_info->camera, &out_info->input, &out_info->clipboard) ||
            !get_required_object(*result, "limits", &limits) || !validate_limits(*limits)) {
            return GM_BAD_MESSAGE;
        }
        (void)udp_port;
        out_info->udp_port = udp_port;
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        copy_string_field(out_info->role, sizeof(out_info->role), *role);
        copy_string_field(out_info->server_id, sizeof(out_info->server_id), *server_id);
        copy_string_field(out_info->boot_id, sizeof(out_info->boot_id), *boot_id);
        copy_string_field(out_info->session_id, sizeof(out_info->session_id), *session_id);
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"udp_port", "path_state"})) {
        uint32_t udp_port = 0;
        const std::string *path_state = nullptr;
        if (!get_required_u32(*result, "udp_port", 1u, 65535u, &udp_port) ||
            !get_required_string(*result, "path_state", &path_state) || *path_state != "bound") {
            return GM_BAD_MESSAGE;
        }
        out_info->udp_port = udp_port;
        copy_string_field(out_info->path_state, sizeof(out_info->path_state), *path_state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"stream_id", "key_epoch", "profile", "packet_interval_us", "path_state"})) {
        uint32_t packet_interval_us = 0;
        const std::string *path_state = nullptr;
        const JsonValue *profile = nullptr;
        if (!get_required_u32(*result, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
            !get_required_u32(*result, "key_epoch", 1u, std::numeric_limits<uint32_t>::max(), &out_info->key_epoch) ||
            !get_required_object(*result, "profile", &profile) || parse_profile(*profile, &out_info->profile) != GM_OK ||
            !get_required_u32(*result, "packet_interval_us", 0u, std::numeric_limits<uint32_t>::max(), &packet_interval_us) ||
            !get_required_string(*result, "path_state", &path_state) || *path_state != "probing") {
            return GM_BAD_MESSAGE;
        }
        if (packet_interval_us != out_info->profile.packet_interval_us) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->path_state, sizeof(out_info->path_state), *path_state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"stream_id", "profile"})) {
        const JsonValue *profile = nullptr;
        if (!get_required_u32(*result, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
            !get_required_object(*result, "profile", &profile) ||
            parse_video_profile(*profile, &out_info->video_profile) != GM_OK) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"state", "attach_token"})) {
        const std::string *state = nullptr;
        const std::string *token = nullptr;
        if (!get_required_string(*result, "state", &state) || *state != "started" ||
            !get_required_string(*result, "attach_token", &token) || !is_attach_token(*token)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        copy_string_field(out_info->attach_token, sizeof(out_info->attach_token), *token);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"stream_id", "key_epoch", "state"})) {
        const std::string *state = nullptr;
        if (!get_required_u32(*result, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
            !get_required_u32(*result, "key_epoch", 1u, std::numeric_limits<uint32_t>::max(), &out_info->key_epoch) ||
            !get_required_string(*result, "state", &state) || !is_state_token(*state)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"stream_id", "state"})) {
        const std::string *state = nullptr;
        if (!get_required_u32(*result, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id) ||
            !get_required_string(*result, "state", &state) || !is_state_token(*state)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"state", "first_media_timestamp"})) {
        const std::string *state = nullptr;
        const std::string *first_media_timestamp = nullptr;
        if (!get_required_string(*result, "state", &state) || *state != "started" ||
            !get_required_string(*result, "first_media_timestamp", &first_media_timestamp) ||
            !parse_decimal_u64_string(*first_media_timestamp, nullptr)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        copy_string_field(out_info->first_media_timestamp, sizeof(out_info->first_media_timestamp), *first_media_timestamp);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"state"})) {
        const std::string *state = nullptr;
        if (!get_required_string(*result, "state", &state) || !is_state_token(*state)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"output_state", "session_stream_state", "transport_state", "feedback_age_ms"})) {
        uint32_t feedback_age_ms = 0;
        const std::string *output_state = nullptr;
        const std::string *session_stream_state = nullptr;
        const std::string *transport_state = nullptr;
        if (!get_required_string(*result, "output_state", &output_state) || !is_endpoint_state(*output_state) ||
            !get_required_string(*result, "session_stream_state", &session_stream_state) || !is_state_token(*session_stream_state) ||
            !get_required_string(*result, "transport_state", &transport_state) || !is_state_token(*transport_state) ||
            !get_required_u32(*result, "feedback_age_ms", 0u, 6000u, &feedback_age_ms)) {
            return GM_BAD_MESSAGE;
        }
        copy_string_field(out_info->output_state, sizeof(out_info->output_state), *output_state);
        copy_string_field(out_info->session_stream_state, sizeof(out_info->session_stream_state), *session_stream_state);
        copy_string_field(out_info->transport_state, sizeof(out_info->transport_state), *transport_state);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    if (object_has_exact_keys(*result, {"token", "monotonic_ns"})) {
        const std::string *token = nullptr;
        if (!get_required_string(*result, "token", &token) || token->empty() || token->size() > GM_CONTROL_TOKEN_MAX_BYTES ||
            !is_ascii(*token) || validate_required_decimal_string(*result, "monotonic_ns") != GM_OK) {
            return GM_BAD_MESSAGE;
        }
        const std::string *monotonic_ns = nullptr;
        (void)get_required_string(*result, "monotonic_ns", &monotonic_ns);
        copy_string_field(out_info->token, sizeof(out_info->token), *token);
        copy_string_field(out_info->monotonic_ns, sizeof(out_info->monotonic_ns), *monotonic_ns);
        out_info->kind = GM_CONTROL_RESPONSE_RESULT;
        return GM_OK;
    }

    return GM_BAD_MESSAGE;
}

gm_status validate_event(const JsonValue &root, const std::string &type, gm_control_message_info *out_info) {
    if (type == "event.stream.started") {
        if (!object_has_exact_keys(root, {"v", "type", "stream_id", "first_media_timestamp"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id)) {
            return GM_BAD_MESSAGE;
        }
        const std::string *first_media_timestamp = nullptr;
        if (!get_required_string(root, "first_media_timestamp", &first_media_timestamp) ||
            !parse_decimal_u64_string(*first_media_timestamp, nullptr)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_EVENT_STREAM_STARTED;
        copy_string_field(out_info->first_media_timestamp, sizeof(out_info->first_media_timestamp), *first_media_timestamp);
        return GM_OK;
    }

    if (type == "event.stream.stopped") {
        if (!object_has_exact_keys(root, {"v", "type", "stream_id", "reason"}) ||
            !get_required_u32(root, "stream_id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->stream_id)) {
            return GM_BAD_MESSAGE;
        }
        const std::string *reason = nullptr;
        if (!get_required_string(root, "reason", &reason) || !is_reason_string(*reason)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_EVENT_STREAM_STOPPED;
        out_info->has_reason = 1u;
        copy_string_field(out_info->reason, sizeof(out_info->reason), *reason);
        return GM_OK;
    }

    if (type == "event.output.state") {
        const std::string *state = nullptr;
        const std::string *reason = nullptr;
        if (!object_has_exact_keys(root, {"v", "type", "state", "reason"}) ||
            !get_required_string(root, "state", &state) || !is_endpoint_state(*state) ||
            !get_required_string(root, "reason", &reason) || !is_reason_string(*reason)) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = GM_CONTROL_EVENT_OUTPUT_STATE;
        out_info->has_reason = 1u;
        copy_string_field(out_info->state, sizeof(out_info->state), *state);
        copy_string_field(out_info->reason, sizeof(out_info->reason), *reason);
        return GM_OK;
    }

    if (type == "event.microphone.permitted" || type == "event.camera.permitted") {
        if (!object_has_exact_keys(root, {"v", "type"})) {
            return GM_BAD_MESSAGE;
        }
        out_info->kind = type == "event.camera.permitted" ? GM_CONTROL_EVENT_CAMERA_PERMITTED
                                                          : GM_CONTROL_EVENT_MICROPHONE_PERMITTED;
        return GM_OK;
    }

    if (type == "event.session.expiring") {
        const std::string *reason = nullptr;
        if (!object_has_exact_keys(root, {"v", "type", "reason", "deadline_monotonic_ns"}) ||
            !get_required_string(root, "reason", &reason) || !is_reason_string(*reason)) {
            return GM_BAD_MESSAGE;
        }
        gm_status status = validate_required_decimal_string(root, "deadline_monotonic_ns");
        if (status != GM_OK) {
            return status;
        }
        out_info->kind = GM_CONTROL_EVENT_SESSION_EXPIRING;
        out_info->has_reason = 1u;
        const std::string *deadline_monotonic_ns = nullptr;
        (void)get_required_string(root, "deadline_monotonic_ns", &deadline_monotonic_ns);
        copy_string_field(out_info->reason, sizeof(out_info->reason), *reason);
        copy_string_field(
            out_info->monotonic_ns,
            sizeof(out_info->monotonic_ns),
            *deadline_monotonic_ns
        );
        return GM_OK;
    }

    return GM_BAD_MESSAGE;
}

gm_status parse_message_impl(gm_bytes json_text, gm_control_message_info *out_info) {
    if (out_info == nullptr || out_info->struct_size < sizeof(gm_control_message_info)) {
        return GM_BAD_ARGUMENT;
    }

    const size_t caller_size = out_info->struct_size;
    std::memset(out_info, 0, sizeof(gm_control_message_info));
    out_info->struct_size = caller_size;
    out_info->abi_version = GM_ABI_VERSION;
    out_info->profile.struct_size = sizeof(gm_audio_profile);
    out_info->profile.abi_version = GM_ABI_VERSION;

    JsonValue root;
    gm_status status = parse_json(json_text, root);
    if (status != GM_OK) {
        return status;
    }
    status = enforce_v1_message_size(json_text, root);
    if (status != GM_OK) {
        return status;
    }

    uint32_t version = 0;
    const std::string *type = nullptr;
    if (!get_required_u32(root, "v", 1u, 255u, &version) || !get_required_string(root, "type", &type) ||
        !is_type_string(*type)) {
        return GM_BAD_MESSAGE;
    }
    if (version != GM_PROTOCOL_MAJOR) {
        return GM_UNSUPPORTED_VERSION;
    }
    copy_string_field(out_info->type, sizeof(out_info->type), *type);

    if (type->rfind("event.", 0u) == 0u) {
        return validate_event(root, *type, out_info);
    }

    if (!get_required_u32(root, "id", 1u, std::numeric_limits<uint32_t>::max(), &out_info->id)) {
        return GM_BAD_MESSAGE;
    }

    if (*type == "result") {
        return validate_result(root, out_info);
    }
    if (*type == "error") {
        return validate_error(root, out_info);
    }
    return validate_request(root, *type, out_info);
}
}

gm_status gm_control_validate_json_text(gm_bytes json_text) {
    try {
        JsonValue root;
        gm_status status = parse_json(json_text, root);
        if (status != GM_OK) {
            return status;
        }
        return enforce_v1_message_size(json_text, root);
    } catch (const std::bad_alloc &) {
        return GM_LIMIT_EXCEEDED;
    } catch (...) {
        return GM_INTERNAL;
    }
}

gm_status gm_control_parse_message(gm_bytes json_text, gm_control_message_info *out_info) {
    try {
        return parse_message_impl(json_text, out_info);
    } catch (const std::bad_alloc &) {
        return GM_LIMIT_EXCEEDED;
    } catch (...) {
        return GM_INTERNAL;
    }
}

gm_status gm_microphone_profile_validate(const gm_audio_profile *profile) {
    if (profile == nullptr || profile->struct_size < sizeof(gm_audio_profile) || profile->abi_version != GM_ABI_VERSION) {
        return GM_BAD_ARGUMENT;
    }
    return profile->codec == GM_AUDIO_CODEC_PCM_S16LE && profile->sample_rate_hz == GM_AUDIO_SAMPLE_RATE_HZ &&
                   profile->channels == 1u && profile->channel_layout == GM_CHANNEL_LAYOUT_MONO &&
                   profile->frames_per_packet == 240u &&
                   (profile->packet_interval_us == 0u || profile->packet_interval_us == 5000u) &&
                   (profile->payload_bytes == 0u || profile->payload_bytes == GM_MICROPHONE_PAYLOAD_BYTES)
               ? GM_OK : GM_BAD_MESSAGE;
}

gm_status gm_audio_profile_validate(const gm_audio_profile *profile) {
    if (profile == nullptr || profile->struct_size < sizeof(gm_audio_profile) || profile->abi_version != GM_ABI_VERSION) {
        return GM_BAD_ARGUMENT;
    }
    if (profile->sample_rate_hz != 48000u || profile->channels != 2u ||
        profile->channel_layout != GM_CHANNEL_LAYOUT_STEREO) {
        return GM_BAD_MESSAGE;
    }

    if (profile->codec == GM_AUDIO_CODEC_PCM_S16LE) {
        if (profile->frames_per_packet != 240u) {
            return GM_BAD_MESSAGE;
        }
        if ((profile->packet_interval_us != 0u && profile->packet_interval_us != 5000u) ||
            (profile->payload_bytes != 0u && profile->payload_bytes != GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES)) {
            return GM_BAD_MESSAGE;
        }
        return GM_OK;
    }

    if (profile->codec == GM_AUDIO_CODEC_OPUS) {
        if (profile->frames_per_packet != 480u) {
            return GM_BAD_MESSAGE;
        }
        if ((profile->packet_interval_us != 0u && profile->packet_interval_us != 10000u) ||
            (profile->payload_bytes != 0u && profile->payload_bytes != GM_AUDIO_OPUS_MAX_PAYLOAD_BYTES)) {
            return GM_BAD_MESSAGE;
        }
        return GM_OK;
    }

    return GM_BAD_MESSAGE;
}