#include "signed_group.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace ghostmedia::win {
namespace {

void require(gm_status status, const char *what) {
    if (status != GM_OK) {
        throw std::runtime_error(std::string(what) + ": " + gm_status_string(status));
    }
}

}

SignedGroup::Ptr SignedGroup::read(std::vector<uint8_t> bytes, const GroupSignature &signature) {
    const gm_bytes input{bytes.data(), bytes.size()};
    if (gm_runtime_group_verify(input, {signature.data(), signature.size()}) != GM_OK) {
        return nullptr;
    }
    const std::shared_ptr<SignedGroup> group(new SignedGroup());
    gm_group_config &config = group->config_;
    config.struct_size = sizeof(config);
    config.abi_version = GM_ABI_VERSION;
    gm_status status = gm_group_decode(input, &config); // Gives the counts.
    if (status == GM_BUFFER_TOO_SMALL) {
        group->members_.resize(config.member_count);
        group->routes_.resize(config.route_count);
        group->places_.resize(config.place_count);
        config.members = group->members_.data();
        config.routes = group->routes_.data();
        config.places = group->places_.data();
        status = gm_group_decode(input, &config);
    }
    if (status != GM_OK) {
        return nullptr;
    }
    if (gm_group_version(input, &group->version_) != GM_OK) {
        return nullptr;
    }
    group->bytes_ = std::move(bytes);
    group->signature_ = signature;
    return group;
}

SignedGroup::Ptr SignedGroup::sign(gm_group_config config, const gm_runtime_identity *identity) {
    require(gm_group_sort(&config), "sorting the configuration");
    size_t size = 0u;
    (void)gm_group_encode(&config, {nullptr, 0u}, &size);
    std::vector<uint8_t> bytes(size);
    require(gm_group_encode(&config, {bytes.data(), bytes.size()}, &size), "writing the configuration");
    GroupSignature signature{};
    require(gm_runtime_group_sign(identity, {bytes.data(), bytes.size()}, {signature.data(), signature.size()}), "signing the configuration");
    Ptr group = read(std::move(bytes), signature);
    if (!group) {
        throw std::runtime_error("the signed configuration cannot be read back");
    }
    return group;
}

GroupHolder::GroupHolder(SignedGroup::Ptr group) : current_(std::move(group)) {
    if (current_) {
        terms_[current_->config().term] = current_;
    }
}

GroupHolder::GroupHolder(const std::vector<SignedGroup::Ptr> &terms, Save save) : save_(std::move(save)) {
    for (const SignedGroup::Ptr &each : terms) {
        terms_[each->config().term] = each;
    }
    if (!terms_.empty()) {
        current_ = terms_.rbegin()->second;
    }
}

gm_status GroupHolder::take(const SignedGroup::Ptr &next) {
    std::map<uint32_t, SignedGroup::Ptr> terms = terms_;
    terms[next->config().term] = next;
    if (save_) {
        std::vector<SignedGroup::Ptr> list;
        for (const auto &[term, group] : terms) {
            list.push_back(group);
        }
        if (!save_(list)) {
            return GM_INTERNAL;
        }
    }
    terms_ = std::move(terms);
    current_ = next;
    return GM_OK;
}

SignedGroup::Ptr GroupHolder::current() const {
    const std::lock_guard lock(mutex_);
    return current_;
}

SignedGroup::Ptr GroupHolder::find(uint32_t term, uint32_t revision) const {
    const std::lock_guard lock(mutex_);
    const auto found = terms_.find(term);
    return found != terms_.end() && (revision == 0u || found->second->config().revision == revision) ? found->second : nullptr;
}

gm_status GroupHolder::offer(const SignedGroup::Ptr &next) {
    const std::lock_guard lock(mutex_);
    if (!next || !current_) {
        return GM_BAD_ARGUMENT;
    }
    if (next->bytes() == current_->bytes()) {
        return GM_OK;
    }
    const gm_status status = gm_group_check_next(&current_->config(), &next->config());
    return status == GM_OK ? take(next) : status;
}

gm_status GroupHolder::join(const SignedGroup::Ptr &first, const MemberKey &hub) {
    const std::lock_guard lock(mutex_);
    if (!first || current_) {
        return GM_BAD_ARGUMENT;
    }
    if (first->place_of(hub) != gm_group_hub(&first->config())) {
        return GM_UNAUTHORIZED;
    }
    return take(first);
}

}
