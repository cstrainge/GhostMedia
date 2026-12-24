#include "attach_points.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr auto kTokenLife = std::chrono::seconds(5);

template <typename Attach> Attach empty() {
    Attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    return attach;
}

template <typename Attach> Attach filled(const AttachMessage &message) {
    Attach attach = empty<Attach>();
    attach.stream_id = message.stream_id;
    std::copy(message.session_id.begin(), message.session_id.end(), attach.session_id);
    std::copy(message.token.begin(), message.token.end(), attach.token);
    return attach;
}

template <typename Attach> void take_from(const Attach &attach, uint32_t kind, AttachMessage &message) {
    message.kind = kind;
    message.stream_id = attach.stream_id;
    std::copy(std::begin(attach.session_id), std::end(attach.session_id), message.session_id.begin());
    std::copy(std::begin(attach.token), std::end(attach.token), message.token.begin());
}

}

std::array<uint8_t, kAttachBytes> encode_attach(const AttachMessage &message) {
    std::array<uint8_t, kAttachBytes> bytes{};
    const gm_mut_bytes output{bytes.data(), bytes.size()};
    gm_status status = GM_BAD_ARGUMENT;
    if (message.kind == GM_GROUP_CAMERA) {
        const auto attach = filled<gm_video_attach>(message);
        status = gm_video_encode_attach(&attach, output);
    } else if (message.kind == GM_GROUP_INPUT) {
        const auto attach = filled<gm_input_attach>(message);
        status = gm_input_encode_attach(&attach, output);
    } else if (message.kind == GM_GROUP_CLIPBOARD) {
        const auto attach = filled<gm_clipboard_attach>(message);
        status = gm_clipboard_encode_attach(&attach, output);
    }
    if (status != GM_OK) {
        throw std::logic_error("an attach message cannot be encoded");
    }
    return bytes;
}

bool decode_attach(std::span<const uint8_t> bytes, AttachMessage &message) {
    const gm_bytes input{bytes.data(), bytes.size()};
    auto video = empty<gm_video_attach>();
    auto control = empty<gm_input_attach>();
    auto clipboard = empty<gm_clipboard_attach>();
    if (gm_video_decode_attach(input, &video) == GM_OK) {
        take_from(video, GM_GROUP_CAMERA, message);
    } else if (gm_input_decode_attach(input, &control) == GM_OK) {
        take_from(control, GM_GROUP_INPUT, message);
    } else if (gm_clipboard_decode_attach(input, &clipboard) == GM_OK) {
        take_from(clipboard, GM_GROUP_CLIPBOARD, message);
    } else {
        return false;
    }
    return true;
}

AttachToken AttachPoints::expect(const MemberKey &peer, uint32_t kind, const SessionIdBytes &session, uint32_t stream, Take take) {
    Waiting waiting{peer, {kind, stream, session, {}}, Clock::now() + kTokenLife, std::move(take)};
    if (gm_runtime_random_bytes({waiting.message.token.data(), waiting.message.token.size()}) != GM_OK) {
        throw std::runtime_error("cannot make a token");
    }
    const AttachToken token = waiting.message.token;
    forget(session, stream);
    const std::lock_guard lock(mutex_);
    waiting_.push_back(std::move(waiting));
    return token;
}

void AttachPoints::forget(const SessionIdBytes &session, uint32_t stream) {
    const std::lock_guard lock(mutex_);
    std::erase_if(waiting_, [&](const Waiting &each) { return each.message.session_id == session && each.message.stream_id == stream; });
}

bool AttachPoints::attach(const MemberKey &peer, const AttachMessage &message, AttachedSocket &&socket) {
    const std::lock_guard lock(mutex_);
    std::erase_if(waiting_, [now = Clock::now()](const Waiting &each) { return now >= each.until; });
    for (auto each = waiting_.begin(); each != waiting_.end(); ++each) {
        const AttachMessage &wanted = each->message;
        uint32_t difference = 0u; // Takes as long for any wrong token.
        for (size_t index = 0u; index < wanted.token.size(); ++index) {
            difference |= static_cast<uint32_t>(wanted.token[index] ^ message.token[index]);
        }
        if (difference == 0u && each->peer == peer && wanted.kind == message.kind && wanted.stream_id == message.stream_id &&
            wanted.session_id == message.session_id) {
            const Take take = std::move(each->take);
            waiting_.erase(each);
            take(std::move(socket));
            return true;
        }
    }
    return false;
}

}
