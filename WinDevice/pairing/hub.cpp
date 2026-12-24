#include "hub.h"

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

KeyDigest digest_of(const MemberKey &key) {
    KeyDigest digest{};
    require(gm_group_key_digest({key.data(), key.size()}, {digest.data(), digest.size()}), "hashing a key");
    return digest;
}

}

void set_routes(GroupDraft &draft, const MemberKey &own, const LocalDevices &devices, const MemberKey &other,
                const std::optional<std::vector<gm_member_device>> &others, const HubChoices &choices) {
    const auto connect = [&](uint32_t kind, bool provides, uint64_t device) {
        const auto theirs = [&](const GroupDraft::Route &route) { return provides ? route.to_device : route.from_device; };
        const auto between = [&](const GroupDraft::Route &route) {
            return route.kind == kind && route.from == (provides ? own : other) && route.to == (provides ? other : own);
        };
        // This computer's device can have another ID after its files were lost.
        std::erase_if(draft.routes, [&](const GroupDraft::Route &route) { return between(route) && (provides ? route.from_device : route.to_device) != device; });
        if (device == 0u || !others) {
            return;
        }
        const uint32_t part = provides ? GM_MEMBER_USES : GM_MEMBER_PROVIDES;
        const auto fits = [&](const gm_member_device &each) { return each.kind == kind && each.part == part; };
        const auto first = std::find_if(others->begin(), others->end(), fits);
        if (first == others->end()) {
            return;
        }
        std::erase_if(draft.routes, [&](const GroupDraft::Route &route) {
            return between(route) && std::none_of(others->begin(), others->end(), [&](const gm_member_device &each) { return fits(each) && each.id == theirs(route); });
        });
        if (std::none_of(draft.routes.begin(), draft.routes.end(), between)) {
            draft.add_route(provides ? GroupDraft::Route{kind, own, other, device, first->id} : GroupDraft::Route{kind, other, own, first->id, device});
        }
    };
    connect(GM_GROUP_SOUND, true, devices.speakers);
    connect(GM_GROUP_MICROPHONE, false, devices.microphone);
    connect(GM_GROUP_CAMERA, false, devices.camera);

    const auto put = [&](const GroupDraft::Route &route, bool wanted) {
        if (wanted) {
            draft.add_route(route);
        } else {
            std::erase(draft.routes, route);
        }
    };
    put({GM_GROUP_INPUT, own, other}, choices.control_other);
    put({GM_GROUP_INPUT, other, own}, choices.controlled);
    put({GM_GROUP_CLIPBOARD, own}, choices.clipboard);
    put({GM_GROUP_CLIPBOARD, other}, choices.clipboard);
}

std::vector<SignedGroup::Ptr> Hub::load(const HubConfig &config, const GroupStore &store) {
    std::vector<SignedGroup::Ptr> terms = store.load();
    if (terms.empty()) {
        terms.push_back(new_group(config.identity, config.label));
        if (!store.save(terms)) {
            throw std::runtime_error("the new group could not be saved");
        }
    }
    return terms;
}

Hub::Hub(HubConfig config, const GroupStore &store, const LocalDevices &devices, HubChoices choices)
    : config_(std::move(config)), store_(store), devices_(devices),
      groups_(load(config_, store), [&store](const std::vector<SignedGroup::Ptr> &terms) { return store.save(terms); }), choices_(choices) {
    require(gm_runtime_identity_public_key(config_.identity, {own_.data(), own_.size()}), "reading the own key");
    const SignedGroup::Ptr group = groups_.current();
    if (group->place_of(own_) != gm_group_hub(&group->config())) {
        throw std::runtime_error("the saved group has another hub");
    }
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
        return paired_ ? std::vector<KeyDigest>{paired_->digest} : std::vector<KeyDigest>{};
    };
    network.admit = [this](const MemberKey &key) { return admit(key); };
    network.log = config_.log;
    network.start = [this](const MemberLink &link) {
        return std::make_unique<DeviceSession>(link, devices_, config_.log,
                                               [this, peer = link.peer](const std::vector<gm_member_device> &list) { listed(peer, list); });
    };
    network_ = std::make_unique<MemberNetwork>(std::move(network), groups_);
}

Hub::~Hub() { network_.reset(); }

std::optional<MemberKey> Hub::paired_key() const {
    if (paired_) {
        for (const GroupDraft::Member &each : GroupDraft(*groups_.current()).members) {
            if (digest_of(each.key) == paired_->digest) {
                return each.key;
            }
        }
    }
    return std::nullopt;
}

void Hub::pair(const std::optional<Paired> &paired) {
    {
        const std::lock_guard lock(mutex_);
        const bool same = paired.has_value() == paired_.has_value() && (!paired || (paired->digest == paired_->digest && paired->label == paired_->label));
        paired_ = paired;
        update();
        if (same) {
            return;
        }
    }
    network_->look_now();
}

void Hub::choose(const HubChoices &choices) {
    const std::lock_guard lock(mutex_);
    choices_ = choices;
    update();
}

bool Hub::connected() const {
    std::optional<MemberKey> key;
    {
        const std::lock_guard lock(mutex_);
        key = paired_key();
    }
    const std::vector<MemberKey> all = network_->connected();
    return key && std::find(all.begin(), all.end(), *key) != all.end();
}

bool Hub::admit(const MemberKey &key) {
    const std::lock_guard lock(mutex_);
    if (!paired_ || digest_of(key) != paired_->digest) {
        return false;
    }
    const gm_status status = edit_group(groups_, config_.identity, [&](GroupDraft &draft) {
        if (draft.find(key) == nullptr) {
            draft.members.push_back({key, GM_GROUP_MEMBER, paired_->label});
        }
    });
    if (status != GM_OK && config_.log) {
        config_.log(std::string("the paired computer could not be added to the group: ") + gm_status_string(status));
    }
    return status == GM_OK;
}

void Hub::listed(const MemberKey &key, const std::vector<gm_member_device> &devices) {
    const std::lock_guard lock(mutex_);
    lists_[key] = devices;
    update();
}

void Hub::update() {
    const auto key = paired_key();
    const gm_status status = edit_group(groups_, config_.identity, [&](GroupDraft &draft) {
        for (const GroupDraft::Member &each : std::vector<GroupDraft::Member>(draft.members)) {
            if (each.key != own_ && each.key != key) {
                draft.remove(each.key);
            }
        }
        if (key) {
            draft.find(*key)->label = paired_->label;
            const auto list = lists_.find(*key);
            set_routes(draft, own_, devices_, *key, list == lists_.end() ? std::nullopt : std::optional(list->second), choices_);
        } else {
            draft.routes.clear();
        }
    });
    require(status, "changing the group");
}

}
