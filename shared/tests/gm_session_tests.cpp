#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;
constexpr uint64_t kSecond = 1000000000u;
constexpr uint32_t A = 0u, B = 1u, C = 2u; // Places in the configuration. A is the hub.

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

struct Group {
    std::vector<gm_group_member> members;
    std::vector<gm_group_route> routes;
    gm_group_config config{};
    gm_member_group version{};

    Group(uint32_t revision, uint32_t count, std::vector<gm_group_route> with) : routes(std::move(with)) {
        for (uint32_t index = 0u; index < count; ++index) {
            gm_group_member member{};
            std::memset(member.public_key, static_cast<int>(index + 1u), sizeof(member.public_key));
            member.role = index == A ? GM_GROUP_HUB : GM_GROUP_MEMBER;
            member.label[0] = static_cast<char>('A' + index);
            members.push_back(member);
        }
        config.struct_size = sizeof(config);
        config.abi_version = GM_ABI_VERSION;
        std::memset(config.group_id, 7, sizeof(config.group_id));
        config.term = 1u;
        config.revision = revision;
        config.members = members.data();
        config.member_count = members.size();
        config.routes = routes.data();
        config.route_count = routes.size();
        check(gm_group_sort(&config) == GM_OK && gm_group_validate(&config) == GM_OK, "the test's configuration is valid");
        std::memcpy(version.id, config.group_id, sizeof(version.id));
        version.term = 1u;
        version.revision = revision;
        std::memset(version.sha256, static_cast<int>(revision), sizeof(version.sha256));
    }
    Group(const Group &) = delete;
    Group &operator=(const Group &) = delete;
};

std::vector<gm_group_route> all_routes() {
    return {{GM_GROUP_SOUND, A, B, 10u, 20u},      {GM_GROUP_SOUND, B, A, 21u, 11u},      {GM_GROUP_MICROPHONE, B, A, 22u, 12u},
            {GM_GROUP_MICROPHONE, A, B, 13u, 23u}, {GM_GROUP_CAMERA, B, A, 24u, 14u},     {GM_GROUP_INPUT, A, B, 0u, 0u},
            {GM_GROUP_CLIPBOARD, A, GM_GROUP_NOBODY, 0u, 0u}, {GM_GROUP_CLIPBOARD, B, GM_GROUP_NOBODY, 0u, 0u}};
}

gm_member_message message(uint32_t form, uint32_t kind) {
    gm_member_message m{};
    m.struct_size = sizeof(m);
    m.abi_version = GM_ABI_VERSION;
    m.form = form;
    m.kind = kind;
    return m;
}

gm_member_message open_of(uint32_t kind, uint64_t from = 0u, uint64_t to = 0u) {
    gm_member_message m = message(GM_MEMBER_REQUEST, GM_MEMBER_STREAM_OPEN);
    m.stream_kind = kind;
    m.from_device = from;
    m.to_device = to;
    if (kind == GM_GROUP_CAMERA) {
        m.video.width = 1280u;
        m.video.height = 720u;
        m.video.frames_per_second = 30u;
    }
    return m;
}

gm_member_message about(uint32_t kind, uint32_t stream) {
    gm_member_message m = message(GM_MEMBER_REQUEST, kind);
    m.stream_id = stream;
    return m;
}

template <size_t N> void put(char (&field)[N], const char *text) {
    std::memset(field, 0, N);
    std::memcpy(field, text, std::min(std::strlen(text), N - 1u));
}

struct End {
    gm_session session{};
    const Group *group;
    std::deque<gm_member_message> to_answer; // Accepted, not answered yet.
    std::deque<gm_member_message> to_tell;   // About streams that a new configuration has ended.

    End(uint32_t place, uint32_t peer, bool opener, const Group *with) : group(with) {
        std::array<uint8_t, GM_GROUP_KEY_BYTES> own_key{};
        std::array<uint8_t, GM_GROUP_KEY_BYTES> peer_key{};
        own_key.fill(static_cast<uint8_t>(place + 1u));
        peer_key.fill(static_cast<uint8_t>(peer + 1u));
        session.struct_size = sizeof(session);
        check(gm_session_init(opener ? 1u : 0u, {own_key.data(), own_key.size()}, {peer_key.data(), peer_key.size()},
                              with == nullptr ? nullptr : &with->version, &session) == GM_OK,
              "a session begins");
    }

