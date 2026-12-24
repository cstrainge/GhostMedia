#include "membership.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

GroupDraft::Route named(const SignedGroup &group, const gm_group_route &route) {
    const auto key = [&](uint32_t place) {
        MemberKey found{};
        if (place < group.config().member_count) {
            std::copy_n(group.config().members[place].public_key, found.size(), found.begin());
        }
        return found;
    };
    return {route.kind, key(route.from), key(route.to), route.from_device, route.to_device};
}

}

KeyDigest key_digest(const MemberKey &key) {
    KeyDigest digest{};
    require(gm_group_key_digest({key.data(), key.size()}, {digest.data(), digest.size()}), "hashing a key");
    return digest;
}

void add_starting_routes(GroupDraft &draft, const MemberKey &own, const LocalDevices &devices, const MemberKey &other,
                         const std::vector<gm_member_device> &others, const Approval &approval) {
    const auto connect = [&](uint32_t kind, bool provides, uint64_t device) {
        const uint32_t part = provides ? GM_MEMBER_USES : GM_MEMBER_PROVIDES;
        const auto first = std::find_if(others.begin(), others.end(), [&](const gm_member_device &each) { return each.kind == kind && each.part == part; });
        const MemberKey &from = provides ? own : other;
        const MemberKey &to = provides ? other : own;
        const bool taken = std::any_of(draft.routes.begin(), draft.routes.end(), [&](const GroupDraft::Route &each) {
            // Another computer's microphone or camera may be there already.
            return each.kind == kind && each.to == to && (provides ? each.from == from : each.to_device == device);
        });
        if (device != 0u && first != others.end() && !taken) {
            draft.add_route({kind, from, to, provides ? device : first->id, provides ? first->id : device});
        }
    };
    connect(GM_GROUP_SOUND, true, devices.speakers);
    if (approval.upgrade) {
        connect(GM_GROUP_MICROPHONE, false, devices.microphone);
        connect(GM_GROUP_CAMERA, false, devices.camera);
    }
    if (approval.control_other) {
        draft.add_route({GM_GROUP_INPUT, own, other});
    }
    if (approval.controlled) {
        draft.add_route({GM_GROUP_INPUT, other, own});
    }
    if (approval.clipboard) {
        draft.add_route({GM_GROUP_CLIPBOARD, own});
        draft.add_route({GM_GROUP_CLIPBOARD, other});
    }
}

std::vector<SignedGroup::Ptr> Membership::load(const MembershipConfig &config, const GroupStore &store) {
    std::vector<SignedGroup::Ptr> terms = store.load();
    if (terms.empty() && config.create) {
        terms.push_back(new_group(config.identity, config.label));
        if (!store.save(terms)) {
            throw std::runtime_error("the new group could not be saved");
        }
    }
    return terms;
}

Membership::Membership(MembershipConfig config, const GroupStore &store, const LocalDevices &devices)
    : config_(std::move(config)), store_(store), devices_(devices),
      groups_(load(config_, store), [&store](const std::vector<SignedGroup::Ptr> &terms) { return store.save(terms); }), approvals_(store.approvals()) {
    require(gm_runtime_identity_public_key(config_.identity, {own_.data(), own_.size()}), "reading the own key");
    MemberNetworkConfig network;
    network.identity = config_.identity;
    require(gm_runtime_random_bytes({network.boot_id.data(), network.boot_id.size()}), "making a boot ID");
    network.port = config_.port;
    network.find = config_.find;
    network.reached = [this](const MemberKey &, const ServerAddress &address) {
        if (config_.reached) {
            config_.reached(address);
        }
    };
    network.approved = [this] {
        const std::lock_guard lock(mutex_);
        std::vector<KeyDigest> all;
        if (!groups_.current() || (role() == GM_GROUP_HUB && !moving())) {
            for (const Approval &each : approvals_) {
                all.push_back(each.digest);
            }
        }
        return all;
    };
    network.admit = [this](const MemberKey &key) { return admit(key); };
    network.log = config_.log;
    network.start = [this](const MemberLink &link) {
        return std::make_unique<DeviceSession>(link, devices_, config_.log,
                                               [this, peer = link.peer](const MemberDevices &list) { listed(peer, list); });
    };
    network_ = std::make_unique<MemberNetwork>(std::move(network), groups_);
}

