#pragma once

#include "clipboard_group.h"

#include <ghostmedia/gm_core.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace ghostmedia::win {

class ClipboardExchange;

// This computer's clipboard, as the exchange needs it. Called without any lock held.
class ClipboardHost {
public:
    virtual ~ClipboardHost() = default;
    // Reads what the group knows as copied here under that name. Returns 0, or why it cannot, as a
    // gm_clipboard_refusal. May take long.
    virtual uint32_t read(uint64_t copy, uint32_t format, std::vector<uint8_t> &contents) = 0;
    // That computer has the newest copy, to be fetched when it is pasted. No formats means that
    // nothing from another computer may be offered here any longer. The first offer of a
    // connection must not replace something that was copied here and never offered to anyone.
    virtual void offered(const ClipboardExchange &from, uint32_t change, uint32_t formats, bool first) = 0;
};

// One fetch for a local app that pastes.
struct ClipboardPaste {
    uint32_t change = 0u;
    uint32_t format = 0u;
    bool done = false;
    uint32_t refusal = 0u; // 0 with contents, or if it took too long or the connection ended.
    bool ok = false;
    std::vector<uint8_t> contents;
};

// The rules of docs/12 section 8 and docs/14 section 8 for one connection: what to announce, fetch and send.
// It does no input or output itself. The connection's thread calls received(), work() and
// next(); any thread may call the others.
class ClipboardExchange {
public:
    using Clock = std::chrono::steady_clock;

    // The group is this computer's, and the key the other's. wake tells the connection's thread
    // that there is something to do. It must not call back.
    ClipboardExchange(ClipboardHost &host, ClipboardGroup &group, const ClipboardKey &peer, std::function<void()> wake = {})
        : host_(host), group_(group), peer_(peer), wake_(std::move(wake)) {}

    // The group has a new copy of this computer's own.
    void copied_here();

    // Starts to fetch. wait() then blocks until it is done, but never much longer than docs/12 allows.
    std::shared_ptr<ClipboardPaste> paste(uint32_t change, uint32_t format, Clock::time_point now);
    void wait(const std::shared_ptr<ClipboardPaste> &paste);
    // Whether this copy of the other computer is still the one in use.
    bool offers(uint32_t change) const;
    // Small text that was fetched in advance.
    std::optional<std::vector<uint8_t>> fetched_text(uint32_t change) const;

    // Throws std::runtime_error if the other computer broke the rules.
    void received(const gm_clipboard_header &header, std::vector<uint8_t> payload, Clock::time_point now);
    // Reads the local clipboard if the other computer asked for it.
    void work();
    // The next bytes to send, or none for now. Also ends what took too long.
    std::vector<uint8_t> next(Clock::time_point now);
    // The connection is gone. Everything that waits is let go.
    void end();

private:
    struct Asked {
        uint32_t change = 0u;
        uint32_t format = 0u;
        bool only_if_small = false;
    };
    struct Serving {
        Asked asked;
        std::vector<uint8_t> contents;
        size_t sent = 0u;
    };
    struct Fetching {
        Asked asked;
        std::vector<uint8_t> contents;
        Clock::time_point part_due;
        Clock::time_point due;
        bool cancelled = false;
        bool cancel_sent = false;
    };

    void take_offer(const gm_clipboard_header &header, uint32_t formats);
    void take_part(const gm_clipboard_header &header, const std::vector<uint8_t> &payload, Clock::time_point now);
    void finish_fetch(uint32_t refusal, bool ok);
    void wake() const;
    void settle(ClipboardPaste &paste, uint32_t refusal, bool ok);
    std::vector<uint8_t> message(uint32_t type, const Asked &about, const std::vector<uint8_t> &payload = {}, uint32_t flags = 0u,
                                 uint32_t reason = 0u, uint32_t seen = 0u) const;
    std::vector<uint8_t> offer();

    ClipboardHost &host_;
    ClipboardGroup &group_;
    const ClipboardKey peer_;
    std::function<void()> wake_; // Not after end().
    mutable std::mutex mutex_;
    std::condition_variable settled_;
    bool ended_ = false;

    std::optional<uint32_t> sent_; // The change of the last offer each way. None before the first.
    std::optional<uint32_t> heard_;
    std::optional<Asked> to_read_;
    std::optional<Serving> serving_;
    std::optional<std::pair<Asked, uint32_t>> refusal_;

    uint32_t their_change_ = 0u;  // The one in use, or 0.
    uint32_t their_formats_ = 0u;
    bool prefetch_ = false;
    std::optional<std::vector<uint8_t>> text_;
    std::optional<Fetching> fetching_;
    std::shared_ptr<ClipboardPaste> paste_;
    Clock::time_point paste_due_{};
};

}