    const gm_group_config *config() const { return group == nullptr ? nullptr : &group->config; }
    gm_status send(uint64_t now, gm_member_message &m) { return gm_session_send(&session, config(), now, &m); }
    uint32_t receive(uint64_t now, const gm_member_message &m, gm_member_message &answer) {
        answer = message(0u, 0u);
        return gm_session_receive(&session, config(), now, &m, &answer);
    }
    gm_status apply(const Group &next) {
        std::array<gm_session_stream, GM_SESSION_MAX_STREAMS> ended{};
        uint32_t count = 0u;
        group = &next;
        const gm_status status = gm_session_apply_group(&session, &next.config, &next.version, ended.data(), &count);
        for (uint32_t index = 0u; index < count; ++index) {
            gm_member_message m = ended[index].ours != 0u ? about(GM_MEMBER_STREAM_CLOSE, 0u)
                                                          : message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_STREAM_STOPPED);
            m.stream_id = ended[index].id;
            put(m.reason, "no_route");
            to_tell.push_back(m);
        }
        return status;
    }
    gm_member_message changed() const {
        gm_member_message m = message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_GROUP_CHANGED);
        m.group = group->version;
        return m;
    }
};

// A result that suits the request.
gm_member_message result_for(const End &by, const gm_member_message &request) {
    gm_member_message m = message(GM_MEMBER_RESULT, request.kind);
    if (request.kind == GM_MEMBER_SESSION_HELLO) {
        m.has_group = 1u;
        m.group = by.group->version;
    } else if (request.kind == GM_MEMBER_STREAM_START) {
        const gm_session_stream *stream = gm_session_find(&by.session, request.stream_id);
        m.has_timestamp = stream != nullptr && stream->kind == GM_GROUP_MICROPHONE ? 1u : 0u;
        m.has_token = stream != nullptr && stream->kind >= GM_GROUP_CAMERA && by.session.opener == 0u ? 1u : 0u;
    }
    return m;
}

gm_member_message start_of(const End &by, const gm_session_stream &stream) {
    gm_member_message m = about(GM_MEMBER_STREAM_START, stream.id);
    m.has_timestamp = stream.kind == GM_GROUP_SOUND ? 1u : 0u;
    m.has_token = stream.kind >= GM_GROUP_CAMERA && by.session.opener == 0u ? 1u : 0u;
    return m;
}

// Sends one request and its answer at once. Returns the outcome at the other end.
uint32_t ask(End &from, End &to, gm_member_message m, uint64_t now, gm_member_message *got = nullptr) {
    gm_member_message answer = message(0u, 0u);
    if (from.send(now, m) != GM_OK) {
        return 0u;
    }
    const uint32_t outcome = to.receive(now, m, answer);
    if (outcome == GM_SESSION_ACT) {
        answer = result_for(to, m);
        check(to.send(now, answer) == GM_OK, "an accepted request is answered");
    }
    if (outcome == GM_SESSION_ACT || outcome == GM_SESSION_REFUSE) {
        gm_member_message unused = message(0u, 0u);
        const uint32_t back = from.receive(now, answer, unused);
        check(back == GM_SESSION_ACT || back == GM_SESSION_IGNORE || from.session.phase == GM_SESSION_CLOSED, "and the answer is taken");
    }
    if (got != nullptr) {
        *got = answer;
    }
    return outcome;
}

gm_member_message hello(const End &by) {
    gm_member_message m = message(GM_MEMBER_REQUEST, GM_MEMBER_SESSION_HELLO);
    m.has_group = by.group != nullptr ? 1u : 0u;
    m.group = by.group != nullptr ? by.group->version : gm_member_group{};
    return m;
}

void connect(End &opener, End &acceptor) {
    check(ask(opener, acceptor, hello(opener), 1u) == GM_SESSION_ACT, "hello");
    check(ask(opener, acceptor, message(GM_MEMBER_REQUEST, GM_MEMBER_TRANSPORT_BIND), 1u) == GM_SESSION_ACT, "bind");
    check(opener.session.phase == GM_SESSION_READY && acceptor.session.phase == GM_SESSION_READY, "both are ready");
}

bool same_streams(const End &one, const End &other) {
    size_t count = 0u;
    for (const gm_session_stream &s : one.session.streams) {
        if (s.id == 0u) {
            continue;
        }
        ++count;
        const gm_session_stream *t = gm_session_find(&other.session, s.id);
        if (t == nullptr || t->kind != s.kind || t->started != s.started || t->key_epoch != s.key_epoch || t->ours == s.ours ||
            t->from_device != s.from_device || t->to_device != s.to_device) {
            return false;
        }
    }
    return static_cast<size_t>(std::count_if(std::begin(other.session.streams), std::end(other.session.streams),
                                             [](const gm_session_stream &s) { return s.id != 0u; })) == count;
}

