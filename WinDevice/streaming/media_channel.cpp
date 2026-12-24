#include "media_channel.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr std::chrono::seconds kProvedFor{30};
constexpr size_t kMaxChallengeAttempts = 3u;
constexpr size_t kMaxChallengesPerMinute = 8u;
constexpr auto kOldEpochGrace = std::chrono::milliseconds(GM_REKEY_GRACE_MS);

void fill_random(uint8_t *data, size_t size) {
    if (gm_runtime_random_bytes(gm_mut_bytes{data, size}) != GM_OK) {
        throw std::runtime_error(std::string("random bytes failed: ") + gm_runtime_last_error());
    }
}

}

MediaChannel::Epoch::Epoch() {
    replay.struct_size = sizeof(replay);
    (void)gm_replay_window_init(&replay);
}

MediaChannel::Epoch::~Epoch() {
    SecureZeroMemory(&forward, sizeof(forward));
    SecureZeroMemory(&reverse, sizeof(reverse));
}

MediaChannel::MediaChannel(const MediaLink &link, uint32_t stream_id, uint32_t audio_direction, uint32_t key_epoch, uint32_t kind)
    : link_(link), stream_id_(stream_id), audio_direction_(audio_direction), kind_(kind), keys_installed_(Clock::now()),
      epoch_(make_epoch(key_epoch)), refresh_started_(keys_installed_) {}

MediaChannel::EpochPtr MediaChannel::make_epoch(uint32_t id) const {
    const auto created = std::make_shared<Epoch>();
    created->id = id;
    const uint32_t back = link_.own_direction == GM_MEDIA_DIRECTION_WIN_TO_APPLE ? GM_MEDIA_DIRECTION_APPLE_TO_WIN : GM_MEDIA_DIRECTION_WIN_TO_APPLE;
    created->forward = derive_stream_keys(link_.tls, link_.session_id, stream_id_, link_.own_direction, id, link_.own_digest,
                                          link_.peer_digest, link_.members);
    created->reverse = derive_stream_keys(link_.tls, link_.session_id, stream_id_, back, id, link_.peer_digest, link_.own_digest,
                                          link_.members);
    // The sequence must never wrap, so redraw the rare values near the top.
    uint64_t first = 0u;
    do {
        fill_random(reinterpret_cast<uint8_t *>(&first), sizeof(first));
    } while (first > UINT64_MAX - UINT32_MAX);
    created->next_sequence = first;
    return created;
}

std::optional<uint32_t> MediaChannel::next_key_epoch() {
    const std::lock_guard lock(mutex_);
    if (next_epoch_) {
        return std::nullopt;
    }
    return epoch_->id + 1u;
}

void MediaChannel::install_keys(uint32_t key_epoch) {
    const EpochPtr created = make_epoch(key_epoch);
    keys_installed_ = Clock::now();
    const std::lock_guard lock(mutex_);
    next_epoch_ = created;
    next_epoch_valid_ = false;
    outstanding_.clear();
    refresh_started_ = keys_installed_;
    refresh_attempts_ = 0u;
}

MediaChannel::EpochPtr MediaChannel::adopt_keys() {
    const std::lock_guard lock(mutex_);
    if (next_epoch_ && next_epoch_valid_) {
        old_epoch_ = std::exchange(epoch_, std::exchange(next_epoch_, nullptr));
        old_epoch_expires_ = Clock::now() + kOldEpochGrace;
        ++rekeys_;
    }
    return epoch_;
}

MediaChannel::EpochPtr MediaChannel::find_epoch(uint32_t id) {
    const std::lock_guard lock(mutex_);
    if (old_epoch_ && Clock::now() >= old_epoch_expires_) {
        old_epoch_.reset();
    }
    for (const EpochPtr &known : {epoch_, next_epoch_, old_epoch_}) {
        if (known && known->id == id) {
            return known;
        }
    }
    return nullptr;
}

gm_status MediaChannel::send(Epoch &keys, uint32_t kind, uint64_t timestamp, gm_bytes payload) {
    gm_media_header header{};
    header.kind = kind;
    header.direction = link_.own_direction;
    std::memcpy(header.session_id, link_.session_id.data(), link_.session_id.size());
    header.stream_id = stream_id_;
    header.key_epoch = keys.id;
    header.sequence = keys.next_sequence++;
    header.media_timestamp = timestamp;
    const std::vector<uint8_t> datagram =
        seal_datagram(header, payload, kind == GM_MEDIA_KIND_AUDIO || kind == GM_MEDIA_KIND_FEEDBACK ? keys.forward.media_key : keys.forward.path_key);
    return gm_runtime_udp_send_to(link_.udp, link_.host.c_str(), link_.port,
                                  gm_bytes{datagram.data(), datagram.size()});
}

