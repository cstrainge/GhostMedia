#include "group_store.h"

#include "pairing_store.h"

#include "protected_file.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kGroupFile[] = L"group.bin";
constexpr wchar_t kDevicesFile[] = L"devices.bin";
constexpr wchar_t kApprovalsFile[] = L"approvals.bin";
constexpr char kApprovalsFormat[] = "ghostmedia-approvals-1";
constexpr char kGroupFormat[4] = {'G', 'M', 'S', '1'};
constexpr char kDevicesFormat[] = "ghostmedia-devices-1\n";

void require(gm_status status, const char *operation) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(operation) + " failed: " + gm_status_string(status));
    }
}

MemberKey key_at(const gm_group_config &config, uint32_t place) {
    MemberKey key{};
    if (place < config.member_count) {
        std::copy_n(config.members[place].public_key, key.size(), key.begin());
    }
    return key;
}

SignedGroup::Ptr sign(const GroupDraft &draft, const uint8_t *group_id, uint32_t term, uint32_t revision, const gm_runtime_identity *identity) {
    const auto place_of = [&](const MemberKey &key) {
        const auto found = std::find_if(draft.members.begin(), draft.members.end(), [&](const GroupDraft::Member &each) { return each.key == key; });
        if (found == draft.members.end()) {
            throw std::invalid_argument("a route or place names a computer that is not in the group");
        }
        return static_cast<uint32_t>(found - draft.members.begin());
    };
    std::vector<gm_group_member> members;
    for (const GroupDraft::Member &each : draft.members) {
        gm_group_member member{};
        std::copy(each.key.begin(), each.key.end(), member.public_key);
        member.role = each.role;
        if (each.label.size() > GM_GROUP_LABEL_BYTES) {
            throw std::invalid_argument("a computer's name is too long");
        }
        std::copy(each.label.begin(), each.label.end(), member.label);
        members.push_back(member);
    }
    std::vector<gm_group_route> routes;
    for (const GroupDraft::Route &each : draft.routes) {
        const uint32_t to = each.kind == GM_GROUP_CLIPBOARD ? GM_GROUP_NOBODY : place_of(each.to);
        routes.push_back({each.kind, place_of(each.from), to, each.from_device, each.to_device});
    }
    std::vector<gm_group_place> places;
    for (const GroupDraft::Place &each : draft.places) {
        places.push_back({place_of(each.member), place_of(each.other), each.edge, each.monitor, each.other_monitor, each.offset});
    }
    gm_group_config config{};
    config.struct_size = sizeof(config);
    config.abi_version = GM_ABI_VERSION;
    std::copy_n(group_id, sizeof(config.group_id), config.group_id);
    config.term = term;
    config.revision = revision;
    config.members = members.data();
    config.member_count = members.size();
    config.routes = routes.data();
    config.route_count = routes.size();
    config.places = places.data();
    config.place_count = places.size();
    return SignedGroup::sign(config, identity);
}

}

GroupStore::GroupStore(std::filesystem::path directory) : directory_(std::move(directory)) {}

GroupStore GroupStore::for_current_user() { return GroupStore(user_folder()); }

// GMS1, then for each one its size in 4 bytes, its signature and its bytes.
std::vector<SignedGroup::Ptr> GroupStore::load() const {
    std::vector<uint8_t> data;
    std::vector<SignedGroup::Ptr> terms;
    if (!read_protected(directory_ / kGroupFile, data)) {
        return terms;
    }
    const auto damaged = [] { return std::runtime_error("the saved group is damaged"); };
    size_t at = sizeof(kGroupFormat);
    if (data.size() < at || std::memcmp(data.data(), kGroupFormat, at) != 0) {
        throw damaged();
    }
    while (at < data.size()) {
        GroupSignature signature{};
        if (data.size() - at < 4u + signature.size()) {
            throw damaged();
        }
        size_t size = 0u;
        for (int index = 0; index < 4; ++index) {
            size = size << 8u | data[at++];
        }
        std::copy_n(data.begin() + static_cast<ptrdiff_t>(at), signature.size(), signature.begin());
        at += signature.size();
        if (data.size() - at < size) {
            throw damaged();
        }
        const auto begin = data.begin() + static_cast<ptrdiff_t>(at);
        const SignedGroup::Ptr group = SignedGroup::read({begin, begin + static_cast<ptrdiff_t>(size)}, signature);
        if (!group || (!terms.empty() && terms.back()->config().term >= group->config().term)) {
            throw damaged();
        }
        terms.push_back(group);
        at += size;
    }
    if (terms.empty()) {
        throw damaged();
    }
    return terms;
}