void test_streams() {
    const Group group(1u, 2u, all_routes());
    End a(A, B, true, &group), b(B, A, false, &group);
    gm_member_message early = open_of(GM_GROUP_SOUND, 10u, 20u);
    check(a.send(1u, early) == GM_STATE_CONFLICT, "nothing opens before the hello");
    connect(a, b);
    uint64_t now = kSecond;
    gm_member_message got = message(0u, 0u);
    check(ask(a, b, open_of(GM_GROUP_SOUND, 10u, 20u), now, &got) == GM_SESSION_ACT && got.stream_id == 1u, "the acceptor hands out 1");
    check(ask(b, a, open_of(GM_GROUP_SOUND, 21u, 11u), now, &got) == GM_SESSION_ACT && got.stream_id == 2u, "the opener hands out 2");
    check(ask(a, b, open_of(GM_GROUP_CAMERA, 24u, 14u), now, &got) == GM_SESSION_ACT && got.stream_id == 3u, "the user opens the camera");
    check(ask(a, b, open_of(GM_GROUP_INPUT), now, &got) == GM_SESSION_ACT && got.stream_id == 5u, "the opener opens the input");
    gm_member_message m = open_of(GM_GROUP_CLIPBOARD);
    check(b.send(now, m) == GM_STATE_CONFLICT, "the acceptor does not open the clipboard");
    m = open_of(GM_GROUP_SOUND, 10u, 20u);
    check(a.send(now, m) == GM_STATE_CONFLICT, "one stream for a pair of devices");
    m = open_of(GM_GROUP_SOUND, 10u, 21u);
    check(a.send(now, m) == GM_UNAUTHORIZED, "no route, no stream");
    m = open_of(GM_GROUP_CAMERA, 24u, 14u);
    check(b.send(now, m) == GM_UNAUTHORIZED, "the provider does not open the camera");
    m = about(GM_MEMBER_STREAM_START, 1u);
    check(b.send(now, m) == GM_STATE_CONFLICT, "only who opened it starts it");
    m = about(GM_MEMBER_STREAM_START, 1u);
    check(a.send(now, m) == GM_STATE_CONFLICT, "sound starts with a timestamp");
    m = about(GM_MEMBER_CAMERA_KEYFRAME, 3u);
    check(a.send(now, m) == GM_STATE_CONFLICT, "no picture before the start");
    for (const uint32_t id : {1u, 3u, 5u}) {
        check(ask(a, b, start_of(a, *gm_session_find(&a.session, id)), now) == GM_SESSION_ACT, "it starts");
    }
    check(ask(a, b, about(GM_MEMBER_CAMERA_KEYFRAME, 3u), now) == GM_SESSION_ACT, "a picture can be asked for");
    m = start_of(a, *gm_session_find(&a.session, 1u));
    check(a.send(now, m) == GM_STATE_CONFLICT, "sound starts once");
    check(ask(a, b, start_of(a, *gm_session_find(&a.session, 3u)), now) == GM_SESSION_ACT, "a camera may attach again");
    m = about(GM_MEMBER_STREAM_REKEY, 1u);
    m.key_epoch = 3u;
    check(a.send(now, m) == GM_STATE_CONFLICT, "keys follow one after another");
    m.key_epoch = 2u;
    check(b.send(now, m) == GM_STATE_CONFLICT, "only who sends the sound changes its key");
    check(ask(a, b, m, now) == GM_SESSION_ACT && gm_session_find(&b.session, 1u)->key_epoch == 2u, "the next key");
    m = message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_STREAM_STOPPED);
    m.stream_id = 3u;
    check(a.send(now, m) == GM_STATE_CONFLICT && b.send(now, m) == GM_OK, "only the other end tells that it stopped");
    check(a.receive(now, m, got) == GM_SESSION_ACT && a.receive(now, m, got) == GM_SESSION_IGNORE, "and it counts once");
    check(ask(a, b, about(GM_MEMBER_STREAM_CLOSE, 5u), now) == GM_SESSION_ACT && gm_session_find(&b.session, 5u) == nullptr, "closed");
    check(same_streams(a, b), "both know the same streams");
    check(ask(b, a, message(GM_MEMBER_REQUEST, GM_MEMBER_SESSION_CLOSE), now) == GM_SESSION_ACT && a.session.phase == GM_SESSION_CLOSED &&
              b.session.phase == GM_SESSION_CLOSED && b.session.problem == GM_SESSION_FINE,
          "either end may close the session");
}