void MediaChannel::send_challenge() {
    const auto now = Clock::now();
    Challenge value{};
    fill_random(value.data(), value.size());
    EpochPtr keys;
    {
        const std::lock_guard lock(mutex_);
        keys = next_epoch_ ? next_epoch_ : epoch_;
        while (!recent_challenges_.empty() && now - recent_challenges_.front() >= std::chrono::minutes(1)) {
            recent_challenges_.pop_front();
        }
        if (recent_challenges_.size() >= kMaxChallengesPerMinute) {
            return;
        }
        recent_challenges_.push_back(now);
        outstanding_.push_back({value, now});
    }
    // A lost challenge looks the same as a failed send; the retry covers both.
    (void)send(*keys, GM_MEDIA_KIND_PATH_CHALLENGE, 0u, gm_bytes{value.data(), value.size()});
}

void MediaChannel::begin_path() {
    const std::lock_guard lock(mutex_);
    if (paths_validated_ == 0u && refresh_attempts_ == 0u) {
        refresh_started_ = Clock::now();
    }
}

bool MediaChannel::poll_path(Clock::time_point now) {
    if (!proves_path()) {
        return true; // The other end does it, and stops the stream if it fails.
    }
    std::unique_lock lock(mutex_);
    if (!refresh_started_) {
        if (now - last_validated_ < link_.refresh_interval) {
            return true;
        }
        refresh_started_ = now;
        refresh_attempts_ = 0u;
    }
    if (now - *refresh_started_ >= link_.deadline) {
        return false;
    }
    if (refresh_attempts_ < kMaxChallengeAttempts &&
        now >= *refresh_started_ + refresh_attempts_ * link_.retry_interval) {
        ++refresh_attempts_;
        lock.unlock();
        send_challenge();
    }
    return true;
}

bool MediaChannel::wait_until_validated(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return path_changed_.wait_for(lock, timeout, [&] { return paths_validated_ != 0u; });
}

bool MediaChannel::ready() {
    const std::lock_guard lock(mutex_);
    return !next_epoch_ && paths_validated_ != 0u;
}

bool MediaChannel::peer_is_proved() {
    const std::lock_guard lock(mutex_);
    return paths_validated_ != 0u && Clock::now() - last_validated_ < kProvedFor;
}

// The other end now uses these keys, so they become the ones to send with here as well.
void MediaChannel::follow_keys(const EpochPtr &used) {
    const std::lock_guard lock(mutex_);
    if (next_epoch_ == used) {
        old_epoch_ = std::exchange(epoch_, std::exchange(next_epoch_, nullptr));
        old_epoch_expires_ = Clock::now() + kOldEpochGrace;
        ++rekeys_;
    }
}

std::optional<uint32_t> MediaChannel::open(gm_bytes datagram, const gm_media_header &header,
                                           std::vector<uint8_t> &payload) {
    if (header.direction == link_.own_direction ||
        (link_.members ? gm_member_media_check(&header, stream_id_, kind_, audio_direction_)
                       : gm_media_header_check_stream(&header, stream_id_, audio_direction_)) != GM_OK ||
        std::memcmp(header.session_id, link_.session_id.data(), link_.session_id.size()) != 0) {
        return std::nullopt;
    }
    const bool is_path = header.kind == GM_MEDIA_KIND_PATH_RESPONSE || header.kind == GM_MEDIA_KIND_PATH_CHALLENGE;
    const EpochPtr keys = find_epoch(header.key_epoch);
    uint32_t replay_result = 0u;
    if (!keys || !open_datagram(datagram, header, is_path ? keys->reverse.path_key : keys->reverse.media_key, payload) ||
        gm_replay_window_accept(&keys->replay, header.sequence, &replay_result) != GM_OK ||
        replay_result != GM_REPLAY_ACCEPTED) {
        return std::nullopt;
    }
    if (header.kind == GM_MEDIA_KIND_PATH_CHALLENGE) {
        {
            const std::lock_guard lock(mutex_);
            last_validated_ = Clock::now();
            ++paths_validated_;
            path_changed_.notify_all();
        }
        (void)send(*keys, GM_MEDIA_KIND_PATH_RESPONSE, 0u, gm_bytes{payload.data(), payload.size()});
        return std::nullopt;
    }
    if (is_path) {
        accept_path_response(payload, *keys);
        return std::nullopt;
    }
    if (!proves_path()) {
        follow_keys(keys);
    }
    return keys->id;
}

void MediaChannel::accept_path_response(const std::vector<uint8_t> &payload, const Epoch &keys) {
    const auto now = Clock::now();
    const std::lock_guard lock(mutex_);
    if (&keys != (next_epoch_ ? next_epoch_ : epoch_).get()) {
        return; // Only the newest keys can validate the path.
    }
    std::erase_if(outstanding_, [&](const SentChallenge &sent) { return now - sent.at >= link_.deadline; });
    const auto match = std::find_if(outstanding_.begin(), outstanding_.end(), [&](const SentChallenge &sent) {
        return std::equal(sent.value.begin(), sent.value.end(), payload.begin(), payload.end());
    });
    if (match == outstanding_.end()) {
        return;
    }
    outstanding_.erase(match);
    last_validated_ = now;
    refresh_started_.reset();
    next_epoch_valid_ = next_epoch_ != nullptr;
    ++paths_validated_;
    path_changed_.notify_all();
}

}
