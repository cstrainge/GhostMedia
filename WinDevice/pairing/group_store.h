#pragma once

#include "signed_group.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ghostmedia::win {

// A computer that the user has approved and that has not joined yet, with what it starts with
// beside the sound.
struct Approval {
    KeyDigest digest{};
    std::string label;
    bool upgrade = false; // From 0.2, which had the microphone and the camera.
    bool control_other = false; // This mouse and keyboard, on that computer.
    bool controlled = false;    // Its mouse and keyboard, on this one.
    bool clipboard = false;
    bool operator==(const Approval &) const = default;
};

// The group, the approvals and this computer's device IDs, saved beside the identity. Damaged files throw and
// are never replaced silently.
class GroupStore {
public:
    explicit GroupStore(std::filesystem::path directory);
    static GroupStore for_current_user();

    // For the holder: the last configuration of every term, oldest first.
    std::vector<SignedGroup::Ptr> load() const;
    // Returns false if they could not be saved. Then the old ones are still there.
    bool save(const std::vector<SignedGroup::Ptr> &terms) const;
    void forget() const; // The group, not the approvals.

    std::vector<Approval> approvals() const;
    void save_approvals(const std::vector<Approval> &approvals) const;

    // The random ID of a device, by a name that stays the same. Made at the first call.
    uint64_t device_id(const std::string &name) const;

private:
    std::filesystem::path directory_;
    mutable std::mutex mutex_;
};

// A configuration that can be changed. It names computers by key instead of by position.
struct GroupDraft {
    struct Member {
        MemberKey key{};
        uint32_t role = GM_GROUP_MEMBER;
        std::string label;
    };
    struct Route {
        uint32_t kind = GM_GROUP_SOUND;
        MemberKey from{};
        MemberKey to{}; // All 0 for a clipboard, which has no one end.
        uint64_t from_device = 0u;
        uint64_t to_device = 0u;
        bool operator==(const Route &) const = default;
    };
    struct Place {
        MemberKey member{};
        MemberKey other{};
        uint32_t edge = 0u; // gm_input_edge
        uint32_t monitor = 0u;
        uint32_t other_monitor = 0u;
        int32_t offset = 0;
        bool operator==(const Place &) const = default;
    };

    std::vector<Member> members;
    std::vector<Route> routes;
    std::vector<Place> places;

    explicit GroupDraft(const SignedGroup &group);

    Member *find(const MemberKey &key);
    void add_route(const Route &route); // Does nothing if it is there.
    // With its routes and places. The hub stays.
    void remove(const MemberKey &key);
};

// A new group with only this computer, as its hub.
SignedGroup::Ptr new_group(const gm_runtime_identity *identity, const std::string &label);

// On the hub: signs the changed configuration as the next revision and offers it to the holder,
// which saves it first. Nothing happens if change makes no difference. Throws if it is not valid.
// Only one thread at a time.
gm_status edit_group(GroupHolder &holder, const gm_runtime_identity *identity, const std::function<void(GroupDraft &)> &change);

// On the backup: becomes the hub in the next term, with the old hub as a member and no backup.
gm_status take_over(GroupHolder &holder, const gm_runtime_identity *identity);

}