// What a faulty or hostile member could send. The receiver must not depend on the sender's checks.
void test_received() {
    const Group group(1u, 2u, all_routes());
    const auto fresh = [&](auto act) {
        End a(A, B, true, &group), b(B, A, false, &group);
        connect(a, b);
        act(a, b);
    };
    gm_member_message got = message(0u, 0u);
    const auto refused = [&](End &b, gm_member_message m, const char *code) {
        m.id = b.session.peer.last_id + 1u;
        check(b.receive(kSecond, m, got) == GM_SESSION_REFUSE && std::string(got.error_code) == code && got.id == m.id, std::string("refused: ") + code);
    };
    fresh([&](End &, End &b) {
        refused(b, open_of(GM_GROUP_SOUND, 10u, 99u), "FORBIDDEN");
        refused(b, open_of(GM_GROUP_MICROPHONE, 13u, 23u), "FORBIDDEN");
        refused(b, about(GM_MEMBER_STREAM_START, 1u), "NOT_FOUND");
        refused(b, about(GM_MEMBER_STREAM_CLOSE, 1u), "NOT_FOUND");
        refused(b, hello(b), "STATE_CONFLICT");
    });
    fresh([&](End &a, End &b) {
        gm_member_message m = message(GM_MEMBER_REQUEST, GM_MEMBER_PING);
        m.id = b.session.peer.last_id;
        check(b.receive(kSecond, m, got) == GM_SESSION_CLOSE && b.session.problem == GM_SESSION_BROKE_RULES, "a number used twice");
        m = message(GM_MEMBER_RESULT, GM_MEMBER_PING);
        m.id = 9u;
        check(a.receive(kSecond, m, got) == GM_SESSION_CLOSE, "an answer that nobody asked for");
        check(a.receive(kSecond, m, got) == GM_SESSION_CLOSE && a.send(kSecond, m) == GM_STATE_CONFLICT, "and closed is closed");
    });
    fresh([&](End &a, End &b) {
        gm_member_message m = open_of(GM_GROUP_SOUND, 10u, 20u);
        check(a.send(kSecond, m) == GM_OK && gm_session_answered(&a.session, m.id) == GM_MEMBER_STREAM_OPEN, "asked");
        gm_member_message answer = message(GM_MEMBER_RESULT, GM_MEMBER_STREAM_OPEN);
        answer.id = m.id;
        answer.stream_id = 2u;
        check(a.receive(kSecond, answer, got) == GM_SESSION_CLOSE, "the acceptor's numbers are odd");
        check(b.receive(kSecond, m, got) == GM_SESSION_ACT, "accepted");
        m.id += 1u;
        check(b.receive(kSecond, m, got) == GM_SESSION_CLOSE, "a second request before the answer");
    });
    fresh([&](End &, End &b) {
        gm_member_message m = b.changed();
        m.group.sha256[0] ^= 1u;
        check(b.receive(kSecond, m, got) == GM_SESSION_CLOSE && b.session.problem == GM_SESSION_TWO_VERSIONS, "two contents for one version");
    });
    fresh([&](End &, End &b) {
        gm_member_message m = b.changed();
        m.group.id[0] ^= 1u;
        check(b.receive(kSecond, m, got) == GM_SESSION_CLOSE && b.session.problem == GM_SESSION_OTHER_GROUP, "another group");
    });
    fresh([&](End &, End &b) {
        gm_member_message m = message(GM_MEMBER_REQUEST, GM_MEMBER_PING);
        uint32_t taken = 0u;
        uint32_t outcome = GM_SESSION_ACT;
        while (outcome == GM_SESSION_ACT && taken < 100u) {
            m.id = b.session.peer.last_id + 1u;
            outcome = b.receive(kSecond, m, got);
            if (outcome == GM_SESSION_ACT) {
                ++taken;
                gm_member_message answer = result_for(b, m);
                check(b.send(kSecond, answer) == GM_OK, "a ping is answered");
            }
        }
        check(taken == 4u && outcome == GM_SESSION_REFUSE && std::string(got.error_code) == "LIMIT_EXCEEDED" && got.retryable == 1u, "four pings at once");
        m.id += 1u;
        check(b.receive(kSecond * 2u, m, got) == GM_SESSION_ACT, "another after a second");
        gm_member_message answer = result_for(b, m);
        check(b.send(kSecond * 2u, answer) == GM_OK, "answered too");
        m.id += 1u;
        check(b.receive(kSecond * 2u, m, got) == GM_SESSION_CLOSE && b.session.problem == GM_SESSION_TOO_MANY_REQUESTS, "a second excess within a minute");
    });
}

