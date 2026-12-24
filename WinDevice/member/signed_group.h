#pragma once

#include <ghostmedia/gm_core.h>
#include <ghostmedia/gm_runtime.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace ghostmedia::win {

using MemberKey = std::array<uint8_t, GM_GROUP_KEY_BYTES>;
using KeyDigest = std::array<uint8_t, GM_SPKI_DIGEST_BYTES>; // What a pairing stores.
using GroupSignature = std::array<uint8_t, GM_GROUP_SIGNATURE_BYTES>;

// A group configuration whose signature has been checked. It never changes.
class SignedGroup {
public:
    using Ptr = std::shared_ptr<const SignedGroup>;

    // Returns nothing if the bytes or the signature are not valid.
    static Ptr read(std::vector<uint8_t> bytes, const GroupSignature &signature);
    // Sorts and signs it. Throws if it is not valid, or if this identity is not its hub.
    static Ptr sign(gm_group_config config, const gm_runtime_identity *identity);

    const gm_group_config &config() const { return config_; }
    const gm_member_group &version() const { return version_; }
    const std::vector<uint8_t> &bytes() const { return bytes_; }
    const GroupSignature &signature() const { return signature_; }
    uint32_t place_of(const MemberKey &key) const { return gm_group_find(&config_, {key.data(), key.size()}); }

    SignedGroup(const SignedGroup &) = delete;
    SignedGroup &operator=(const SignedGroup &) = delete;

private:
    SignedGroup() = default;

    std::vector<uint8_t> bytes_;
    GroupSignature signature_{};
    std::vector<gm_group_member> members_;
    std::vector<gm_group_route> routes_;
    std::vector<gm_group_place> places_;
    gm_group_config config_{};
    gm_member_group version_{};
};

// The configuration that this computer has applied, and the last one of each earlier term, for
// members that missed a takeover. Any thread may use it.
class GroupHolder {
public:
    // Gets the last configuration of every term, oldest first, and returns once they are stored
    // durably. Nothing changes here, and nobody else hears of the new one, before that.
    using Save = std::function<bool(const std::vector<SignedGroup::Ptr> &)>;

    explicit GroupHolder(SignedGroup::Ptr group = nullptr);
    // What was saved, oldest first. The last one is the present one.
    GroupHolder(const std::vector<SignedGroup::Ptr> &terms, Save save);

    SignedGroup::Ptr current() const;
    // Revision 0 stands for the last one of the term. Nothing if it is not here any more.
    SignedGroup::Ptr find(uint32_t term, uint32_t revision) const;

    // GM_OK also if it is the present one. GM_UNAUTHORIZED if its hub had no right to it.
    // GM_INTERNAL if it could not be saved.
    gm_status offer(const SignedGroup::Ptr &next);
    // For a computer without a group: hub is the one that its user chose.
    gm_status join(const SignedGroup::Ptr &first, const MemberKey &hub);

private:
    gm_status take(const SignedGroup::Ptr &next);

    const Save save_;
    mutable std::mutex mutex_;
    SignedGroup::Ptr current_;
    std::map<uint32_t, SignedGroup::Ptr> terms_;
};

}