bool GroupStore::save(const std::vector<SignedGroup::Ptr> &terms) const {
    std::vector<uint8_t> data(std::begin(kGroupFormat), std::end(kGroupFormat));
    for (const SignedGroup::Ptr &each : terms) {
        const size_t size = each->bytes().size();
        for (int shift = 24; shift >= 0; shift -= 8) {
            data.push_back(static_cast<uint8_t>(size >> shift));
        }
        data.insert(data.end(), each->signature().begin(), each->signature().end());
        data.insert(data.end(), each->bytes().begin(), each->bytes().end());
    }
    try {
        return write_protected(directory_ / kGroupFile, {data.data(), data.size()}, true);
    } catch (const std::exception &) {
        return false;
    }
}

void GroupStore::forget() const { remove_file(directory_ / kGroupFile); }

// One line for each: its ID, a number with a bit for each thing that it starts with, its label.
std::vector<Approval> GroupStore::approvals() const {
    std::vector<uint8_t> data;
    std::vector<Approval> all;
    if (!read_protected(directory_ / kApprovalsFile, data)) {
        return all;
    }
    std::istringstream text(std::string(data.begin(), data.end()));
    std::string line;
    const auto damaged = [] { return std::runtime_error("the saved approvals are damaged"); };
    if (!std::getline(text, line) || line != kApprovalsFormat) {
        throw damaged();
    }
    while (std::getline(text, line)) {
        std::istringstream fields(line);
        std::string id;
        unsigned bits = 0u;
        Approval each;
        if (!(fields >> id >> bits) || fields.get() != ' ' || !std::getline(fields, each.label) || bits > 15u) {
            throw damaged();
        }
        const auto digest = decode_peer_id(id);
        if (!digest) {
            throw damaged();
        }
        each.digest = *digest;
        each.upgrade = (bits & 1u) != 0u;
        each.control_other = (bits & 2u) != 0u;
        each.controlled = (bits & 4u) != 0u;
        each.clipboard = (bits & 8u) != 0u;
        all.push_back(std::move(each));
    }
    return all;
}

void GroupStore::save_approvals(const std::vector<Approval> &approvals) const {
    std::ostringstream text;
    text << kApprovalsFormat << '\n';
    for (const Approval &each : approvals) {
        if (each.label.empty() || each.label.size() > GM_GROUP_LABEL_BYTES || each.label.find_first_of("\r\n") != std::string::npos) {
            throw std::invalid_argument("an approved computer needs a one-line name");
        }
        const unsigned bits = (each.upgrade ? 1u : 0u) | (each.control_other ? 2u : 0u) | (each.controlled ? 4u : 0u) | (each.clipboard ? 8u : 0u);
        text << encode_peer_id(each.digest) << ' ' << bits << ' ' << each.label << '\n';
    }
    const std::string all = text.str();
    (void)write_protected(directory_ / kApprovalsFile, {reinterpret_cast<const uint8_t *>(all.data()), all.size()}, true);
}

// One line for each device: its ID, a space, its name.
uint64_t GroupStore::device_id(const std::string &name) const {
    if (name.empty() || name.find('\n') != std::string::npos) {
        throw std::invalid_argument("a device needs a one-line name");
    }
    const std::lock_guard lock(mutex_);
    std::vector<uint8_t> data;
    std::string text = kDevicesFormat;
    const std::string format = text;
    if (read_protected(directory_ / kDevicesFile, data)) {
        text.assign(data.begin(), data.end());
        if (text.compare(0u, format.size(), format) != 0) {
            throw std::runtime_error("the saved device list is damaged");
        }
        for (size_t at = format.size(); at < text.size();) {
            const size_t space = text.find(' ', at), end = text.find('\n', at);
            if (space == std::string::npos || end == std::string::npos || space > end) {
                throw std::runtime_error("the saved device list is damaged");
            }
            if (text.compare(space + 1u, end - space - 1u, name) == 0) {
                const uint64_t id = std::stoull(text.substr(at, space - at));
                if (id != 0u) {
                    return id;
                }
                throw std::runtime_error("the saved device list is damaged");
            }
            at = end + 1u;
        }
    }
    uint64_t id = 0u;
    while (id == 0u) {
        require(gm_runtime_random_bytes({reinterpret_cast<uint8_t *>(&id), sizeof(id)}), "making a device ID");
    }
    text += std::to_string(id) + " " + name + "\n";
    (void)write_protected(directory_ / kDevicesFile, {reinterpret_cast<const uint8_t *>(text.data()), text.size()}, true);
    return id;
}