// The checks that only matter while something changes, or when the other end is at fault.
void test_moments() {
    const Group group(1u, 2u, all_routes()), next(2u, 2u, all_routes()), without(2u, 2u, {{GM_GROUP_SOUND, A, B, 10u, 20u}});
    gm_member_message got = message(0u, 0u);
    const auto with_camera = [&](auto act) {
        End a(A, B, true, &group), b(B, A, false, &group);
        connect(a, b);
        check(ask(a, b, open_of(GM_GROUP_CAMERA, 24u, 14u), kSecond) == GM_SESSION_ACT, "a camera");
        act(a, b);
    };
    with_camera([&](End &a, End &b) {
        gm_member_message m = start_of(a, *gm_session_find(&a.session, 1u));
        m.has_token = 1u;
        check(a.send(kSecond, m) == GM_STATE_CONFLICT, "the opener has no token to give");
        m.has_token = 0u;
        check(a.send(kSecond, m) == GM_OK && b.receive(kSecond, m, got) == GM_SESSION_ACT, "it asks for one");
        gm_member_message answer = message(GM_MEMBER_RESULT, GM_MEMBER_STREAM_START);
        check(b.send(kSecond, answer) == GM_BAD_ARGUMENT, "and the acceptor must give it");
        answer.id = m.id;
        answer.stream_id = 1u;
        check(a.receive(kSecond, answer, got) == GM_SESSION_CLOSE, "or it broke the rules");
    });
    with_camera([&](End &a, End &) {
        gm_member_message m = about(GM_MEMBER_STREAM_STOP, 1u);
        check(a.send(kSecond, m) == GM_OK, "asked to stop");
        gm_member_message answer = about(GM_MEMBER_STREAM_CLOSE, 1u);
        answer.form = GM_MEMBER_RESULT;
        answer.id = m.id;
        check(a.receive(kSecond, answer, got) == GM_SESSION_CLOSE, "the answer to something else");
    });
    with_camera([&](End &, End &b) {
        gm_member_message m = message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_STREAM_STOPPED);
        m.stream_id = 1u;
        check(b.receive(kSecond, m, got) == GM_SESSION_CLOSE, "who opened a stream stops it with a request");
    });
    with_camera([&](End &a, End &b) {
        gm_member_message start = start_of(a, *gm_session_find(&a.session, 1u));
        start.id = b.session.peer.last_id + 1u;
        check(a.apply(next) == GM_OK && a.to_tell.empty(), "a newer version with the same routes");
        gm_member_message m = start;
        check(a.send(kSecond, m) == GM_STATE_CONFLICT, "nothing starts until the other end has it too");
        m = a.changed();
        check(b.receive(kSecond, m, got) == GM_SESSION_ACT && b.receive(kSecond, start, got) == GM_SESSION_REFUSE && got.retryable == 1u,
              "and a start that crossed can be tried again");
    });
    {
        End a(A, B, true, &group), b(B, A, false, &group);
        connect(a, b);
        gm_member_message m = open_of(GM_GROUP_CAMERA, 24u, 14u);
        check(a.send(kSecond, m) == GM_OK && b.receive(kSecond, m, got) == GM_SESSION_ACT, "a camera is being opened");
        End early = b;
        gm_member_message answer = result_for(b, m);
        check(b.apply(without) == GM_OK && b.send(kSecond, answer) == GM_UNAUTHORIZED, "a route that is gone before the answer");
        check(early.send(kSecond, answer) == GM_OK && a.apply(without) == GM_OK && a.receive(kSecond, answer, got) == GM_SESSION_ACT, "or before it arrives");
        m = a.changed();
        check(early.apply(without) == GM_OK && a.receive(kSecond, m, got) == GM_SESSION_ACT, "both have the new version");
        m = start_of(a, *gm_session_find(&a.session, 1u));
        check(a.send(kSecond, m) == GM_UNAUTHORIZED, "does not start");
        check(ask(a, early, about(GM_MEMBER_STREAM_CLOSE, 1u), kSecond) == GM_SESSION_REFUSE && gm_session_find(&a.session, 1u) == nullptr, "only closes");
    }
}

