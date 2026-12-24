#ifndef GHOSTMEDIA_GM_CORE_H
#define GHOSTMEDIA_GM_CORE_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(GM_CORE_SHARED)
#if defined(GM_CORE_BUILD)
#define GM_API __declspec(dllexport)
#else
#define GM_API __declspec(dllimport)
#endif
#else
#define GM_API
#endif

#define GM_ABI_VERSION 1u
#define GM_PROTOCOL_MAJOR 1u
#define GM_CONTROL_FRAME_HEADER_BYTES 4u
#define GM_CONTROL_FRAME_MIN_PAYLOAD_BYTES 2u
#define GM_CONTROL_FRAME_MAX_PAYLOAD_BYTES 65536u
#define GM_CONTROL_MESSAGE_MAX_BYTES 8192u
#define GM_CONTROL_HELLO_MAX_BYTES 12288u
#define GM_CONTROL_MAX_DEPTH 16u
#define GM_CONTROL_MAX_OBJECT_MEMBERS 32u
#define GM_CONTROL_MAX_MESSAGE_MEMBERS 64u
#define GM_CONTROL_MAX_ARRAY_ELEMENTS 8u
#define GM_CONTROL_MAX_STRING_BYTES 4096u
#define GM_CONTROL_TYPE_MAX_BYTES 64u
#define GM_CONTROL_CLIENT_NAME_MAX_BYTES 128u
#define GM_CONTROL_TOKEN_MAX_BYTES 64u
#define GM_CONTROL_REASON_MAX_BYTES 64u
#define GM_CONTROL_SESSION_ID_HEX_BYTES 32u
#define GM_CONTROL_ROLE_MAX_BYTES 32u
#define GM_CONTROL_DECIMAL_U64_MAX_BYTES 20u
#define GM_CONTROL_UUID_BYTES 36u

#define GM_SESSION_ID_BYTES 16u
#define GM_MEDIA_HEADER_BYTES 64u
#define GM_MEDIA_TAG_BYTES 16u
#define GM_MEDIA_MIN_DATAGRAM_BYTES 80u
#define GM_MEDIA_MAX_DATAGRAM_BYTES 1500u
#define GM_MEDIA_MAX_PAYLOAD_BYTES 1420u
#define GM_MEDIA_NONCE_BYTES 12u
#define GM_REPLAY_WINDOW_BITS 1024u
#define GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES 960u
#define GM_MICROPHONE_PAYLOAD_BYTES 480u

/* The camera's own TCP connection (docs/04 section 6). */
#define GM_VIDEO_TOKEN_BYTES 32u
#define GM_VIDEO_TOKEN_HEX_BYTES 64u
#define GM_VIDEO_ATTACH_BYTES 56u
#define GM_VIDEO_FRAME_HEADER_BYTES 24u
#define GM_VIDEO_MAX_FRAME_BYTES 1048576u
#define GM_VIDEO_FRAME_KEYFRAME 1u

/* The input connection (docs/12). */
#define GM_INPUT_TOKEN_BYTES 32u
#define GM_INPUT_ATTACH_BYTES 56u
#define GM_INPUT_MESSAGE_BYTES 32u
#define GM_INPUT_MAX_BUTTON 5u
#define GM_INPUT_MAX_WHEEL 12000
#define GM_MAX_MONITORS 16u
#define GM_MAX_DESK_EXITS 64u

/* The clipboard connection (docs/12 section 8). */
#define GM_CLIPBOARD_TOKEN_BYTES 32u
#define GM_CLIPBOARD_ATTACH_BYTES 56u
#define GM_CLIPBOARD_HEADER_BYTES 16u
#define GM_CLIPBOARD_FORMATS 2u
#define GM_CLIPBOARD_MAX_PART_BYTES 65536u
#define GM_CLIPBOARD_SMALL_TEXT_BYTES 65536u
#define GM_CLIPBOARD_MAX_TEXT_BYTES 1048576u
#define GM_CLIPBOARD_MAX_PNG_BYTES 33554432u
#define GM_CLIPBOARD_PNG_START_BYTES 24u
#define GM_CLIPBOARD_MAX_SIDE 16384u
#define GM_CLIPBOARD_MAX_PIXELS 64000000u
#define GM_MONITOR_MAX_POSITION 1048576
#define GM_AUDIO_OPUS_MAX_PAYLOAD_BYTES 1128u

/* The group's signed configuration (docs/13 section 11). */
#define GM_GROUP_ID_BYTES 16u
#define GM_GROUP_KEY_BYTES 32u
#define GM_GROUP_SPKI_BYTES 44u
#define GM_GROUP_SIGNATURE_BYTES 64u
#define GM_GROUP_LABEL_BYTES 64u
#define GM_GROUP_HEADER_BYTES 40u
#define GM_GROUP_MEMBER_BYTES 100u
#define GM_GROUP_ROUTE_BYTES 24u
#define GM_GROUP_PLACE_BYTES 20u
#define GM_GROUP_MAX_MEMBERS 256u
#define GM_GROUP_MAX_ROUTES 1024u
#define GM_GROUP_NOBODY 0xFFFFu
#define GM_FEEDBACK_PAYLOAD_BYTES 32u
#define GM_AUDIO_SAMPLE_RATE_HZ 48000u
#define GM_RECEIVER_JITTER_CAPACITY_MS 300u
#define GM_RECEIVER_JITTER_CAPACITY_BYTES 65536u
#define GM_MEDIA_LOOKBEHIND_MS 120u
#define GM_MEDIA_LOOKAHEAD_MS 250u
#define GM_BRIDGE_CAPACITY_MS 100u
#define GM_BRIDGE_FRESHNESS_MS 50u
#define GM_SEND_CAPACITY_MS 40u
#define GM_SEND_FRESHNESS_MS 20u
#define GM_REKEY_GRACE_MS 5000u
#define GM_SPKI_DIGEST_BYTES 32u
#define GM_PEER_ID_BASE32_BYTES 52u
#define GM_TLS_EXPORTER_CONTEXT_BYTES 32u
#define GM_TLS_EXPORTER_OUTPUT_BYTES 64u
#define GM_TLS_EXPORTER_LABEL_BYTES 22u
#define GM_TLS_ALPN_BYTES 12u
#define GM_TLS_ALPN_MAX_BYTES 32u
#define GM_TLS_VERSION_1_3 0x0304u
#define GM_IDENTITY_LEAF_DER_MAX_BYTES 8192u
#define GM_CRYPTO_KEY_BYTES 32u
#define GM_RECEIVER_PRIME_WAIT_MS 500u
#define GM_JITTER_MAX_PACKETS 60u
#define GM_JITTER_BLOCK_SAMPLES 480u
#define GM_JITTER_STORAGE_SAMPLES (GM_JITTER_MAX_PACKETS * GM_JITTER_BLOCK_SAMPLES)