Membership::~Membership() { network_.reset(); }

void Membership::log(const std::string &line) const {
    if (config_.log) {
        config_.log(line);
    }
}

uint32_t Membership::role() const {
    const SignedGroup::Ptr group = groups_.current();
    const uint32_t place = group ? group->place_of(own_) : GM_GROUP_NOBODY;
    return place == GM_GROUP_NOBODY ? place : group->config().members[place].role;
}

// A backup is only named to move the hub there.
bool Membership::moving() const {
    const SignedGroup::Ptr group = groups_.current();
    return group && std::any_of(group->config().members, group->config().members + group->config().member_count,
                                [](const gm_group_member &each) { return each.role == GM_GROUP_BACKUP; });
}

gm_status Membership::edit(const std::function<void(GroupDraft &)> &change) {
    return role() == GM_GROUP_HUB && !moving() ? edit_group(groups_, config_.identity, change) : GM_STATE_CONFLICT;
}

// Every computer names itself, and the hub writes it down. A backup or a member leaves it to the hub.
void Membership::rename(const MemberKey &key, const std::string &name) {
    const SignedGroup::Ptr group = groups_.current();
    const uint32_t place = group ? group->place_of(key) : GM_GROUP_NOBODY;
    if (place == GM_GROUP_NOBODY || name.empty() || name == group->config().members[place].label || role() != GM_GROUP_HUB || moving()) {
        return;
    }
    const gm_status status = edit([&](GroupDraft &draft) {
        if (GroupDraft::Member *const member = draft.find(key)) {
            member->label = name;
        }
    });
    if (status != GM_OK) {
        log(std::string("the name of a computer could not be changed: ") + gm_status_string(status));
    }
}

// Saved first, so that a used approval cannot come back.
void Membership::keep_approvals(std::vector<Approval> next) {
    store_.save_approvals(next);
    approvals_ = std::move(next);
}

void Membership::approve(const Approval &approval) {
    {
        const std::lock_guard lock(mutex_);
        std::vector<Approval> next = approvals_;
        std::erase_if(next, [&](const Approval &each) { return each.digest == approval.digest; });
        next.push_back(approval);
        keep_approvals(std::move(next));
    }
    network_->look_now();
}

gm_status Membership::remove(const KeyDigest &digest) {
    const std::lock_guard lock(mutex_);
    std::vector<Approval> next = approvals_;
    if (std::erase_if(next, [&](const Approval &each) { return each.digest == digest; }) != 0u) {
        keep_approvals(std::move(next));
    }
    return edit([&](GroupDraft &draft) {
        for (const GroupDraft::Member &each : std::vector<GroupDraft::Member>(draft.members)) {
            if (key_digest(each.key) == digest) {
                draft.remove(each.key);
                lists_.erase(each.key);
            }
        }
    });
}

gm_status Membership::change(const std::function<void(GroupDraft &)> &change) {
    const std::lock_guard lock(mutex_);
    return edit(change);
}

gm_status Membership::apply(const SignedGroup::Ptr &seen, const gm_route_edit &wanted, const std::vector<gm_group_route> &moved) {
    const std::lock_guard lock(mutex_);
    if (!seen || groups_.current() != seen) {
        return GM_STATE_CONFLICT; // The positions could mean other computers now.
    }
    return edit([&](GroupDraft &draft) {
        for (const gm_group_route &each : moved) {
            std::erase(draft.routes, named(*seen, each));
        }
        if (wanted.verdict == GM_ROUTE_REPLACES) {
            std::erase(draft.routes, named(*seen, wanted.remove));
        }
        for (uint32_t index = 0u; index < wanted.add_count; ++index) {
            draft.add_route(named(*seen, wanted.add[index]));
        }
    });
}