void test_groups() {
    const Group first(1u, 2u, all_routes()), second(2u, 3u, all_routes()), without(3u, 2u, {{GM_GROUP_SOUND, A, B, 10u, 20u}});
    gm_member_message got = message(0u, 0u);
    {
        End a(A, B, true, &second), b(B, A, false, &first);
        connect(a, b);
        gm_member_message m = open_of(GM_GROUP_SOUND, 10u, 20u);
        check(a.send(kSecond, m) == GM_STATE_CONFLICT && gm_session_in_step(&a.session) == 0u, "no stream before both have the same version");
        m = message(GM_MEMBER_REQUEST, GM_MEMBER_GROUP_READ);
        check(ask(b, a, m, kSecond) == GM_SESSION_ACT, "the older end reads the newer version");
        check(b.apply(second) == GM_OK, "and applies it");
        m = b.changed();
        check(b.send(kSecond, m) == GM_OK && a.receive(kSecond, m, got) == GM_SESSION_ACT && gm_session_in_step(&a.session) == 1u, "now they agree");
        check(ask(a, b, open_of(GM_GROUP_SOUND, 10u, 20u), kSecond) == GM_SESSION_ACT, "and a stream opens");
        check(ask(a, b, open_of(GM_GROUP_CAMERA, 24u, 14u), kSecond) == GM_SESSION_ACT, "and another");
        check(a.apply(without) == GM_OK && a.to_tell.size() == 1u && a.to_tell[0].stream_id == 3u && gm_session_find(&a.session, 1u) != nullptr,
              "only the stream without a route ends");
        check(ask(a, b, a.to_tell[0], kSecond) == GM_SESSION_ACT && gm_session_find(&b.session, 3u) == nullptr, "and the other end is told");
        m = b.changed();
        check(a.receive(kSecond, m, got) == GM_SESSION_ACT, "the version it had is repeated");
        m.group = first.version;
        check(a.receive(kSecond, m, got) == GM_SESSION_CLOSE, "but nobody goes back");
    }
    {
        End c(C, A, true, nullptr), a(A, C, false, &first);
        gm_member_message m = hello(c);
        check(c.send(1u, m) == GM_OK && a.receive(1u, m, got) == GM_SESSION_ACT, "a hub hears a computer that joins");
        gm_member_message answer = result_for(a, m);
        check(a.send(1u, answer) == GM_UNAUTHORIZED, "but does not answer before it is a member");
        check(a.apply(second) == GM_OK, "the hub adds it");
        answer = result_for(a, m);
        check(a.send(1u, answer) == GM_OK && c.receive(1u, answer, got) == GM_SESSION_ACT, "then it answers");
        check(ask(c, a, message(GM_MEMBER_REQUEST, GM_MEMBER_TRANSPORT_BIND), 1u) == GM_SESSION_ACT, "bind");
        m = message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST);
        check(c.send(1u, m) == GM_STATE_CONFLICT, "first the configuration");
        check(ask(c, a, message(GM_MEMBER_REQUEST, GM_MEMBER_GROUP_READ), 1u) == GM_SESSION_ACT && c.apply(second) == GM_OK, "it reads it");
        check(ask(c, a, message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST), 1u) == 2u, "the hub waits to hear that it was applied");
        m = c.changed();
        check(c.send(1u, m) == GM_OK && a.receive(1u, m, got) == GM_SESSION_ACT, "told");
        check(ask(c, a, message(GM_MEMBER_REQUEST, GM_MEMBER_DEVICE_LIST), 1u) == GM_SESSION_ACT, "then the devices");
        check(a.apply(without) == GM_UNAUTHORIZED && a.session.phase == GM_SESSION_CLOSED, "a member that is removed loses its session");
    }
    {
        End c(C, B, true, nullptr), b(B, C, false, &first);
        gm_member_message m = hello(c);
        check(c.send(1u, m) == GM_OK && b.receive(1u, m, got) == GM_SESSION_CLOSE && b.session.problem == GM_SESSION_NOT_A_MEMBER, "only a hub lets others join");
    }
    const std::array<uint8_t, 32u> low{1u}, high{2u};
    const gm_bytes l{low.data(), low.size()}, h{high.data(), high.size()};
    for (const uint8_t opener : {uint8_t{0u}, uint8_t{1u}}) {
        const uint8_t other = opener == 0u ? 1u : 0u;
        check(gm_session_replaces(opener, opener, 1u, l, h) == 1u && gm_session_replaces(opener, other, 0u, l, h) == 1u, "a new start replaces");
        check(gm_session_replaces(opener, other, 1u, l, h) == gm_session_replaces(other, opener, 1u, h, l), "both ends keep the same one");
        check(gm_session_replaces(opener, other, 1u, l, h) == other, "the one that the lower key opened");
    }
}

void test_reader() {
    gm_member_message m = message(GM_MEMBER_RESULT, GM_MEMBER_GROUP_READ);
    m.group.revision = 4u;
    m.size = 5u;
    m.block_size = 3u;
    std::memcpy(m.block, "abc", 3u);
    m.signature[0] = 9u;
    std::array<uint8_t, 8u> output{};
    const gm_mut_bytes out{output.data(), output.size()};
    gm_group_reader reader{};
    reader.struct_size = sizeof(reader);
    check(gm_group_reader_take(&reader, &m, {output.data(), 4u}) == GM_BUFFER_TOO_SMALL && reader.received == 0u, "no room");
    check(gm_group_reader_take(&reader, &m, out) == GM_OK && reader.received == 3u && reader.revision == 4u, "the first block");
    check(gm_group_reader_take(&reader, &m, out) == GM_BAD_MESSAGE, "a block past the end");
    m.block_size = 2u;
    for (int change = 0; change < 3; ++change) {
        gm_member_message other = m;
        (change == 0 ? other.group.revision : change == 1 ? other.size : reinterpret_cast<uint32_t &>(other.signature)) += 1u;
        check(gm_group_reader_take(&reader, &other, out) == GM_BAD_MESSAGE && reader.received == 3u, "nothing may change between the blocks");
    }
    std::memcpy(m.block, "de", 2u);
    check(gm_group_reader_take(&reader, &m, out) == GM_OK && reader.received == reader.size && std::memcmp(output.data(), "abcde", 5u) == 0, "whole");
}

