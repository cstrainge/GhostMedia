#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>

namespace ghostmedia::win {

using ClipboardKey = std::array<uint8_t, 32>;

// What an offer says (docs/14 section 8).
struct ClipboardOffer {
    uint32_t change = 0u;  // The sender's own latest copy, or 0.
    uint32_t seen = 0u;    // The highest number that the sender knows from anyone.
    uint32_t formats = 0u; // A bit for each.
};

// Which copy is the newest among the computers that share a clipboard. One for all
// connections. Any thread may call it, and it never calls out.
class ClipboardGroup {
public:
    // The lower key wins between two copies with the same number.
    explicit ClipboardGroup(const ClipboardKey &own) : key_(own) {}

    // This computer's own latest copy.
    struct Own {
        uint32_t number = 0u; // 0 before the first.
        uint64_t copy = 0u;   // The caller's name for it.
        uint32_t formats = 0u;
    };

    // Something was copied here while sharing. Without formats it cannot be shared, but it
    // replaces the older copy all the same.
    void copied(uint64_t copy, uint32_t formats);
    // The clipboard no longer has the copy that was offered.
    void forget_own();
    Own own() const;
    // What to tell the others now.
    ClipboardOffer report() const;

    // Returns whether that copy is the newest now. It may be one that was known already.
    bool received(const ClipboardOffer &offer, const ClipboardKey &owner);
    bool is_newest(uint32_t number, const ClipboardKey &owner) const;

private:
    struct Copy {
        uint32_t number = 0u;
        ClipboardKey owner{};
        bool operator==(const Copy &) const = default;
    };

    bool newest_is(uint32_t number, const ClipboardKey &owner) const;

    const ClipboardKey key_;
    mutable std::mutex mutex_;
    Own own_;
    uint32_t highest_ = 0u;
    std::optional<Copy> newest_;
};

}