GroupDraft::GroupDraft(const SignedGroup &group) {
    const gm_group_config &config = group.config();
    for (size_t index = 0u; index < config.member_count; ++index) {
        members.push_back({key_at(config, static_cast<uint32_t>(index)), config.members[index].role, config.members[index].label});
    }
    for (size_t index = 0u; index < config.route_count; ++index) {
        const gm_group_route &route = config.routes[index];
        routes.push_back({route.kind, key_at(config, route.from), key_at(config, route.to), route.from_device, route.to_device});
    }
    for (size_t index = 0u; index < config.place_count; ++index) {
        const gm_group_place &place = config.places[index];
        places.push_back({key_at(config, place.member), key_at(config, place.other), place.edge, place.monitor, place.other_monitor, place.offset});
    }
}

GroupDraft::Member *GroupDraft::find(const MemberKey &key) {
    const auto found = std::find_if(members.begin(), members.end(), [&](const Member &each) { return each.key == key; });
    return found == members.end() ? nullptr : &*found;
}

void GroupDraft::add_route(const Route &route) {
    if (std::find(routes.begin(), routes.end(), route) == routes.end()) {
        routes.push_back(route);
    }
}

void GroupDraft::remove(const MemberKey &key) {
    const Member *member = find(key);
    if (member == nullptr || member->role == GM_GROUP_HUB) {
        return;
    }
    std::erase_if(members, [&](const Member &each) { return each.key == key; });
    std::erase_if(routes, [&](const Route &each) { return each.from == key || each.to == key; });
    std::erase_if(places, [&](const Place &each) { return each.member == key || each.other == key; });
}

SignedGroup::Ptr new_group(const gm_runtime_identity *identity, const std::string &label) {
    std::array<uint8_t, GM_GROUP_ID_BYTES> id{};
    require(gm_runtime_random_bytes({id.data(), id.size()}), "making a group ID");
    gm_group_member hub{};
    hub.role = GM_GROUP_HUB;
    require(gm_runtime_identity_public_key(identity, {hub.public_key, sizeof(hub.public_key)}), "reading the own key");
    if (label.size() > GM_GROUP_LABEL_BYTES) {
        throw std::invalid_argument("a computer's name is too long");
    }
    std::copy(label.begin(), label.end(), hub.label);
    gm_group_config config{};
    config.struct_size = sizeof(config);
    config.abi_version = GM_ABI_VERSION;
    std::copy(id.begin(), id.end(), config.group_id);
    config.term = 1u;
    config.revision = 1u;
    config.members = &hub;
    config.member_count = 1u;
    return SignedGroup::sign(config, identity);
}

gm_status edit_group(GroupHolder &holder, const gm_runtime_identity *identity, const std::function<void(GroupDraft &)> &change) {
    const SignedGroup::Ptr current = holder.current();
    if (!current) {
        return GM_STATE_CONFLICT;
    }
    const gm_group_config &config = current->config();
    GroupDraft draft(*current);
    change(draft);
    // Signed under the present number first, only to see whether anything is different.
    if (sign(draft, config.group_id, config.term, config.revision, identity)->bytes() == current->bytes()) {
        return GM_OK;
    }
    return holder.offer(sign(draft, config.group_id, config.term, config.revision + 1u, identity));
}

gm_status take_over(GroupHolder &holder, const gm_runtime_identity *identity) {
    const SignedGroup::Ptr current = holder.current();
    if (!current) {
        return GM_STATE_CONFLICT;
    }
    GroupDraft draft(*current);
    for (GroupDraft::Member &each : draft.members) {
        each.role = each.role == GM_GROUP_BACKUP ? GM_GROUP_HUB : GM_GROUP_MEMBER;
    }
    return holder.offer(sign(draft, current->config().group_id, current->config().term + 1u, 1u, identity));
}

}