// Two correct ends whose messages cross on the way. Neither may ever close the session, and in
// the end both must know the same streams. Configurations come at different times, and an end
// may skip one.
void test_crossing(uint32_t seed, size_t &opened, size_t &refused, size_t &dropped) {
    std::mt19937 random(seed);
    const auto chance = [&](uint32_t in) { return random() % in == 0u; };
    std::vector<gm_group_route> many;
    for (uint64_t device = 1u; device <= 20u; ++device) {
        many.push_back({GM_GROUP_SOUND, A, B, device, 100u});
        many.push_back({GM_GROUP_MICROPHONE, A, B, device, 100u + device});
    }
    std::deque<Group> groups;
    const bool crowded = seed % 4u == 0u;
    for (uint32_t revision = 1u; revision <= 6u; ++revision) {
        std::vector<gm_group_route> routes = crowded ? many : all_routes();
        routes.erase(std::remove_if(routes.begin(), routes.end(), [&](const gm_group_route &) { return revision != 1u && revision != 6u && chance(3u); }), routes.end());
        groups.emplace_back(revision, 2u, routes);
    }
    std::array<End, 2> ends{End(A, B, seed % 2u == 0u, &groups[0]), End(B, A, seed % 2u != 0u, &groups[0])};
    connect(ends[seed % 2u], ends[1u - seed % 2u]);
    std::array<std::deque<gm_member_message>, 2> wire;
    std::array<size_t, 2> version{};
    uint64_t now = kSecond;
    bool fine = true;

    const auto send = [&](size_t from, gm_member_message m) {
        const gm_status status = ends[from].send(now, m);
        check(status != GM_BAD_ARGUMENT, "the test sends sensible messages");
        if (status == GM_OK) {
            wire[from].push_back(m);
        }
        return status;
    };
    const auto step = [&](size_t me, bool active) {
        End &end = ends[me];
        gm_member_message got = message(0u, 0u);
        if (!wire[1u - me].empty() && !chance(3u)) {
            const gm_member_message m = wire[1u - me].front();
            wire[1u - me].pop_front();
            const uint32_t outcome = end.receive(now, m, got);
            fine = fine && outcome != GM_SESSION_CLOSE;
            if (outcome == GM_SESSION_REFUSE) {
                ++refused;
                wire[me].push_back(got);
            } else if (outcome == GM_SESSION_ACT && m.form == GM_MEMBER_REQUEST) {
                end.to_answer.push_back(m);
            }
        }
        while (!end.to_answer.empty() && (end.to_answer.front().kind == GM_MEMBER_PING || chance(3u))) {
            const gm_member_message request = end.to_answer.front();
            end.to_answer.pop_front();
            gm_member_message error = message(GM_MEMBER_ERROR, 0u);
            put(error.error_code, "FORBIDDEN");
            const bool busy = request.kind == GM_MEMBER_STREAM_OPEN && chance(8u);
            const bool gone = request.stream_id != 0u && gm_session_find(&end.session, request.stream_id) == nullptr;
            if (gone) {
                put(error.error_code, "NOT_FOUND");
            }
            if (busy || gone || send(me, result_for(end, request)) != GM_OK) {
                check(send(me, error) == GM_OK, "an error can always be sent");
            }
        }
        if (!end.to_tell.empty()) {
            if (send(me, end.to_tell.front()) == GM_OK) {
                ++dropped;
                end.to_tell.pop_front();
            }
        }
        if (!active) {
            return;
        }
        if (chance(60u) && version[me] + 1u < groups.size()) {
            version[me] = std::min<size_t>(groups.size() - 1u, version[me] + 1u + random() % 2u);
            fine = fine && end.apply(groups[version[me]]) == GM_OK;
            check(send(me, end.changed()) == GM_OK, "a change can always be told");
        }
        if (chance(30u)) {
            send(me, message(GM_MEMBER_REQUEST, GM_MEMBER_PING));
        }
        const gm_session_stream stream = end.session.streams[random() % (crowded ? GM_SESSION_MAX_STREAMS : 8u)];
        if (stream.id == 0u || (crowded && chance(2u))) {
            const std::vector<gm_group_route> &routes = end.group->routes;
            if (!routes.empty()) {
                const gm_group_route route = routes[random() % routes.size()];
                opened += send(me, open_of(route.kind, route.from_device, route.to_device)) == GM_OK ? 1u : 0u;
            }
            return;
        }
        if (stream.ours == 0u) {
            gm_member_message m = message(GM_MEMBER_EVENT, GM_MEMBER_EVENT_STREAM_STOPPED);
            m.stream_id = stream.id;
            if (chance(6u)) {
                send(me, m);
            }
        }
        gm_member_message m = about(GM_MEMBER_STREAM_REKEY, stream.id);
        m.key_epoch = stream.key_epoch + 1u;
        switch (random() % (crowded ? 40u : 6u)) {
        case 0u: send(me, about(GM_MEMBER_STREAM_STOP, stream.id)); break;
        case 1u: send(me, about(GM_MEMBER_STREAM_CLOSE, stream.id)); break;
        case 2u: send(me, m); break;
        case 3u: send(me, about(GM_MEMBER_CAMERA_KEYFRAME, stream.id)); break;
        default: send(me, start_of(end, stream)); break;
        }
    };
    for (int round = 0; round < 3000 && fine; ++round) {
        now += random() % (kSecond / 10u);
        step(random() % 2u, true);
    }
    for (const size_t me : {0u, 1u}) {
        fine = fine && (version[me] == 5u || ends[me].apply(groups[5]) == GM_OK);
        send(me, ends[me].changed());
    }
    for (int round = 0; round < 3000 && fine; ++round) {
        now += kSecond / 10u;
        step(random() % 2u, false);
    }
    check(fine, "correct ends keep their session, seed " + std::to_string(seed) + ", problems " + std::to_string(ends[0].session.problem) + " and " +
                    std::to_string(ends[1].session.problem));
    check(!fine || (wire[0].empty() && wire[1].empty() && ends[0].to_tell.empty() && ends[1].to_tell.empty()), "everything arrived");
    // A stream that only the asking end still has is found out at its next request.
    for (End &end : ends) {
        for (const gm_session_stream stream : end.session.streams) {
            if (fine && stream.id != 0u && stream.ours != 0u && stream.started == 0u) {
                now += kSecond;
                gm_member_message m = start_of(end, stream);
                ask(end, &end == &ends[0] ? ends[1] : ends[0], m, now);
            }
        }
    }
    check(!fine || same_streams(ends[0], ends[1]), "both know the same streams, seed " + std::to_string(seed));
}