#ifdef __cplusplus
extern "C" {
#endif

typedef enum gm_status {
    GM_OK = 0,
    GM_BAD_ARGUMENT = 1,
    GM_BAD_MESSAGE = 2,
    GM_STATE_CONFLICT = 3,
    GM_LIMIT_EXCEEDED = 4,
    GM_BUFFER_TOO_SMALL = 5,
    GM_UNAUTHORIZED = 6,
    GM_NEED_MORE_DATA = 7,
    GM_UNSUPPORTED_VERSION = 8,
    GM_INTERNAL = 9
} gm_status;

typedef enum gm_control_message_kind {
    GM_CONTROL_MESSAGE_UNKNOWN = 0,
    GM_CONTROL_REQUEST_SESSION_HELLO = 1,
    GM_CONTROL_REQUEST_TRANSPORT_BIND = 2,
    GM_CONTROL_REQUEST_STREAM_OPEN = 3,
    GM_CONTROL_REQUEST_STREAM_START = 4,
    GM_CONTROL_REQUEST_STREAM_STOP = 5,
    GM_CONTROL_REQUEST_STREAM_CLOSE = 6,
    GM_CONTROL_REQUEST_STREAM_REKEY = 7,
    GM_CONTROL_REQUEST_STATUS_GET = 8,
    GM_CONTROL_REQUEST_PING = 9,
    GM_CONTROL_REQUEST_SESSION_CLOSE = 10,
    GM_CONTROL_REQUEST_CAMERA_KEYFRAME = 11,
    GM_CONTROL_RESPONSE_RESULT = 100,
    GM_CONTROL_RESPONSE_ERROR = 101,
    GM_CONTROL_EVENT_STREAM_STARTED = 200,
    GM_CONTROL_EVENT_STREAM_STOPPED = 201,
    GM_CONTROL_EVENT_OUTPUT_STATE = 202,
    GM_CONTROL_EVENT_SESSION_EXPIRING = 203,
    GM_CONTROL_EVENT_MICROPHONE_PERMITTED = 204,
    GM_CONTROL_EVENT_CAMERA_PERMITTED = 205
} gm_control_message_kind;

typedef enum gm_audio_codec {
    GM_AUDIO_CODEC_UNKNOWN = 0,
    GM_AUDIO_CODEC_PCM_S16LE = 1,
    GM_AUDIO_CODEC_OPUS = 2
} gm_audio_codec;

typedef enum gm_channel_layout {
    GM_CHANNEL_LAYOUT_UNKNOWN = 0,
    GM_CHANNEL_LAYOUT_STEREO = 1,
    GM_CHANNEL_LAYOUT_MONO = 2
} gm_channel_layout;

typedef enum gm_media_kind {
    GM_MEDIA_KIND_UNKNOWN = 0,
    GM_MEDIA_KIND_AUDIO = 1,
    GM_MEDIA_KIND_PATH_CHALLENGE = 2,
    GM_MEDIA_KIND_PATH_RESPONSE = 3,
    GM_MEDIA_KIND_FEEDBACK = 4
} gm_media_kind;

typedef enum gm_media_direction {
    GM_MEDIA_DIRECTION_UNKNOWN = 0,
    GM_MEDIA_DIRECTION_WIN_TO_APPLE = 1,
    GM_MEDIA_DIRECTION_APPLE_TO_WIN = 2
} gm_media_direction;

typedef enum gm_replay_result {
    GM_REPLAY_ACCEPTED = 1,
    GM_REPLAY_DUPLICATE = 2,
    GM_REPLAY_TOO_OLD = 3
} gm_replay_result;

typedef enum gm_epoch_acceptance {
    GM_EPOCH_REJECTED = 0,
    GM_EPOCH_CURRENT = 1,
    GM_EPOCH_PREVIOUS_GRACE = 2
} gm_epoch_acceptance;

typedef enum gm_control_session_role {
    GM_CONTROL_SESSION_ROLE_APPLE_OUTPUT_SERVER = 1
} gm_control_session_role;

typedef enum gm_control_session_state {
    GM_CONTROL_SESSION_STATE_CLOSED = 0,
    GM_CONTROL_SESSION_STATE_TLS_READY = 1,
    GM_CONTROL_SESSION_STATE_HELLO = 2,
    GM_CONTROL_SESSION_STATE_BOUND = 3,
    GM_CONTROL_SESSION_STATE_STREAM_OPEN = 4,
    GM_CONTROL_SESSION_STATE_STREAMING = 5
} gm_control_session_state;

typedef enum gm_control_action_kind {
    GM_CONTROL_ACTION_NONE = 0,
    GM_CONTROL_ACTION_SEND_SESSION_HELLO_RESULT = 1,
    GM_CONTROL_ACTION_SEND_TRANSPORT_BIND_RESULT = 2,
    GM_CONTROL_ACTION_SEND_STREAM_OPEN_RESULT = 3,
    GM_CONTROL_ACTION_SEND_STREAM_START_RESULT = 4,
    GM_CONTROL_ACTION_SEND_STREAM_STOP_RESULT = 5,
    GM_CONTROL_ACTION_SEND_STREAM_CLOSE_RESULT = 6,
    GM_CONTROL_ACTION_SEND_STREAM_REKEY_RESULT = 7,
    GM_CONTROL_ACTION_SEND_STATUS_RESULT = 8,
    GM_CONTROL_ACTION_SEND_PING_RESULT = 9,
    GM_CONTROL_ACTION_SEND_SESSION_CLOSE_RESULT = 10,
    GM_CONTROL_ACTION_SEND_CAMERA_KEYFRAME_RESULT = 11,
    GM_CONTROL_ACTION_PATH_VALIDATED = 20,
    GM_CONTROL_ACTION_SEND_ERROR_RESULT = 100,
    GM_CONTROL_ACTION_SEND_ERROR_CLOSE = 101
} gm_control_action_kind;

typedef enum gm_trust_permission {
    GM_TRUST_PERMISSION_CONNECT = 1u,
    GM_TRUST_PERMISSION_VIEW_STATUS = 2u,
    GM_TRUST_PERMISSION_RECEIVE_SYSTEM_AUDIO = 4u,
    GM_TRUST_PERMISSION_PROVIDE_MICROPHONE = 8u,
    GM_TRUST_PERMISSION_PROVIDE_CAMERA = 16u,
    GM_TRUST_PERMISSION_CONTROL_INPUT = 32u, /* The peer may move the pointer and type here. */
    GM_TRUST_PERMISSION_SHARE_CLIPBOARD = 64u /* This computer may exchange its clipboard with the peer. */
} gm_trust_permission;

typedef struct gm_bytes {
    const uint8_t *data;
    size_t size;
} gm_bytes;

typedef struct gm_mut_bytes {
    uint8_t *data;
    size_t size;
} gm_mut_bytes;

typedef struct gm_core_version {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t protocol_major;
    const char *spec_revision;
} gm_core_version;

typedef struct gm_control_frame_info {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t payload_length;
    size_t frame_size;
    uint8_t complete;
    uint8_t reserved[3];
} gm_control_frame_info;

typedef struct gm_audio_profile {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t codec;
    uint32_t sample_rate_hz;
    uint16_t channels;
    uint16_t frames_per_packet;
    uint32_t channel_layout;
    uint32_t packet_interval_us;
    uint32_t payload_bytes;
} gm_audio_profile;

typedef enum gm_video_codec {
    GM_VIDEO_CODEC_UNKNOWN = 0,
    GM_VIDEO_CODEC_H264 = 1
} gm_video_codec;

/* All zero in anything that does not concern the camera. */
typedef struct gm_video_profile {
    uint32_t codec;
    uint32_t width;
    uint32_t height;
    uint32_t frames_per_second;
} gm_video_profile;

/* The first message on a video connection, sent by Windows. */
typedef struct gm_video_attach {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t stream_id;
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint8_t token[GM_VIDEO_TOKEN_BYTES];
} gm_video_attach;

/* Precedes every frame on a video connection, sent by the Apple side. */
typedef struct gm_video_frame_header {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t flags; /* GM_VIDEO_FRAME_KEYFRAME or 0. */
    uint32_t payload_length;
    uint64_t capture_time_us;
} gm_video_frame_header;

typedef struct gm_control_message_info {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind;
    uint32_t id;
    uint32_t mutating;
    uint32_t udp_port;
    uint32_t stream_id;
    uint32_t key_epoch;
    uint32_t playout_target_ms;
    uint8_t has_reason;
    uint8_t versions_count;
    uint8_t versions[8];
    uint8_t reserved[2];
    gm_audio_profile profile;
    char type[GM_CONTROL_TYPE_MAX_BYTES + 1u];
    char role[GM_CONTROL_ROLE_MAX_BYTES + 1u];
    char client_name[GM_CONTROL_CLIENT_NAME_MAX_BYTES + 1u];
    char server_id[GM_CONTROL_UUID_BYTES + 1u];
    char boot_id[GM_CONTROL_UUID_BYTES + 1u];
    char session_id[GM_CONTROL_SESSION_ID_HEX_BYTES + 1u];
    char token[GM_CONTROL_TOKEN_MAX_BYTES + 1u];
    char reason[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char path_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char output_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char session_stream_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char transport_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char first_media_timestamp[GM_CONTROL_DECIMAL_U64_MAX_BYTES + 1u];
    char monotonic_ns[GM_CONTROL_DECIMAL_U64_MAX_BYTES + 1u];
    uint32_t direction; /* gm_media_direction, if a stream.open or stream.start request names one. */
    uint8_t microphone; /* Offered in a hello request, or supported in its result. */
    uint8_t reserved_microphone[3];
    char error_code[GM_CONTROL_REASON_MAX_BYTES + 1u]; /* Of an error response. */
    uint8_t camera; /* Offered in a hello request, or supported in its result. */
    uint8_t reserved_camera[3];
    gm_video_profile video_profile; /* Set in a camera stream.open request or its result. */
    char attach_token[GM_VIDEO_TOKEN_HEX_BYTES + 1u]; /* A secret from a camera or input start result. Never log it. */
    uint8_t input; /* Offered in a hello request, or supported in its result. */
    uint8_t input_stream; /* An open for the input stream, or a start for it or the clipboard's: only the ID tells. */
    uint8_t clipboard; /* Offered in a hello request, or supported in its result. */
    uint8_t clipboard_stream; /* An open for the clipboard stream. */
} gm_control_message_info;

typedef struct gm_media_header {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind;
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint32_t stream_id;
    uint32_t direction;
    uint32_t key_epoch;
    uint64_t sequence;
    uint64_t media_timestamp;
    uint32_t payload_length;
} gm_media_header;

typedef struct gm_replay_window {
    size_t struct_size;
    uint32_t abi_version;
    uint8_t initialized;
    uint8_t reserved[3];
    uint64_t highest_sequence;
    uint64_t bitmap[16];
} gm_replay_window;

typedef struct gm_epoch_window {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t current_epoch;
    uint32_t previous_epoch;
    uint64_t previous_epoch_expires_ns;
    uint8_t has_previous_epoch;
    uint8_t reserved[7];
} gm_epoch_window;

typedef struct gm_control_session_config {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t role;
    uint32_t apple_udp_port;
    uint32_t stream_id;
    uint32_t key_epoch;
    uint32_t max_audio_subscribers;
    uint32_t playout_target_ms_min;
    uint32_t playout_target_ms_max;
    uint8_t output_available;
    uint8_t reserved[3];
    char server_id[GM_CONTROL_UUID_BYTES + 1u];
    char boot_id[GM_CONTROL_UUID_BYTES + 1u];
    char session_id[GM_CONTROL_SESSION_ID_HEX_BYTES + 1u];
    uint8_t microphone_supported;
    uint8_t reserved_microphone[3];
    uint8_t camera_supported;
    uint8_t reserved_camera[3];
    uint8_t input_supported;
    uint8_t clipboard_supported;
    uint8_t reserved_input[2];
} gm_control_session_config;

/* The input or the clipboard stream. Each runs in both directions on its own TLS connection.
 * Each computer checks its own permission when the other one asks for something, so none is
 * needed to open it. Zero stream_id means closed. */
typedef struct gm_control_input {
    uint32_t stream_id;
    uint32_t last_closed_stream_id;
    uint8_t supported;
    uint8_t offered;
    uint8_t started;
    uint8_t reserved;
} gm_control_input;

/* The microphone stream, which is independent of the speaker stream. Zero stream_id means
 * closed. */
typedef struct gm_control_microphone {
    uint32_t stream_id;
    uint32_t key_epoch;
    uint32_t last_rekey_epoch;
    uint32_t last_closed_stream_id;
    uint8_t supported;
    uint8_t offered;
    uint8_t permitted;
    uint8_t path_validated;
    uint8_t started;
    uint8_t reserved[3];
    gm_audio_profile profile;
} gm_control_microphone;

/* The camera stream, which is independent of both audio streams. It has no UDP path and no
 * media keys, because it uses its own TLS connection. Zero stream_id means closed. */
typedef struct gm_control_camera {
    uint32_t stream_id;
    uint32_t last_closed_stream_id;
    uint8_t supported;
    uint8_t offered;
    uint8_t permitted;
    uint8_t started;
    gm_video_profile profile;
} gm_control_camera;

typedef struct gm_control_session {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t role;
    uint32_t state;
    uint32_t last_request_id;
    uint32_t windows_udp_port;
    uint32_t apple_udp_port;
    uint32_t stream_id;
    uint32_t next_stream_id;
    uint32_t key_epoch;
    uint32_t initial_key_epoch;
    uint32_t last_rekey_epoch;
    uint32_t last_closed_stream_id;
    uint32_t playout_target_ms;
    uint64_t last_update_ns;
    uint64_t valid_requests;
    uint64_t rejected_requests;
    uint64_t actions_emitted;
    uint64_t state_conflicts;
    uint64_t protocol_errors;
    uint64_t streams_started;
    uint64_t streams_stopped;
    uint64_t streams_closed;
    uint64_t rekeys_committed;
    uint8_t path_validated;
    uint8_t output_available;
    uint8_t reserved[6];
    gm_audio_profile profile;
    char server_id[GM_CONTROL_UUID_BYTES + 1u];
    char boot_id[GM_CONTROL_UUID_BYTES + 1u];
    char session_id[GM_CONTROL_SESSION_ID_HEX_BYTES + 1u];
    char first_media_timestamp[GM_CONTROL_DECIMAL_U64_MAX_BYTES + 1u];
    gm_control_microphone microphone;
    gm_control_camera camera;
    gm_control_input input;
    gm_control_input clipboard;
} gm_control_session;

typedef struct gm_control_action {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind;
    uint32_t response_id;
    uint32_t status;
    uint32_t session_state;
    uint32_t udp_port;
    uint32_t stream_id;
    uint32_t key_epoch;
    uint32_t playout_target_ms;
    uint32_t packet_interval_us;
    uint8_t terminal;
    uint8_t reserved[3];
    gm_audio_profile profile;
    char server_id[GM_CONTROL_UUID_BYTES + 1u];
    char boot_id[GM_CONTROL_UUID_BYTES + 1u];
    char session_id[GM_CONTROL_SESSION_ID_HEX_BYTES + 1u];
    char token[GM_CONTROL_TOKEN_MAX_BYTES + 1u];
    char state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char path_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char output_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char session_stream_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char transport_state[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char first_media_timestamp[GM_CONTROL_DECIMAL_U64_MAX_BYTES + 1u];
    char monotonic_ns[GM_CONTROL_DECIMAL_U64_MAX_BYTES + 1u];
    uint32_t direction; /* gm_media_direction of the stream this concerns, or unknown. */
    uint8_t microphone; /* The capability to return in a hello result. */
    uint8_t reserved_microphone[3];
    uint8_t camera; /* The capability to return in a hello result. */
    uint8_t reserved_camera[3];
    gm_video_profile video_profile; /* A known codec means that this concerns the camera stream. */
    uint8_t input_offered; /* Return an input capability in a hello result only if this is 1. */
    uint8_t input; /* That capability. */
    uint8_t input_stream; /* This concerns the input stream. */
    uint8_t clipboard_offered; /* These three are the same for the clipboard. */
    uint8_t clipboard;
    uint8_t clipboard_stream;
    uint8_t reserved_clipboard[2];
} gm_control_action;

typedef struct gm_control_metrics {
    size_t struct_size;
    uint32_t abi_version;
    uint64_t valid_requests;
    uint64_t rejected_requests;
    uint64_t actions_emitted;
    uint64_t state_conflicts;
    uint64_t protocol_errors;
    uint64_t streams_started;
    uint64_t streams_stopped;
    uint64_t streams_closed;
    uint64_t rekeys_committed;
} gm_control_metrics;

typedef struct gm_audio_timing_plan {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t packet_interval_us;
    uint32_t frames_per_packet;
    uint32_t playout_target_ms;
    uint32_t playout_target_frames;
    uint32_t jitter_capacity_packets;
    uint32_t jitter_capacity_bytes;
    uint32_t lookbehind_frames;
    uint32_t lookahead_frames;
    uint32_t bridge_capacity_frames;
    uint32_t bridge_freshness_frames;
    uint32_t send_capacity_frames;
    uint32_t send_freshness_frames;
} gm_audio_timing_plan;

typedef struct gm_crypto_exporter_context_input {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t stream_id;
    uint32_t direction;
    uint32_t key_epoch;
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint8_t sender_spki_digest[GM_SPKI_DIGEST_BYTES];
    uint8_t receiver_spki_digest[GM_SPKI_DIGEST_BYTES];
} gm_crypto_exporter_context_input;

typedef struct gm_directional_keys {
    size_t struct_size;
    uint32_t abi_version;
    uint8_t media_key[GM_CRYPTO_KEY_BYTES];
    uint8_t path_key[GM_CRYPTO_KEY_BYTES];
} gm_directional_keys;

typedef struct gm_trust_record {
    size_t struct_size;
    uint32_t abi_version;
    uint8_t peer_spki_digest[GM_SPKI_DIGEST_BYTES];
    uint32_t permissions;
    uint8_t revoked;
    uint8_t reserved[3];
} gm_trust_record;

typedef struct gm_tls_peer_policy_observation {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t tls_version;
    uint32_t peer_certificate_count;
    uint32_t leaf_der_size;
    char alpn[GM_TLS_ALPN_MAX_BYTES + 1u];
    uint8_t leaf_self_signed;
    uint8_t public_key_ed25519;
    uint8_t signature_ed25519;
    uint8_t basic_constraints_ca;
    uint8_t key_usage_digital_signature;
    uint8_t eku_client_auth;
    uint8_t eku_server_auth;
    uint8_t unknown_critical_extension;
    uint8_t within_validity;
    uint8_t local_clock_trusted;
    uint8_t system_trust_used;
    uint8_t public_ca_path_used;
    uint8_t psk_or_ticket_used;
    uint8_t early_data_used;
    uint8_t compression_used;
    uint8_t renegotiation_used;
    uint8_t trust_record_connect;
    uint8_t trust_record_revoked;
    uint8_t reserved[6];
} gm_tls_peer_policy_observation;

typedef enum gm_jitter_state {
    GM_JITTER_STATE_IDLE = 0,
    GM_JITTER_STATE_PRIMING = 1,
    GM_JITTER_STATE_PLAYING = 2
} gm_jitter_state;

typedef enum gm_jitter_insert_result {
    GM_JITTER_INSERT_NONE = 0,
    GM_JITTER_INSERT_ACCEPTED = 1,
    GM_JITTER_INSERT_DUPLICATE = 2,
    GM_JITTER_INSERT_LATE = 3,
    GM_JITTER_INSERT_EARLY = 4,
    /* Accepted as the first packet after a gap over 120 ms; older audio was flushed. */
    GM_JITTER_INSERT_DISCONTINUITY = 5
} gm_jitter_insert_result;

typedef enum gm_jitter_pull_kind {
    /* Idle or still priming; no samples were written. */
    GM_JITTER_PULL_NONE = 0,
    GM_JITTER_PULL_AUDIO = 1,
    GM_JITTER_PULL_CONCEALED = 2,
    /* 120 ms was concealed in a row. Priming restarted; no samples were written. */
    GM_JITTER_PULL_REPRIMING = 3,
    /* The target was not reached in 500 ms. Priming restarted; no samples were
     * written. Report output loss. */
    GM_JITTER_PULL_PRIME_TIMEOUT = 4
} gm_jitter_pull_kind;

typedef struct gm_jitter_metrics {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t state;
    uint32_t target_frames;
    uint32_t buffered_frames;
    uint64_t accepted_packets;
    uint64_t duplicate_packets;
    uint64_t late_packets;
    uint64_t early_packets;
    uint64_t played_packets;
    uint64_t concealed_packets;
    uint64_t reprimes;
    uint64_t prime_timeouts;
} gm_jitter_metrics;

typedef struct gm_jitter_pull_info {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind;
    uint32_t frames;
    uint32_t reserved;
    uint64_t media_timestamp;
} gm_jitter_pull_info;

/* PCM playout buffer ordered by sender timestamp. The caller owns this state and
 * its sample storage, and must serialize calls. No call allocates or blocks.
 * Treat the fields as private. */
typedef struct gm_jitter_buffer {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t state;
    uint32_t frames_per_packet;
    uint32_t capacity_packets;
    uint32_t target_frames;
    uint32_t lookbehind_frames;
    uint32_t lookahead_frames;
    uint32_t head;
    uint32_t concealed_run_frames;
    uint8_t has_timeline;
    uint8_t last_block_valid;
    uint8_t reserved[2];
    uint64_t expected_timestamp;
    uint64_t end_timestamp;
    uint64_t prime_started_ns;
    int16_t *samples;
    gm_jitter_metrics stats;
    uint8_t occupied[GM_JITTER_MAX_PACKETS];
    int16_t last_block[GM_JITTER_BLOCK_SAMPLES];
} gm_jitter_buffer;

GM_API const char *gm_status_string(gm_status status);
GM_API gm_status gm_get_version(gm_core_version *out_version);
GM_API gm_status gm_control_validate_json_text(gm_bytes json_text);
GM_API gm_status gm_control_parse_message(gm_bytes json_text, gm_control_message_info *out_info);
GM_API gm_status gm_control_encode_frame(gm_bytes json_text, gm_mut_bytes output, size_t *written);
GM_API gm_status gm_control_peek_frame(gm_bytes input, gm_control_frame_info *out_info);
GM_API gm_status gm_audio_profile_validate(const gm_audio_profile *profile);
GM_API gm_status gm_media_encode_header(const gm_media_header *header, gm_mut_bytes output, size_t *written);
GM_API gm_status gm_media_decode_header(gm_bytes datagram, gm_media_header *out_header);
GM_API gm_status gm_media_build_nonce(uint32_t key_epoch, uint64_t sequence, gm_mut_bytes output);
GM_API gm_status gm_replay_window_init(gm_replay_window *window);
GM_API gm_status gm_replay_window_accept(gm_replay_window *window, uint64_t sequence, uint32_t *out_result);
GM_API gm_status gm_epoch_window_init(gm_epoch_window *window, uint32_t initial_epoch);
GM_API gm_status gm_epoch_window_begin_rekey(gm_epoch_window *window, uint32_t new_epoch, uint64_t now_ns);
GM_API gm_status gm_epoch_window_accept(const gm_epoch_window *window, uint32_t key_epoch, uint64_t now_ns, uint32_t *out_acceptance);
GM_API gm_status gm_control_session_init(const gm_control_session_config *config, gm_control_session *session);
GM_API gm_status gm_control_session_ingest(gm_control_session *session, gm_bytes json_text, uint64_t now_ns, gm_control_action *out_action);
GM_API gm_status gm_control_session_mark_path_validated(gm_control_session *session, uint32_t stream_id, uint32_t key_epoch, gm_control_action *out_action);
/* Applies the local owner's provide_microphone permission, which starts denied. Denying it
 * stops the microphone stream; the host must stop capturing at once. */
GM_API gm_status gm_control_session_set_microphone_permitted(gm_control_session *session, uint8_t permitted);
/* The same for provide_camera. The host must also close the video connection. */
GM_API gm_status gm_control_session_set_camera_permitted(gm_control_session *session, uint8_t permitted);
GM_API gm_status gm_control_session_get_metrics(const gm_control_session *session, gm_control_metrics *out_metrics);
GM_API gm_status gm_audio_calculate_timing_plan(const gm_audio_profile *profile, uint32_t playout_target_ms, gm_audio_timing_plan *out_plan);
GM_API const char *gm_tls_exporter_label(void);
GM_API gm_status gm_identity_encode_peer_id(gm_bytes spki_digest, gm_mut_bytes output, size_t *written);
GM_API gm_status gm_trust_record_authorizes(const gm_trust_record *record, uint32_t permission, uint8_t *out_authorized);
GM_API gm_status gm_tls_peer_policy_validate(const gm_tls_peer_policy_observation *observation);
/* The first message on a clipboard connection, sent by the client. */
typedef struct gm_clipboard_attach {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t stream_id;
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint8_t token[GM_CLIPBOARD_TOKEN_BYTES]; /* A secret. Never log it. */
} gm_clipboard_attach;

typedef enum gm_clipboard_type {
    GM_CLIPBOARD_OFFER = 1,   /* seen; the payload has one byte per format */
    GM_CLIPBOARD_REQUEST = 2, /* flags: GM_CLIPBOARD_ONLY_IF_SMALL, for text */
    GM_CLIPBOARD_DATA = 3,    /* flags: GM_CLIPBOARD_LAST; the payload is part of the contents */
    GM_CLIPBOARD_REFUSE = 4,  /* reason */
    GM_CLIPBOARD_CANCEL = 5
} gm_clipboard_type;

typedef enum gm_clipboard_flag {
    GM_CLIPBOARD_LAST = 1,         /* The last part of the contents. */
    GM_CLIPBOARD_ONLY_IF_SMALL = 2 /* Up to GM_CLIPBOARD_SMALL_TEXT_BYTES. */
} gm_clipboard_flag;

typedef enum gm_clipboard_format {
    GM_CLIPBOARD_TEXT = 1,
    GM_CLIPBOARD_PNG = 2
} gm_clipboard_format;

typedef enum gm_clipboard_refusal {
    GM_CLIPBOARD_REFUSED_CHANGED = 1,
    GM_CLIPBOARD_REFUSED_PERMISSION = 2,
    GM_CLIPBOARD_REFUSED_TOO_BIG = 3,
    GM_CLIPBOARD_REFUSED_UNAVAILABLE = 4,
    GM_CLIPBOARD_REFUSED_NOT_SMALL = 5
} gm_clipboard_refusal;

/* Starts every message. Fields that a type does not use are 0. */
typedef struct gm_clipboard_header {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t type;   /* gm_clipboard_type */
    uint32_t format; /* gm_clipboard_format, but 0 in an offer */
    uint32_t flags;  /* gm_clipboard_flag */
    uint32_t reason; /* gm_clipboard_refusal */
    uint32_t change; /* The offer that this is about. */
    uint32_t seen;   /* The highest offer received from the other computer, used or not, or 0. */
    uint32_t length; /* Of the payload, which follows. */
} gm_clipboard_header;

/* The first message on an input connection, sent by the client. */
typedef struct gm_input_attach {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t stream_id;
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint8_t token[GM_INPUT_TOKEN_BYTES]; /* A secret. Never log it. */
} gm_input_attach;

typedef enum gm_input_kind {
    GM_INPUT_ENTER = 1,      /* state: gm_input_edge and code: position, both of the target's monitor; monitor */
    GM_INPUT_ACCEPT = 2,
    GM_INPUT_REFUSE = 3,     /* state: gm_input_refusal */
    GM_INPUT_MOVE = 4,       /* total_x, total_y */
    GM_INPUT_BUTTON = 5,     /* state: 1 down, 0 up; code: 1 left, 2 right, 3 middle, 4 back, 5 forward; totals */
    GM_INPUT_WHEEL = 6,      /* state: gm_input_scroll; wheel_vertical, wheel_horizontal; totals */
    GM_INPUT_KEY = 7,        /* state: 1 down, 0 up; code: usage; usage_page */
    GM_INPUT_LEAVE = 8,      /* state: gm_input_leave_reason; for an edge also monitor, edge and code: position */
    GM_INPUT_ALIVE = 9,      /* time_us: the sender's monotonic clock */
    GM_INPUT_ALIVE_REPLY = 10, /* time_us: copied from the message it answers */
    GM_INPUT_MONITOR = 11,   /* These three are gm_desk_message. The first byte tells which it is. */
    GM_INPUT_EXIT = 12,
    GM_INPUT_PLACE = 13
} gm_input_kind;

typedef enum gm_input_edge {
    GM_INPUT_EDGE_LEFT = 1,
    GM_INPUT_EDGE_RIGHT = 2,
    GM_INPUT_EDGE_TOP = 3,
    GM_INPUT_EDGE_BOTTOM = 4
} gm_input_edge;

typedef enum gm_input_refusal {
    GM_INPUT_REFUSED_PERMISSION = 1,
    GM_INPUT_REFUSED_LOCKED = 2,
    GM_INPUT_REFUSED_BUSY = 3,
    GM_INPUT_REFUSED_UNAVAILABLE = 4
} gm_input_refusal;

typedef enum gm_input_leave_reason {
    GM_INPUT_LEAVE_EDGE = 1,
    GM_INPUT_LEAVE_SHORTCUT = 2,
    GM_INPUT_LEAVE_LOCAL_INPUT = 3,
    GM_INPUT_LEAVE_PERMISSION = 4,
    GM_INPUT_LEAVE_LOCKED = 5,
    GM_INPUT_LEAVE_TOO_LATE = 6,
    GM_INPUT_LEAVE_ENDING = 7
} gm_input_leave_reason;

/* The state of a wheel message. */
typedef enum gm_input_scroll {
    GM_INPUT_SCROLL_NOTCHES = 0, /* A wheel: 120 is one notch, as far as the target's user has set. */
    GM_INPUT_SCROLL_FINE = 1     /* A trackpad: 120 is 3 lines, whatever the target's setting. */
} gm_input_scroll;

/* Every field that a kind does not use is 0. Never log a key message. */
typedef struct gm_input_message {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind; /* gm_input_kind */
    uint32_t control; /* Which period of control this belongs to; nonzero. */
    uint32_t sequence; /* Rises by 1 with each message in one direction, from 1. */
    uint32_t state;
    uint32_t code;
    uint32_t usage_page; /* 0x07 keyboard or 0x0C media keys, only for a key. */
    int32_t total_x; /* Mouse counts since accept, rightward. */
    int32_t total_y; /* Mouse counts since accept, downward. */
    int32_t wheel_vertical; /* Away from the user; gm_input_scroll says how far. */
    int32_t wheel_horizontal; /* Rightward. */
    uint64_t time_us;
    uint32_t monitor; /* The target's, for enter and for leaving through an edge. */
    uint32_t edge; /* gm_input_edge, only for leaving through one. */
} gm_input_message;

/* One monitor, in its computer's pointer coordinates and in real pixels. */
typedef struct gm_monitor {
    uint32_t id; /* Nonzero, and the same after a restart. */
    uint32_t main; /* 1 for the main one, or 0. */
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_width;
    uint32_t pixel_height;
} gm_monitor;

/* How two computers stand. other_monitor touches that edge of monitor. */
typedef struct gm_desk_place {
    uint32_t revision; /* The higher one counts. 0 was never set by a user. */
    uint32_t edge; /* gm_input_edge */
    uint32_t monitor;
    uint32_t other_monitor;
    int32_t offset; /* From the edge's top or left end to other_monitor's, in real pixels. */
} gm_desk_place;

/* A part of an edge of the target's monitor through which control goes home. Edges have
 * positions 0 to 65535 from the top or left, and first and last both belong to it. */
typedef struct gm_desk_exit {
    uint32_t edge; /* gm_input_edge */
    uint32_t monitor;
    uint32_t first;
    uint32_t last;
} gm_desk_exit;

/* Only the member of its kind is used. */
typedef struct gm_desk_message {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t kind; /* GM_INPUT_MONITOR, GM_INPUT_EXIT or GM_INPUT_PLACE */
    uint32_t sequence; /* Counted together with gm_input_message. */
    uint32_t number; /* In this list, from 1. An empty list of exits is one message with 0 of 0. */
    uint32_t count;
    gm_monitor monitor;
    gm_desk_exit exit;
    gm_desk_place place; /* From the sender's side. All 0 if not placed. */
} gm_desk_message;

typedef struct gm_desk_rect { /* In real pixels. */
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
} gm_desk_rect;

/* A part of an edge, and the part of the other computer's edge to which it leads. */
typedef struct gm_desk_crossing {
    uint32_t monitor;
    uint32_t edge; /* gm_input_edge */
    uint32_t first;
    uint32_t last;
    uint32_t to_monitor;
    uint32_t to_edge;
    uint32_t to_first;
    uint32_t to_last;
} gm_desk_crossing;

typedef struct gm_desk_arrival {
    uint32_t monitor; /* 0 if nothing lies beyond. */
    uint32_t edge;
    uint32_t position;
} gm_desk_arrival;

typedef enum gm_group_role {
    GM_GROUP_MEMBER = 0,
    GM_GROUP_HUB = 1,   /* Exactly one. It signed this configuration. */
    GM_GROUP_BACKUP = 2 /* At most one. It may take over. */
} gm_group_role;

typedef enum gm_group_kind {
    GM_GROUP_SOUND = 1,
    GM_GROUP_MICROPHONE = 2,
    GM_GROUP_CAMERA = 3,
    GM_GROUP_INPUT = 4,     /* from may control to. No device IDs. */
    GM_GROUP_CLIPBOARD = 5, /* from takes part in the shared clipboard. to is GM_GROUP_NOBODY. */
    GM_GROUP_SCREEN = 6     /* to_device may be 0: the settings there choose the monitor. */
} gm_group_kind;

typedef struct gm_group_member {
    uint8_t public_key[GM_GROUP_KEY_BYTES]; /* Raw Ed25519. This is the member's identity. */
    uint32_t role; /* gm_group_role */
    char label[GM_GROUP_LABEL_BYTES + 1u]; /* UTF-8 without control characters; not empty. */
} gm_group_member;

/* from and to are positions in the member list. */
typedef struct gm_group_route {
    uint32_t kind; /* gm_group_kind */
    uint32_t from; /* Provides the device. */
    uint32_t to; /* Uses it. */
    uint64_t from_device;
    uint64_t to_device;
} gm_group_route;

/* other's monitor touches that edge of member's monitor. Following these never leads in a
 * circle, so all the computers that hang together have one position each. */
typedef struct gm_group_place {
    uint32_t member;
    uint32_t other;
    uint32_t edge; /* gm_input_edge */
    uint32_t monitor;
    uint32_t other_monitor;
    int32_t offset; /* As in gm_desk_place. */
} gm_group_place;

/* The caller owns the three lists. For decoding, the counts are first their capacities. */
typedef struct gm_group_config {
    size_t struct_size;
    uint32_t abi_version;
    uint8_t group_id[GM_GROUP_ID_BYTES];
    uint32_t term; /* From 1. Rises when a backup takes over. */
    uint32_t revision; /* From 1. Rises with every other change. */
    gm_group_member *members;
    size_t member_count;
    gm_group_route *routes;
    size_t route_count;
    gm_group_place *places;
    size_t place_count;
} gm_group_config;

/* Control messages between members, docs/14. */
#define GM_MEMBER_PROTOCOL 2u
#define GM_MEMBER_MESSAGE_MAX_BYTES 8192u
#define GM_MEMBER_BLOCK_BYTES 3072u
#define GM_MEMBER_MAX_DEVICES 8u
#define GM_MEMBER_DEVICE_LABEL_BYTES 64u
#define GM_MEMBER_ERROR_TEXT_BYTES 256u
#define GM_MEMBER_GROUP_MAX_BYTES 55316u

typedef enum gm_member_form {
    GM_MEMBER_REQUEST = 1,
    GM_MEMBER_RESULT = 2,
    GM_MEMBER_ERROR = 3,
    GM_MEMBER_EVENT = 4
} gm_member_form;

typedef enum gm_member_kind {
    GM_MEMBER_SESSION_HELLO = 1,
    GM_MEMBER_TRANSPORT_BIND = 2,
    GM_MEMBER_GROUP_READ = 3,
    GM_MEMBER_DEVICE_LIST = 4,
    GM_MEMBER_STREAM_OPEN = 5,
    GM_MEMBER_STREAM_START = 6,
    GM_MEMBER_STREAM_STOP = 7,
    GM_MEMBER_STREAM_CLOSE = 8,
    GM_MEMBER_STREAM_REKEY = 9,
    GM_MEMBER_CAMERA_KEYFRAME = 10,
    GM_MEMBER_PING = 11,
    GM_MEMBER_SESSION_CLOSE = 12,
    GM_MEMBER_EVENT_GROUP_CHANGED = 20,
    GM_MEMBER_EVENT_DEVICE_CHANGED = 21,
    GM_MEMBER_EVENT_STREAM_STOPPED = 22
} gm_member_kind;

typedef enum gm_member_part {
    GM_MEMBER_PROVIDES = 1,
    GM_MEMBER_USES = 2
} gm_member_part;

typedef enum gm_member_device_state {
    GM_MEMBER_DEVICE_READY = 1,
    GM_MEMBER_DEVICE_MISSING = 2,
    GM_MEMBER_DEVICE_NOT_PERMITTED = 3, /* By the operating system there. */
    GM_MEMBER_DEVICE_STOPPED = 4        /* By the user of that computer, who alone can undo it. */
} gm_member_device_state;

typedef struct gm_member_group {
    uint8_t id[GM_GROUP_ID_BYTES];
    uint32_t term;
    uint32_t revision;
    uint8_t sha256[32];
} gm_member_group;

typedef struct gm_member_device {
    uint64_t id;
    uint32_t kind; /* gm_group_kind: sound, microphone, camera or screen. */
    uint32_t part; /* gm_member_part */
    uint32_t state; /* gm_member_device_state */
    uint32_t reserved;
    char label[GM_MEMBER_DEVICE_LABEL_BYTES + 1u];
} gm_member_device;

/* Which fields count depends on the form and the kind. Decoding sets all others to 0, and
 * encoding refuses a message that lacks something, but does not look at the others. */
typedef struct gm_member_message {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t form;
    uint32_t kind; /* Of a result, the request that it answers. 0 in an error. */
    uint32_t id;   /* 0 in an event. */
    uint32_t udp_port;
    uint32_t stream_id;
    uint32_t stream_kind; /* gm_group_kind */
    uint32_t key_epoch;
    uint32_t playout_target_ms;
    uint32_t offset;
    uint32_t size; /* Of the whole configuration. */
    uint32_t block_size;
    uint32_t device_count;
    uint32_t input_state;     /* With a list of devices: being controlled, */
    uint32_t clipboard_state; /* and the shared clipboard. Both gm_member_device_state. */
    uint8_t has_group;
    uint8_t has_token;     /* A secret in attach_token. Never log it. */
    uint8_t has_timestamp; /* In first_media_timestamp. */
    uint8_t more;
    uint8_t retryable;
    uint8_t reserved[3];
    uint64_t from_device;
    uint64_t to_device;
    uint64_t after;
    uint64_t first_media_timestamp;
    uint64_t monotonic_ns;
    gm_member_group group;
    uint8_t boot_id[16];
    uint8_t session_id[GM_SESSION_ID_BYTES];
    uint8_t attach_token[GM_VIDEO_TOKEN_BYTES];
    uint8_t signature[GM_GROUP_SIGNATURE_BYTES];
    uint8_t block[GM_MEMBER_BLOCK_BYTES];
    gm_audio_profile audio;
    gm_video_profile video;
    gm_member_device devices[GM_MEMBER_MAX_DEVICES];
    char name[GM_GROUP_LABEL_BYTES + 1u];          /* With a list of devices: the computer's own name. */
    char token[GM_CONTROL_TOKEN_MAX_BYTES + 1u];   /* Of a ping. */
    char reason[GM_CONTROL_REASON_MAX_BYTES + 1u]; /* Empty if there is none. */
    char error_code[GM_CONTROL_REASON_MAX_BYTES + 1u];
    char error_text[GM_MEMBER_ERROR_TEXT_BYTES + 1u];
} gm_member_message;

/* What an app knows of one member, in the order of the configuration's member list. The app
 * itself is always reached and listed. The last list of a computer that is away may stay. */
typedef struct gm_route_member {
    uint32_t reached; /* 1 while a session with it is in step. */
    uint32_t listed;  /* 1 if the rest is known. */
    uint32_t input_state;
    uint32_t clipboard_state;
    const gm_member_device *devices;
    size_t device_count;
} gm_route_member;

/* In the order in which they count, if the two ends of a route differ. */
typedef enum gm_route_condition {
    GM_ROUTE_READY = 1, /* Nothing is in the way. Whether it runs, only its stream can tell. */
    GM_ROUTE_STOPPED = 2,
    GM_ROUTE_NOT_PERMITTED = 3,
    GM_ROUTE_MISSING = 4,
    GM_ROUTE_UNKNOWN = 5, /* Until the devices there have been read. */
    GM_ROUTE_AWAY = 6
} gm_route_condition;

/* One end of a line. For input, the part says who controls. A clipboard has no part. */
typedef struct gm_route_port {
    uint32_t member;
    uint32_t kind; /* gm_group_kind */
    uint32_t part; /* gm_member_part */
    uint64_t device; /* 0 for input and the clipboard. */
} gm_route_port;

typedef enum gm_route_verdict {
    GM_ROUTE_FITS = 1,
    GM_ROUTE_REPLACES = 2, /* It fits, and takes the place of the route in remove. */
    GM_ROUTE_EXISTS = 3,
    GM_ROUTE_OTHER_KIND = 4,
    GM_ROUTE_SAME_SIDE = 5, /* Both provide, or both use. */
    GM_ROUTE_SAME_COMPUTER = 6,
    GM_ROUTE_FULL = 7
} gm_route_verdict;

typedef struct gm_route_edit {
    uint32_t verdict; /* gm_route_verdict */
    uint32_t add_count; /* 0 unless it fits. */
    gm_group_route add[2]; /* Two only if neither computer shared its clipboard before. */
    gm_group_route remove;
} gm_route_edit;

/* The rules of a session between two members, docs/14. Both ends keep one of these for each
 * connection, and ask it before they send and after they receive. It holds no secrets and
 * allocates nothing. Calls for one session must not overlap. */
#define GM_SESSION_MAX_STREAMS 32u
#define GM_SESSION_MAX_WAITING 4u

typedef enum gm_session_phase {
    GM_SESSION_HELLO = 0,
    GM_SESSION_BIND = 1,
    GM_SESSION_READY = 2,
    GM_SESSION_CLOSED = 3
} gm_session_phase;

typedef enum gm_session_outcome {
    GM_SESSION_ACT = 1,    /* Do what it says, and answer it if it is a request. */
    GM_SESSION_REFUSE = 2, /* Send the answer that was filled in, and nothing else. */
    GM_SESSION_IGNORE = 3, /* It concerns a stream that has ended here. */
    GM_SESSION_CLOSE = 4   /* Close the connection. The problem says why. */
} gm_session_outcome;

typedef enum gm_session_problem {
    GM_SESSION_FINE = 0,
    GM_SESSION_BROKE_RULES = 1,
    GM_SESSION_TOO_MANY_REQUESTS = 2,
    GM_SESSION_NOT_A_MEMBER = 3,
    GM_SESSION_OTHER_GROUP = 4,
    GM_SESSION_TWO_VERSIONS = 5 /* The same term and revision, but not the same content. */
} gm_session_problem;

typedef struct gm_session_stream {
    uint32_t id; /* 0 if this place is free. */
    uint32_t kind; /* gm_group_kind */
    uint32_t key_epoch;
    uint8_t ours; /* This end asked for it. */
    uint8_t started;
    uint8_t reserved[2];
    uint64_t from_device;
    uint64_t to_device;
} gm_session_stream;

typedef struct gm_session_request {
    uint32_t id;
    uint32_t kind; /* gm_member_kind */
    uint32_t stream_id;
    uint32_t stream_kind;
    uint32_t key_epoch;
    uint32_t reserved;
    uint64_t from_device;
    uint64_t to_device;
} gm_session_request;

typedef struct gm_session_side {
    uint32_t last_id;
    uint32_t last_stream_id; /* Of those that this end hands out. */
    uint32_t waiting_count;
    uint32_t excesses;
    gm_session_request waiting[GM_SESSION_MAX_WAITING]; /* Asked by this end, oldest first. */
    uint64_t excess_ns;
    uint64_t limits_ns[4];
    uint8_t key[GM_GROUP_KEY_BYTES];
    gm_member_group group;
    uint8_t has_group;
    uint8_t reserved[7];
} gm_session_side;

typedef struct gm_session {
    size_t struct_size;
    uint32_t abi_version;
    uint32_t phase;   /* gm_session_phase */
    uint32_t problem; /* gm_session_problem */
    uint8_t opener;   /* This end opened the connection. */
    uint8_t reserved[3];
    gm_session_side own;
    gm_session_side peer;
    gm_session_stream streams[GM_SESSION_MAX_STREAMS];
} gm_session;

/* Collects a configuration that arrives in blocks. */
typedef struct gm_group_reader {
    size_t struct_size;
    uint32_t term;
    uint32_t revision; /* 0 until the first block, if the last of the term was asked for. */
    uint32_t size;     /* 0 until the first block. */
    uint32_t received;
    uint8_t signature[GM_GROUP_SIGNATURE_BYTES];
} gm_group_reader;

GM_API gm_status gm_crypto_build_exporter_context(const gm_crypto_exporter_context_input *input, gm_mut_bytes output, size_t *written);
/* The same for sessions between members. Direction 1 is from the opener to the acceptor. */
GM_API gm_status gm_member_exporter_context(const gm_crypto_exporter_context_input *input, gm_mut_bytes output, size_t *written);
GM_API gm_status gm_crypto_split_exporter_output(gm_bytes exporter_output, gm_directional_keys *out_keys);
/* Decoding a header cannot tell which way its stream runs, so every receiver also checks
 * it here. audio_direction is the direction in which this stream carries audio. */
GM_API gm_status gm_media_header_check_stream(const gm_media_header *header, uint32_t stream_id, uint32_t audio_direction);
/* The same between members, where sound and microphones run either way: the sender of the audio
 * also sends the challenges. stream_kind is GM_GROUP_SOUND or GM_GROUP_MICROPHONE. */
GM_API gm_status gm_member_media_check(const gm_media_header *header, uint32_t stream_id, uint32_t stream_kind, uint32_t audio_direction);
GM_API gm_status gm_media_build_aad(const gm_media_header *header, gm_mut_bytes output, size_t *written);
GM_API gm_status gm_crypto_validate_aead_inputs(gm_bytes key, gm_bytes nonce, gm_bytes aad, gm_bytes payload, gm_bytes tag);
/* The microphone's only profile. gm_audio_profile_validate covers the speaker profiles. */
GM_API gm_status gm_microphone_profile_validate(const gm_audio_profile *profile);
GM_API gm_status gm_video_profile_validate(const gm_video_profile *profile);
/* Each writes or reads exactly GM_VIDEO_ATTACH_BYTES or GM_VIDEO_FRAME_HEADER_BYTES. */
GM_API gm_status gm_video_encode_attach(const gm_video_attach *attach, gm_mut_bytes output);
GM_API gm_status gm_video_decode_attach(gm_bytes input, gm_video_attach *out_attach);
GM_API gm_status gm_video_encode_frame_header(const gm_video_frame_header *header, gm_mut_bytes output);
/* Check this before allocating the frame. keyframe_required is 1 for the first frame of a
 * connection and after decoding failed, and 0 otherwise. */
GM_API gm_status gm_video_decode_frame_header(gm_bytes input, uint8_t keyframe_required, gm_video_frame_header *out_header);
/* Each writes or reads exactly GM_CLIPBOARD_ATTACH_BYTES or GM_CLIPBOARD_HEADER_BYTES.
 * Decoding rejects unknown values, unused fields that are not 0, and lengths over the limit,
 * so check the header before allocating the payload. */
GM_API gm_status gm_clipboard_encode_attach(const gm_clipboard_attach *attach, gm_mut_bytes output);
GM_API gm_status gm_clipboard_decode_attach(gm_bytes input, gm_clipboard_attach *out_attach);
GM_API gm_status gm_clipboard_encode_header(const gm_clipboard_header *header, gm_mut_bytes output);
GM_API gm_status gm_clipboard_decode_header(gm_bytes input, gm_clipboard_header *out_header);
/* Reads an offer's payload into a set of 1 << gm_clipboard_format. */
GM_API gm_status gm_clipboard_decode_formats(gm_bytes payload, uint32_t *out_formats);
/* Whether whole contents keep to the limits. Text is UTF-8 without NUL or CR. */
GM_API gm_status gm_clipboard_validate_text(gm_bytes text);
/* Reads the size of an image from its header. Check it before decoding the image. */
GM_API gm_status gm_clipboard_png_size(gm_bytes png, uint32_t *out_width, uint32_t *out_height);
/* Each writes or reads exactly GM_INPUT_ATTACH_BYTES or GM_INPUT_MESSAGE_BYTES. Decoding
 * rejects any message with an unknown value or an unused field that is not 0. */
GM_API gm_status gm_input_encode_attach(const gm_input_attach *attach, gm_mut_bytes output);
GM_API gm_status gm_input_decode_attach(gm_bytes input, gm_input_attach *out_attach);
GM_API gm_status gm_input_encode_message(const gm_input_message *message, gm_mut_bytes output);
GM_API gm_status gm_input_decode_message(gm_bytes input, gm_input_message *out_message);
/* The same for the kinds that describe the desk. */
GM_API gm_status gm_desk_encode_message(const gm_desk_message *message, gm_mut_bytes output);
GM_API gm_status gm_desk_decode_message(gm_bytes input, gm_desk_message *out_message);

/* version is the configuration that this end has applied, or null for a computer that joins.
 * The keys are the raw public keys; the peer's comes from the TLS connection. */
GM_API gm_status gm_session_init(uint8_t opener, gm_bytes own_key, gm_bytes peer_key, const gm_member_group *version, gm_session *session);
/* Call it before sending. It numbers a request, and the stream in the result of an open. Not
 * GM_OK means that the message must not be sent: GM_STATE_CONFLICT at this moment,
 * GM_UNAUTHORIZED without a route, GM_LIMIT_EXCEEDED too soon, GM_BAD_ARGUMENT never.
 * group is the configuration that this end has applied, or null. */
GM_API gm_status gm_session_send(gm_session *session, const gm_group_config *group, uint64_t now_ns, gm_member_message *message);
/* What to pass to gm_member_decode for a result with this ID, or 0 if nothing waits for it. */
GM_API uint32_t gm_session_answered(const gm_session *session, uint32_t id);
/* Call it with every decoded message. answer is filled in for GM_SESSION_REFUSE.
 * Answer in the order of the requests, and a ping as soon as it is the oldest. */
GM_API uint32_t gm_session_receive(gm_session *session, const gm_group_config *group, uint64_t now_ns, const gm_member_message *message,
                                   gm_member_message *answer);
/* After this end has applied a configuration. Streams without a route are dropped and
 * returned: end them at once. Then send event.group.changed and, for each of them, stream.close
 * if it was ours and event.stream.stopped if not: the other end may skip this configuration. GM_UNAUTHORIZED means
 * that one of the two is no longer a member, and the session is closed. */
GM_API gm_status gm_session_apply_group(gm_session *session, const gm_group_config *group, const gm_member_group *version,
                                        gm_session_stream ended[GM_SESSION_MAX_STREAMS], uint32_t *ended_count);
/* 1 if both ends have the same configuration, so that streams may be opened and started. */
GM_API uint8_t gm_session_in_step(const gm_session *session);
GM_API const gm_session_stream *gm_session_find(const gm_session *session, uint32_t stream_id);
/* 1 if a new connection to the same member replaces the present one, 0 if it is the duplicate. */
GM_API uint8_t gm_session_replaces(uint8_t old_opener, uint8_t new_opener, uint8_t same_boot, gm_bytes own_key, gm_bytes peer_key);

/* Checks the next block and copies it into output, which holds the whole configuration. It is
 * complete when received is equal to size. Then check its signature and its right to follow. */
GM_API gm_status gm_group_reader_take(gm_group_reader *reader, const gm_member_message *result, gm_mut_bytes output);

/* The control messages between members, docs/14. gm_member_peek tells what a message is and,
 * of a result or an error, which request it answers: only that request says how to read the
 * result, so pass its kind as answered. It is ignored for everything else. */
GM_API gm_status gm_member_peek(gm_bytes json, uint32_t *out_form, uint32_t *out_id);
GM_API gm_status gm_member_decode(gm_bytes json, uint32_t answered, gm_member_message *out_message);
/* Without a frame's length. Gives GM_BUFFER_TOO_SMALL and the size if the output is too small. */
GM_API gm_status gm_member_encode(const gm_member_message *message, gm_mut_bytes output, size_t *written);

/* The group's configuration. One configuration has exactly one encoding, and decoding accepts
 * nothing else. Neither checks the signature: see gm_runtime_group_verify. */
/* Sorts the lists into the order that encoding needs, and corrects the positions that routes
 * and places use. Call it after a change. */
GM_API gm_status gm_group_sort(gm_group_config *config);
GM_API gm_status gm_group_validate(const gm_group_config *config);
/* With an output of size 0 it only gives the size, as GM_BUFFER_TOO_SMALL. */
GM_API gm_status gm_group_encode(const gm_group_config *config, gm_mut_bytes output, size_t *written);
/* Lists that are too short give GM_BUFFER_TOO_SMALL and the counts that are needed. */
GM_API gm_status gm_group_decode(gm_bytes input, gm_group_config *config);
/* What hello and event.group.changed say about an encoded configuration. */
GM_API gm_status gm_group_version(gm_bytes encoded, gm_member_group *version);
/* The member's position, or GM_GROUP_NOBODY. */
GM_API uint32_t gm_group_find(const gm_group_config *config, gm_bytes public_key);
/* The position of the hub, or GM_GROUP_NOBODY. */
GM_API uint32_t gm_group_hub(const gm_group_config *config);
/* 1 if a route covers exactly this. A member asks before it provides or accepts anything. */
GM_API uint32_t gm_group_allows(const gm_group_config *config, const gm_group_route *wanted);
/* Whether next may replace current, once next's signature by its own hub has been checked.
 * GM_OK, GM_STATE_CONFLICT if it is not newer, or GM_UNAUTHORIZED if its hub had no right to
 * change this group. */
GM_API gm_status gm_group_check_next(const gm_group_config *current, const gm_group_config *next);
/* For the routing screen: why a route of this configuration does nothing, and on which member
 * (GM_GROUP_NOBODY if nothing is in the way). */
GM_API gm_status gm_route_state(const gm_group_config *config, const gm_route_member *known, size_t count, const gm_group_route *route,
                                uint32_t *state, uint32_t *member);
/* What joining two ports would do, in either order. It changes nothing: the hub makes the edit.
 * GM_BAD_ARGUMENT if a port does not exist. */
GM_API gm_status gm_route_join(const gm_group_config *config, const gm_route_member *known, size_t count, const gm_route_port *a,
                               const gm_route_port *b, gm_route_edit *edit);
/* The public key in the form that identities and TLS pins are made from. */
GM_API gm_status gm_group_key_spki(gm_bytes public_key, gm_mut_bytes output);
/* The SHA-256 of that, GM_SPKI_DIGEST_BYTES: what TLS is told to accept for the member. */
GM_API gm_status gm_group_key_digest(gm_bytes public_key, gm_mut_bytes output);

/* Where the monitors of two computers stand. Both sides get the same answer from the same
 * lists and place. "own" is the computer from whose side the place is described. */
/* A list needs 1 to GM_MAX_MONITORS monitors with different IDs, one of them the main one. */
GM_API gm_status gm_desk_validate_monitors(const gm_monitor *monitors, size_t count);
GM_API gm_status gm_desk_validate_place(const gm_desk_place *place);
/* The same place, described from the other side. */
GM_API gm_status gm_desk_flip_place(const gm_desk_place *place, gm_desk_place *out_place);
/* Until a user arranges them, the server stands to the right of the client. */
GM_API gm_status gm_desk_default_place(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, uint32_t own_is_client, gm_desk_place *out_place);
/* One rectangle to draw per monitor, in the order of the lists. A place that names a missing
 * monitor, or no longer touches, is attached on the same side. */
GM_API gm_status gm_desk_layout(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, const gm_desk_place *place, gm_desk_rect *out_own, gm_desk_rect *out_other);
/* The place nearest to where the user dropped the other computer. x and y are the top left of
 * all its monitors, in the coordinates that gm_desk_layout gives. */
GM_API gm_status gm_desk_drop(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, int32_t x, int32_t y, uint32_t revision, gm_desk_place *out_place);
/* Every way from own to other. GM_MAX_DESK_EXITS is always enough. */
GM_API gm_status gm_desk_crossings(const gm_monitor *own, size_t own_count, const gm_monitor *other, size_t other_count, const gm_desk_place *place, gm_desk_crossing *out_crossings, size_t capacity, size_t *out_count);
/* Where the pointer arrives when it leaves there. */
GM_API gm_status gm_desk_cross(const gm_desk_crossing *crossings, size_t count, uint32_t monitor, uint32_t edge, uint32_t position, gm_desk_arrival *out_arrival);
/* samples holds at least GM_JITTER_STORAGE_SAMPLES values and must outlive buffer. */
GM_API gm_status gm_jitter_buffer_init(gm_jitter_buffer *buffer, const gm_audio_profile *profile, uint32_t playout_target_ms, int16_t *samples, size_t sample_count);
/* Discards buffered audio and primes. Call for stream.start and local route changes. */
GM_API gm_status gm_jitter_buffer_start(gm_jitter_buffer *buffer, uint64_t now_ns);
GM_API gm_status gm_jitter_buffer_stop(gm_jitter_buffer *buffer);
/* payload is one authenticated PCM packet. GM_BAD_MESSAGE means a wrong length or a
 * timestamp that is not aligned to the stream. */
GM_API gm_status gm_jitter_buffer_insert(gm_jitter_buffer *buffer, uint64_t media_timestamp, gm_bytes payload, uint64_t now_ns, uint32_t *out_result);
/* Produces the next packet interval as interleaved native-endian samples. Once
 * playing, a missing packet is concealed and the timeline advances. */
GM_API gm_status gm_jitter_buffer_pull(gm_jitter_buffer *buffer, uint64_t now_ns, int16_t *output, size_t sample_count, gm_jitter_pull_info *out_info);
GM_API gm_status gm_jitter_buffer_get_metrics(const gm_jitter_buffer *buffer, gm_jitter_metrics *out_metrics);

#ifdef __cplusplus
}
#endif

#endif
