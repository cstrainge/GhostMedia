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

// What the user switches on, beside the sound, the microphone and the camera.
struct HubChoices {
    bool control_other = false; // This mouse and keyboard, on the paired computer.
    bool controlled = false;    // Its mouse and keyboard, on this one.
    bool clipboard = false;
    bool operator==(const HubChoices &) const = default;
};

// The routes between this computer and the paired one that follow from the choices and from the
// devices of both. Without a list of the other's devices, theirs stay as they are, and so does
// a route whose device is still there.
void set_routes(GroupDraft &draft, const MemberKey &own, const LocalDevices &devices, const MemberKey &other,
                const std::optional<std::vector<gm_member_device>> &others, const HubChoices &choices);

struct HubConfig {
    const gm_runtime_identity *identity = nullptr;
    std::string label; // This computer's name.
    uint16_t port = 0u; // 0 takes any.
    std::function<std::vector<ServerAddress>(const std::atomic<bool> &stop)> find;
    std::function<void(const ServerAddress &)> reached;
    std::function<void(const std::string &)> log;
};

// This computer as the hub of its group. The group is this computer and the one it is paired
// with, which joins without another question to the user: approving the pairing was that.
class Hub {
public:
    struct Paired {
        KeyDigest digest{};
        std::string label;
    };

    // The devices, the store and everything in the configuration must outlive it.
    Hub(HubConfig config, const GroupStore &store, const LocalDevices &devices, HubChoices choices);
    ~Hub(); // Ends the sessions in good order.
    Hub(const Hub &) = delete;
    Hub &operator=(const Hub &) = delete;

    // Nothing stands for no pairing. The computer that was paired before leaves the group.
    void pair(const std::optional<Paired> &paired);
    void choose(const HubChoices &choices);
    bool connected() const; // To the paired computer.
    uint16_t port() const { return network_->port(); }
    SignedGroup::Ptr group() const { return groups_.current(); }

private:
    bool admit(const MemberKey &key);
    void listed(const MemberKey &key, const std::vector<gm_member_device> &devices);
    void update(); // Under the mutex.
    std::optional<MemberKey> paired_key() const;
    static std::vector<SignedGroup::Ptr> load(const HubConfig &config, const GroupStore &store);

    const HubConfig config_;
    const GroupStore &store_;
    const LocalDevices &devices_;
    MemberKey own_{};
    GroupHolder groups_;
    mutable std::mutex mutex_; // Guards the rest, and every change of the group.
    std::optional<Paired> paired_;
    HubChoices choices_;
    std::map<MemberKey, std::vector<gm_member_device>> lists_;
    std::unique_ptr<MemberNetwork> network_; // Destroyed first.
};

}
