// Uses a new temporary folder, never the current user's real pairing.

#include "group_store.h"
#include "pairing_store.h"

#include <algorithm>
#include <exception>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace ghostmedia::win;
namespace fs = std::filesystem;

constexpr char kServerId[] = "01234567-89ab-cdef-0123-456789abcdef";
constexpr char kOtherServerId[] = "11234567-89ab-cdef-0123-456789abcdef";

int failures = 0;

void check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

template <typename Action>
bool throws(Action action) {
    try {
        action();
    } catch (const std::exception &) {
        return true;
    }
    return false;
}

std::vector<char> read_file(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path &path, const std::vector<char> &data) {
    std::ofstream(path, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

SpkiDigest make_digest(uint8_t first) {
    SpkiDigest digest{};
    for (size_t index = 0u; index < digest.size(); ++index) {
        digest[index] = static_cast<uint8_t>(first + index * 7u);
    }
    return digest;
}

void test_peer_ids() {
    const SpkiDigest digest = make_digest(3u);
    const std::string id = encode_peer_id(digest);
    check(id.size() == 52u, "a peer ID has 52 characters");
    check(decode_peer_id(id) == digest, "a peer ID decodes to its digest");

    std::string pasted = " \r\n";
    for (size_t index = 0u; index < id.size(); ++index) {
        pasted += index % 4u == 0u ? " " : "";
        pasted += static_cast<char>(std::toupper(static_cast<unsigned char>(id[index])));
    }
    check(decode_peer_id(pasted + "\n") == digest, "spacing and letter case are ignored");

    check(!decode_peer_id(""), "an empty ID is rejected");
    check(!decode_peer_id(id.substr(1u)), "a short ID is rejected");
    check(!decode_peer_id(id + "a"), "a long ID is rejected");
    check(!decode_peer_id("1" + id.substr(1u)), "a letter outside the alphabet is rejected");
    check(!decode_peer_id(std::string(51u, 'a') + "b"), "stray bits in the last letter are rejected");
}

void test_identity(const fs::path &folder) {
    const PairingStore store(folder);
    const RuntimeIdentity first = store.load_or_create_identity();
    const RuntimeIdentity second = store.load_or_create_identity();
    check(identity_digest(first.get()) == identity_digest(second.get()), "the identity survives a restart");

    std::vector<uint8_t> key(256u);
    size_t size = 0u;
    check(gm_runtime_identity_private_key_pkcs8(first.get(), gm_mut_bytes{key.data(), key.size()}, &size) == GM_OK,
          "the test can read the key");
    const std::vector<char> saved = read_file(folder / "identity.bin");
    // The last 32 bytes of the encoding are the secret itself.
    check(size > 32u && std::search(saved.begin(), saved.end(), key.begin() + static_cast<ptrdiff_t>(size - 32u),
                                    key.begin() + static_cast<ptrdiff_t>(size), [](char left, uint8_t right) {
                                        return static_cast<uint8_t>(left) == right;
                                    }) == saved.end(),
          "the saved key is encrypted");

    std::vector<char> damaged = saved;
    damaged[damaged.size() / 2u] ^= 1;
    write_file(folder / "identity.bin", damaged);
    check(throws([&] { (void)store.load_or_create_identity(); }), "a damaged identity is an error");
    check(read_file(folder / "identity.bin") == damaged, "a damaged identity is not replaced");
}

void test_identity_race(const fs::path &folder) {
    std::vector<SpkiDigest> digests(8u);
    std::vector<std::thread> threads;
    for (SpkiDigest &digest : digests) {
        threads.emplace_back([&] {
            try {
                digest = identity_digest(PairingStore(folder).load_or_create_identity().get());
            } catch (const std::exception &error) {
                std::cerr << error.what() << '\n';
            }
        });
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    check(digests.front() != SpkiDigest{} &&
              std::all_of(digests.begin(), digests.end(), [&](const auto &digest) { return digest == digests[0]; }),
          "simultaneous first starts agree on one identity");
}

void test_pairing(const fs::path &folder) {
    const PairingStore store(folder);
    const SpkiDigest mac = make_digest(1u);
    const SpkiDigest other = make_digest(2u);
    check(!store.server() && !store.may_connect(mac), "nothing is trusted at first");
    check(!store.accept_server_id(mac, kServerId), "an unpaired server's ID is not accepted");
    check(throws([&] { store.approve(mac, "two\nlines"); }) && !store.server(), "a bad label is not saved");

    store.approve(mac, "My Mac");
    const std::optional<PairedServer> paired = PairingStore(folder).server();
    check(paired && paired->digest == mac && paired->label == "My Mac" && paired->approved_at > 0 &&
              paired->permissions == GM_TRUST_PERMISSION_CONNECT,
          "the pairing is saved with only the connect permission");
    check(store.may_connect(mac) && !store.may_connect(other), "only the paired server is trusted");

    check(store.accept_server_id(mac, kServerId), "the first server ID is remembered");
    check(store.accept_server_id(mac, kServerId), "the same server ID is accepted again");
    check(!store.accept_server_id(mac, kOtherServerId), "a changed server ID is rejected");
    check(!store.accept_server_id(other, kServerId), "another server's ID is rejected");

    store.approve(mac, "My Mac");
    check(store.accept_server_id(mac, kOtherServerId), "pairing again accepts a new server ID");

    // One protected file cannot be passed off as another.
    write_file(folder / "paired-server.bin", read_file(folder / "paired-server-id.bin"));
    check(throws([&] { (void)store.server(); }), "a swapped file is an error");

    store.approve(other, "Other");
    check(!store.may_connect(mac) && store.may_connect(other), "a new pairing replaces the old one");
    store.forget();
    store.forget();
    check(!store.server() && !store.may_connect(other), "a forgotten server is not trusted");
    check(!store.accept_server_id(other, kServerId) && !store.server(), "a late server ID does not restore trust");
    check(std::none_of(fs::directory_iterator(folder), fs::directory_iterator(),
                       [](const auto &entry) { return entry.path().extension() == ".tmp"; }),
          "no temporary files remain");
}

MemberKey key_of(const gm_runtime_identity *identity) {
    MemberKey key{};
    check(gm_runtime_identity_public_key(identity, {key.data(), key.size()}) == GM_OK, "a public key");
    return key;
}

void test_group(const fs::path &folder) {
    const RuntimeIdentity hub = PairingStore(folder).load_or_create_identity();
    const RuntimeIdentity other = PairingStore(folder / "other").load_or_create_identity();
    const RuntimeIdentity third = PairingStore(folder / "third").load_or_create_identity();
    const MemberKey hub_key = key_of(hub.get()), other_key = key_of(other.get()), third_key = key_of(third.get());
    const GroupStore store(folder);
    check(store.load().empty(), "no group at first");
    const auto save = [&](const std::vector<SignedGroup::Ptr> &terms) { return store.save(terms); };

    const SignedGroup::Ptr first = new_group(hub.get(), "PC");
    check(store.save({first}), "a new group is saved");
    const uint64_t speakers = store.device_id("speakers");
    {
        GroupHolder holder(store.load(), save);
        check(holder.current() && holder.current()->bytes() == first->bytes(), "and read again");
        check(edit_group(holder, hub.get(), [](GroupDraft &) {}) == GM_OK && holder.current()->config().revision == 1u, "no change makes no revision");
        check(edit_group(holder, hub.get(), [&](GroupDraft &draft) {
                  draft.members.push_back({other_key, GM_GROUP_BACKUP, "Mac"});
                  draft.members.push_back({third_key, GM_GROUP_MEMBER, "Laptop"});
                  draft.add_route({GM_GROUP_SOUND, hub_key, other_key, speakers, 77u});
                  draft.add_route({GM_GROUP_SOUND, hub_key, other_key, speakers, 77u});
                  draft.add_route({GM_GROUP_INPUT, hub_key, third_key, 0u, 0u});
                  draft.add_route({GM_GROUP_CLIPBOARD, hub_key, {}, 0u, 0u});
                  draft.places.push_back({hub_key, third_key, GM_INPUT_EDGE_LEFT, 1u, 1u, 0});
              }) == GM_OK, "computers and routes are added");
        check(throws([&] { (void)edit_group(holder, hub.get(), [&](GroupDraft &draft) { draft.members[0].label = ""; }); }), "an invalid change throws");
        check(throws([&] { (void)edit_group(holder, other.get(), [&](GroupDraft &draft) { draft.members[0].label = "x"; }); }), "only the hub may sign");
        check(holder.current()->config().revision == 2u, "neither changes anything");
    }
    {
        GroupHolder holder(store.load(), save);
        const gm_group_config &config = holder.current()->config();
        check(config.revision == 2u && config.member_count == 3u && config.route_count == 3u && config.place_count == 1u, "the change was saved");
        const gm_group_route wanted{GM_GROUP_SOUND, holder.current()->place_of(hub_key), holder.current()->place_of(other_key), speakers, 77u};
        check(gm_group_allows(&config, &wanted) != 0u, "the route names the right computers");
        check(edit_group(holder, hub.get(), [&](GroupDraft &draft) {
                  draft.remove(third_key);
                  draft.remove(hub_key);
              }) == GM_OK, "a computer is removed");
        check(holder.current()->config().member_count == 2u && holder.current()->config().route_count == 2u && holder.current()->config().place_count == 0u,
              "with its routes and its place, but never the hub");
    }
    {
        // Nothing may be used or passed on that was not saved.
        GroupHolder holder(store.load(), [](const std::vector<SignedGroup::Ptr> &) { return false; });
        check(edit_group(holder, hub.get(), [](GroupDraft &draft) { draft.members[0].label = "New"; }) == GM_INTERNAL, "a failed save is reported");
        check(holder.current()->config().revision == 3u && store.load().back()->config().revision == 3u, "and changes nothing");
    }
    {
        // The backup takes over. Both terms are kept, for members that were away.
        GroupHolder holder(store.load(), save);
        const SignedGroup::Ptr before = holder.current();
        std::vector<gm_group_member> members(before->config().members, before->config().members + before->config().member_count);
        for (gm_group_member &member : members) {
            member.role = std::equal(other_key.begin(), other_key.end(), member.public_key) ? GM_GROUP_HUB : GM_GROUP_MEMBER;
        }
        gm_group_config next = before->config();
        next.term = 2u;
        next.revision = 1u;
        next.members = members.data();
        next.route_count = 0u;
        check(holder.offer(SignedGroup::sign(next, other.get())) == GM_OK, "a takeover is accepted");
        const GroupHolder again(store.load(), save);
        check(again.current()->config().term == 2u && again.find(1u, 0u) && again.find(1u, 0u)->bytes() == before->bytes(), "both terms are saved");
    }

    const GroupStore same(folder);
    const uint64_t camera = same.device_id("camera");
    check(speakers != 0u && camera != 0u && camera != speakers && same.device_id("speakers") == speakers && store.device_id("camera") == camera,
          "device IDs stay the same");
    check(throws([&] { (void)store.device_id("two\nlines"); }), "a device name has one line");

    std::vector<char> bytes = read_file(folder / "group.bin");
    bytes[bytes.size() / 2u] ^= 1;
    write_file(folder / "group.bin", bytes);
    check(throws([&] { (void)store.load(); }), "a damaged group is an error, not a new start");
    store.forget();
    check(store.load().empty(), "a group can be forgotten");
}

}

int main() {
    std::array<uint8_t, 8> random{};
    if (gm_runtime_random_bytes(gm_mut_bytes{random.data(), random.size()}) != GM_OK) {
        return 1;
    }
    std::string name = "ghostmedia-pairing-test-";
    for (const uint8_t value : random) {
        name += std::to_string(value) + "-";
    }
    const fs::path folder = fs::temp_directory_path() / name;
    try {
        test_peer_ids();
        test_identity(folder / "identity");
        test_identity_race(folder / "race");
        test_pairing(folder / "pairing");
        test_group(folder / "group");
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    return failures == 0 ? 0 : 1;
}