// Whatever a member sends, the rules hold and nothing breaks.
void test_noise() {
    std::mt19937 random(11u);
    const Group group(1u, 2u, all_routes());
    for (int round = 0; round < 800; ++round) {
        End a(A, B, true, &group), b(B, A, false, &group);
        connect(a, b);
        uint64_t now = kSecond;
        for (int count = 0; count < 40 && b.session.phase != GM_SESSION_CLOSED; ++count) {
            now += random() % kSecond;
            const gm_group_route route = group.routes[random() % group.routes.size()];
            gm_member_message m = open_of(route.kind, route.from_device, route.to_device);
            m.form = random() % 8u == 0u ? random() % 6u : static_cast<uint32_t>(GM_MEMBER_REQUEST);
            m.kind = random() % 3u == 0u ? static_cast<uint32_t>(GM_MEMBER_STREAM_OPEN) : random() % 24u;
            m.id = b.session.peer.last_id + (random() % 20u == 0u ? 0u : 1u);
            m.stream_id = random() % 8u;
            m.key_epoch = random() % 4u;
            m.has_timestamp = static_cast<uint8_t>(random() % 2u);
            m.group = group.version;
            gm_member_message got = message(0u, 0u);
            if (b.receive(now, m, got) == GM_SESSION_ACT && m.form == GM_MEMBER_REQUEST) {
                gm_member_message answer = result_for(b, m);
                check(b.send(now, answer) == GM_OK, "what was accepted can be answered");
            }
            for (const gm_session_stream &s : b.session.streams) {
                const bool provides = s.kind != GM_GROUP_SOUND;
                const gm_group_route used{s.kind, provides ? B : A, provides ? A : B, s.from_device, s.to_device};
                check(s.id == 0u || s.kind == GM_GROUP_INPUT || s.kind == GM_GROUP_CLIPBOARD || gm_group_allows(&group.config, &used) == 1u,
                      "every stream has its route");
            }
        }
    }
}

void test_context() {
    gm_crypto_exporter_context_input input{};
    input.struct_size = sizeof(input);
    input.abi_version = GM_ABI_VERSION;
    input.stream_id = 1u;
    input.key_epoch = 1u;
    input.direction = 1u;
    std::array<uint8_t, GM_TLS_EXPORTER_CONTEXT_BYTES> old{}, next{};
    size_t size = 0u;
    check(gm_crypto_build_exporter_context(&input, {old.data(), old.size()}, &size) == GM_OK &&
              gm_member_exporter_context(&input, {next.data(), next.size()}, &size) == GM_OK && old != next,
          "the keys of 0.3 differ from those of 0.2");
}
}

int main(int argc, char **) {
    const bool thorough = argc > 1;
    test_streams();
    test_received();
    test_moments();
    test_groups();
    test_reader();
    test_context();
    test_noise();
    size_t opened = 0u, refused = 0u, dropped = 0u;
    for (uint32_t seed = 0u; seed < (thorough ? 2000u : 60u); ++seed) {
        test_crossing(seed, opened, refused, dropped);
    }
    std::printf("crossing: %zu opened, %zu refused, %zu dropped for a configuration\n", opened, refused, dropped);
    check(opened > 2000u && refused > 50u && dropped > 100u, "the crossing test reached its cases");
    if (failures == 0) {
        std::puts("all session tests passed");
    }
    return failures == 0 ? 0 : 1;
}
