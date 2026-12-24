#pragma once

#include "device_session.h"
#include "group_store.h"
#include "member_network.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// Adds the first routes to a computer that has just joined: the sound, and what the approval
// carries over. Devices are the first of their kind. A route that is there stays as it is.
void add_starting_routes(GroupDraft &draft, const MemberKey &own, const LocalDevices &devices, const MemberKey &other,
                         const std::vector<gm_member_device> &others, const Approval &approval);

struct MembershipConfig {
    const gm_runtime_identity *identity = nullptr;
    std::string label;  // This computer's name.
    bool create = true; // Without a saved group, start one as its hub. Otherwise wait to join the approved one.
    uint16_t port = 0u; // 0 takes any.
    std::function<std::vector<ServerAddress>(const std::atomic<bool> &stop)> find;
    std::function<void(const ServerAddress &)> reached;
    std::function<void(const std::string &)> log;
};

// This computer in its group, as the hub or as an ordinary member. Only the hub changes the
// group, and nothing changes while the hub is being moved.
class Membership {
public:
    // The devices, the store and everything in the configuration must outlive it.
    Membership(MembershipConfig config, const GroupStore &store, const LocalDevices &devices);
    ~Membership(); // Ends the sessions in good order.
    Membership(const Membership &) = delete;
    Membership &operator=(const Membership &) = delete;

    // On the hub: that computer may join, once. Without a group: this is the hub to join.
    void approve(const Approval &approval);
    // Takes the computer out of the group, and its approval back.
    gm_status remove(const KeyDigest &digest);

    gm_status change(const std::function<void(GroupDraft &)> &change);
    // An edit from gm_route_join on what the user saw. GM_STATE_CONFLICT if that has changed. To
    // move a line, moved are its old routes, and the edit was made as if they were gone.
    gm_status apply(const SignedGroup::Ptr &seen, const gm_route_edit &edit, const std::vector<gm_group_route> &moved = {});
    gm_status erase(const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes);
    // Makes a connected computer the hub. This one refuses every change from now on.
    gm_status move_hub(const MemberKey &to);

    // Call it often: finishes what a new configuration asks of this computer, and keeps its name.
    void poll();

    struct Known {
        bool reached = false;
        bool listed = false;
        MemberDevices devices;
    };
    struct View {
        SignedGroup::Ptr group; // Nothing before it has joined one.
        MemberKey own{};
        bool hub = false;
        bool moving = false;
        std::vector<Known> members; // In the order of the configuration.
        // For gm_route_join and gm_route_state. Points into this view.
        std::vector<gm_route_member> known() const;
    };
    View view() const;

    std::vector<MemberKey> connected() const { return network_->connected(); }
    uint16_t port() const { return network_->port(); }
    SignedGroup::Ptr group() const { return groups_.current(); }

private:
    bool admit(const MemberKey &key);
    void listed(const MemberKey &key, const MemberDevices &devices);
    // All of these under the mutex.
    uint32_t role() const; // GM_GROUP_NOBODY if it is in no group.
    bool moving() const;
    gm_status edit(const std::function<void(GroupDraft &)> &change);
    void rename(const MemberKey &key, const std::string &name);
    void keep_approvals(std::vector<Approval> next);
    void log(const std::string &line) const;
    static std::vector<SignedGroup::Ptr> load(const MembershipConfig &config, const GroupStore &store);

    const MembershipConfig config_;
    const GroupStore &store_;
    const LocalDevices &devices_;
    MemberKey own_{};
    GroupHolder groups_;
    mutable std::mutex mutex_; // Guards the rest, and every change that is made here.
    std::vector<Approval> approvals_;
    std::map<MemberKey, MemberDevices> lists_;
    std::unique_ptr<MemberNetwork> network_; // Destroyed first.
};

KeyDigest key_digest(const MemberKey &key);

}