gm_status Membership::erase(const SignedGroup::Ptr &seen, const std::vector<gm_group_route> &routes) {
    const std::lock_guard lock(mutex_);
    if (!seen || groups_.current() != seen) {
        return GM_STATE_CONFLICT;
    }
    return edit([&](GroupDraft &draft) {
        for (const gm_group_route &each : routes) {
            std::erase(draft.routes, named(*seen, each));
        }
    });
}

gm_status Membership::move_hub(const MemberKey &to) {
    const std::vector<MemberKey> all = network_->connected();
    if (to == own_ || std::find(all.begin(), all.end(), to) == all.end()) {
        return GM_STATE_CONFLICT;
    }
    const std::lock_guard lock(mutex_);
    return edit([&](GroupDraft &draft) {
        if (GroupDraft::Member *const member = draft.find(to)) {
            member->role = GM_GROUP_BACKUP;
        }
    });
}

void Membership::poll() {
    const std::lock_guard lock(mutex_);
    if (role() == GM_GROUP_BACKUP) {
        require(take_over(groups_, config_.identity), "becoming the hub");
        log("this computer is the hub now");
    }
    rename(own_, devices_.name);
    const uint32_t now = role();
    if (!approvals_.empty() && now == GM_GROUP_MEMBER) {
        keep_approvals({}); // It has joined. Only a hub approves others.
    }
}

bool Membership::admit(const MemberKey &key) {
    const std::lock_guard lock(mutex_);
    const auto found = std::find_if(approvals_.begin(), approvals_.end(), [digest = key_digest(key)](const Approval &each) { return each.digest == digest; });
    if (found == approvals_.end()) {
        return false;
    }
    const gm_status status = edit([&](GroupDraft &draft) {
        if (draft.find(key) == nullptr) {
            draft.members.push_back({key, GM_GROUP_MEMBER, found->label});
        }
    });
    if (status != GM_OK) {
        log(std::string("the approved computer could not be added to the group: ") + gm_status_string(status));
    }
    return status == GM_OK;
}

void Membership::listed(const MemberKey &key, const MemberDevices &devices) {
    const std::lock_guard lock(mutex_);
    lists_[key] = devices;
    rename(key, devices.name);
    // The approval lasts until here, so that a restart in between does not lose the first routes.
    const auto found = std::find_if(approvals_.begin(), approvals_.end(), [digest = key_digest(key)](const Approval &each) { return each.digest == digest; });
    if (found == approvals_.end() || role() != GM_GROUP_HUB) {
        return;
    }
    const gm_status status = edit([&](GroupDraft &draft) {
        if (draft.find(key) != nullptr) {
            add_starting_routes(draft, own_, devices_, key, devices.devices, *found);
        }
    });
    if (status != GM_OK) {
        log(std::string("the first routes could not be made: ") + gm_status_string(status));
        return;
    }
    std::vector<Approval> next = approvals_;
    next.erase(next.begin() + (found - approvals_.begin()));
    keep_approvals(std::move(next));
}

Membership::View Membership::view() const {
    const std::vector<MemberKey> all = network_->connected();
    const std::lock_guard lock(mutex_);
    View made;
    made.group = groups_.current();
    made.own = own_;
    made.hub = role() == GM_GROUP_HUB;
    made.moving = moving();
    if (made.group) {
        for (const GroupDraft::Member &each : GroupDraft(*made.group).members) {
            Known known;
            if (each.key == own_) {
                known = {true, true, devices_of(devices_)};
            } else {
                known.reached = std::find(all.begin(), all.end(), each.key) != all.end();
                if (const auto list = lists_.find(each.key); list != lists_.end()) {
                    known.listed = true;
                    known.devices = list->second;
                }
            }
            made.members.push_back(std::move(known));
        }
    }
    return made;
}

std::vector<gm_route_member> Membership::View::known() const {
    std::vector<gm_route_member> made;
    for (const Known &each : members) {
        made.push_back({each.reached ? 1u : 0u, each.listed ? 1u : 0u, each.devices.input_state, each.devices.clipboard_state,
                        each.devices.devices.data(), each.devices.devices.size()});
    }
    return made;
}

}
