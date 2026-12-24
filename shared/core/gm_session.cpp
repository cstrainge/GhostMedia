#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <tuple>

// The rules of docs/14 about who may send what, and when. Both apps use them for both ends.

namespace {
using Message = gm_member_message;
using Session = gm_session;
using Side = gm_session_side;
using Stream = gm_session_stream;
using Asked = gm_session_request;

constexpr uint64_t kSecond = 1000000000u;

struct Limit {
    uint64_t every_ns;
    uint64_t burst;
};
// Of all requests, those that change something, stream.open and ping, in the order of limits_ns.
constexpr Limit kLimits[] = {{kSecond / 20u, 40u}, {kSecond / 10u, 20u}, {kSecond * 10u / 16u, 16u}, {kSecond, 4u}};

bool changes_something(uint32_t kind) {
    return kind != GM_MEMBER_PING && kind != GM_MEMBER_GROUP_READ && kind != GM_MEMBER_DEVICE_LIST;
}

bool names_stream(uint32_t kind) {
    return kind == GM_MEMBER_STREAM_START || kind == GM_MEMBER_STREAM_STOP || kind == GM_MEMBER_STREAM_CLOSE ||
           kind == GM_MEMBER_STREAM_REKEY || kind == GM_MEMBER_CAMERA_KEYFRAME;
}

bool applies(size_t limit, uint32_t kind) {
    return limit == 0u || (limit == 1u && changes_something(kind)) || (limit == 2u && kind == GM_MEMBER_STREAM_OPEN) ||
           (limit == 3u && kind == GM_MEMBER_PING);
}

// limits_ns is when the requests so far would have been due at the steady rate.
bool within_limits(Side &asker, uint32_t kind, uint64_t now, bool cautious) {
    uint64_t due[std::size(kLimits)];
    for (size_t index = 0u; index < std::size(kLimits); ++index) {
        const Limit &limit = kLimits[index];
        // The sender stops earlier: the network can deliver in a bunch what was sent apart.
        const uint64_t burst = cautious ? limit.burst * 3u / 4u : limit.burst;
        due[index] = asker.limits_ns[index];
        if (applies(index, kind)) {
            due[index] = std::max(due[index], now) + limit.every_ns;
            if (due[index] - now > burst * limit.every_ns) {
                return false;
            }
        }
    }
    std::copy(std::begin(due), std::end(due), asker.limits_ns);
    return true;
}

bool same_version(const gm_member_group &a, const gm_member_group &b) {
    return std::memcmp(a.id, b.id, sizeof(a.id)) == 0 && a.term == b.term && a.revision == b.revision &&
           std::memcmp(a.sha256, b.sha256, sizeof(a.sha256)) == 0;
}

uint32_t compare_groups(const Side &a, const Side &b) {
    if (a.has_group == 0u || b.has_group == 0u) {
        return GM_SESSION_FINE;
    }
    if (std::memcmp(a.group.id, b.group.id, sizeof(a.group.id)) != 0) {
        return GM_SESSION_OTHER_GROUP;
    }
    const bool same_number = a.group.term == b.group.term && a.group.revision == b.group.revision;
    return same_number && !same_version(a.group, b.group) ? GM_SESSION_TWO_VERSIONS : GM_SESSION_FINE;
}

uint32_t place_of(const gm_group_config *group, const Side &side) {
    return group == nullptr ? GM_GROUP_NOBODY : gm_group_find(group, {side.key, sizeof(side.key)});
}

bool has_devices(uint32_t kind) {
    return kind == GM_GROUP_SOUND || kind == GM_GROUP_MICROPHONE || kind == GM_GROUP_CAMERA;
}

bool has_connection(uint32_t kind) { // Its own TLS connection, attached with a token.
    return kind == GM_GROUP_CAMERA || kind == GM_GROUP_INPUT || kind == GM_GROUP_CLIPBOARD;
}

bool has_keys(uint32_t kind) {
    return kind == GM_GROUP_SOUND || kind == GM_GROUP_MICROPHONE;
}

bool routed(const Session &session, const gm_group_config *group, uint32_t kind, bool ours, uint64_t from_device, uint64_t to_device) {
    const uint32_t asker = place_of(group, ours ? session.own : session.peer);
    const uint32_t other = place_of(group, ours ? session.peer : session.own);
    if (asker == GM_GROUP_NOBODY || other == GM_GROUP_NOBODY) {
        return false;
    }
    const auto allowed = [&](uint32_t from, uint32_t to) {
        const gm_group_route route{kind, from, to, from_device, to_device};
        return gm_group_allows(group, &route) == 1u;
    };
    switch (kind) {
    case GM_GROUP_SOUND: return allowed(asker, other);
    case GM_GROUP_MICROPHONE:
    case GM_GROUP_CAMERA: return allowed(other, asker);
    case GM_GROUP_INPUT: return allowed(asker, other) || allowed(other, asker);
    case GM_GROUP_CLIPBOARD: return allowed(asker, GM_GROUP_NOBODY) && allowed(other, GM_GROUP_NOBODY);
    default: return false;
    }
}

Stream *find(Session &session, uint32_t id) {
    const auto found = std::find_if(std::begin(session.streams), std::end(session.streams), [&](const Stream &s) { return s.id == id; });
    return id == 0u || found == std::end(session.streams) ? nullptr : found;
}

Stream *find(Session &session, bool ours, uint32_t kind, uint64_t from_device, uint64_t to_device) {
    const auto found = std::find_if(std::begin(session.streams), std::end(session.streams), [&](const Stream &s) {
        return s.id != 0u && (s.ours != 0u) == ours && s.kind == kind && s.from_device == from_device && s.to_device == to_device;
    });
    return found == std::end(session.streams) ? nullptr : found;
}

Stream *free_place(Session &session) {
    const auto found = std::find_if(std::begin(session.streams), std::end(session.streams), [](const Stream &s) { return s.id == 0u; });
    return found == std::end(session.streams) ? nullptr : found;
}

// The numbers that one end hands out for streams are even for the opener and odd for the acceptor.
uint32_t next_stream_id(const Side &side, bool opener) {
    return side.last_stream_id == 0u ? (opener ? 2u : 1u) : side.last_stream_id + 2u;
}

bool handed_out(const Side &side, bool opener, uint32_t id) {
    return id != 0u && id <= side.last_stream_id && (id % 2u == 0u) == opener;
}

// Opens that cross on the way both need a place.
bool has_room(const Session &session) {
    const auto opens = [](const Side &side) {
        return std::count_if(side.waiting, side.waiting + side.waiting_count, [](const Asked &a) { return a.kind == GM_MEMBER_STREAM_OPEN; });
    };
    const auto free = std::count_if(std::begin(session.streams), std::end(session.streams), [](const Stream &s) { return s.id == 0u; });
    return free > opens(session.own) + opens(session.peer);
}

struct Refusal {
    gm_status status = GM_OK;
    const char *code = "";
    bool retryable = false;
};

// Whether a request may be made now. Both ends ask this, so that the sender knows beforehand.
Refusal check_request(Session &session, const gm_group_config *group, const Message &m, bool ours) {
    const Refusal conflict{GM_STATE_CONFLICT, "STATE_CONFLICT", false};
    const Refusal later{GM_STATE_CONFLICT, "STATE_CONFLICT", true};
    const Refusal forbidden{GM_UNAUTHORIZED, "FORBIDDEN", false};
    const Refusal unknown{GM_STATE_CONFLICT, "NOT_FOUND", false};
    const bool from_opener = ours == (session.opener != 0u);
    switch (m.kind) {
    case GM_MEMBER_SESSION_HELLO: return session.phase == GM_SESSION_HELLO && from_opener ? Refusal{} : conflict;
    case GM_MEMBER_TRANSPORT_BIND: return session.phase == GM_SESSION_BIND && from_opener ? Refusal{} : conflict;
    case GM_MEMBER_GROUP_READ:
    case GM_MEMBER_PING:
    case GM_MEMBER_SESSION_CLOSE: return session.phase != GM_SESSION_HELLO ? Refusal{} : conflict;
    default: break;
    }
    if (session.phase != GM_SESSION_READY) {
        return conflict;
    }
    if (m.kind == GM_MEMBER_DEVICE_LIST) {
        return session.own.has_group != 0u && session.peer.has_group != 0u ? Refusal{} : later;
    }
    if (m.kind == GM_MEMBER_STREAM_OPEN) {
        if (gm_session_in_step(&session) == 0u) {
            return later;
        }
        const uint64_t from = has_devices(m.stream_kind) ? m.from_device : 0u;
        const uint64_t to = has_devices(m.stream_kind) ? m.to_device : 0u;
        if (!has_devices(m.stream_kind) && !from_opener) {
            return conflict;
        }
        if (!routed(session, group, m.stream_kind, ours, from, to)) {
            return forbidden;
        }
        if (find(session, ours, m.stream_kind, from, to) != nullptr) {
            return conflict;
        }
        return has_room(session) ? Refusal{} : Refusal{GM_LIMIT_EXCEEDED, "LIMIT_EXCEEDED", false};
    }

    const Stream *stream = find(session, m.stream_id);
    if (stream == nullptr) {
        // This end has dropped it for a new configuration, and tells the other.
        const bool dropped = ours && m.kind == GM_MEMBER_STREAM_CLOSE && handed_out(session.peer, !from_opener, m.stream_id);
        return dropped ? Refusal{} : unknown;
    }
    const bool asker = (stream->ours != 0u) == ours;
    switch (m.kind) {
    case GM_MEMBER_STREAM_START:
        if (!asker || (has_keys(stream->kind) && stream->started != 0u) || (m.has_timestamp != 0u) != (stream->kind == GM_GROUP_SOUND) ||
            (m.has_token != 0u) != (has_connection(stream->kind) && !from_opener)) {
            return conflict;
        }
        if (gm_session_in_step(&session) == 0u) {
            return later;
        }
        return routed(session, group, stream->kind, ours, stream->from_device, stream->to_device) ? Refusal{} : forbidden;
    case GM_MEMBER_STREAM_STOP:
    case GM_MEMBER_STREAM_CLOSE: return asker ? Refusal{} : conflict;
    case GM_MEMBER_CAMERA_KEYFRAME: return asker && stream->kind == GM_GROUP_CAMERA && stream->started != 0u ? Refusal{} : conflict;
    case GM_MEMBER_STREAM_REKEY: {
        const bool sends_media = asker == (stream->kind == GM_GROUP_SOUND);
        return has_keys(stream->kind) && sends_media && m.key_epoch == stream->key_epoch + 1u ? Refusal{} : conflict;
    }
    default: return conflict;
    }
}

void add_waiting(Side &asker, const Message &m) {
    Asked &asked = asker.waiting[asker.waiting_count++];
    const bool open = m.kind == GM_MEMBER_STREAM_OPEN;
    asked = {m.id, m.kind, names_stream(m.kind) ? m.stream_id : 0u, open ? m.stream_kind : 0u, m.key_epoch, 0u,
             open && has_devices(m.stream_kind) ? m.from_device : 0u, open && has_devices(m.stream_kind) ? m.to_device : 0u};
}

Asked take_waiting(Side &asker) {
    const Asked first = asker.waiting[0];
    std::copy(std::begin(asker.waiting) + 1, std::end(asker.waiting), std::begin(asker.waiting));
    asker.waiting[GM_SESSION_MAX_WAITING - 1u] = Asked{};
    --asker.waiting_count;
    return first;
}

// One request at a time, except that a ping and a session.close may overtake its answer.
bool may_wait(const Side &asker, uint32_t kind) {
    if (asker.waiting_count == GM_SESSION_MAX_WAITING) {
        return false;
    }
    return kind == GM_MEMBER_PING || kind == GM_MEMBER_SESSION_CLOSE ||
           std::all_of(asker.waiting, asker.waiting + asker.waiting_count, [](const Asked &a) { return a.kind == GM_MEMBER_PING; });
}

enum class Applied { done, gone, broken };

// A result, at the end that sends it and at the end that gets it. ours: this end had asked.
Applied apply_result(Session &session, const Asked &asked, const Message &m, bool ours) {
    Side &answerer = ours ? session.peer : session.own;
    const bool answered_by_opener = ours != (session.opener != 0u);
    if (asked.kind == GM_MEMBER_STREAM_OPEN) {
        Stream *place = free_place(session);
        if (m.stream_id != next_stream_id(answerer, answered_by_opener) || m.stream_id < answerer.last_stream_id) {
            return Applied::broken;
        }
        if (place == nullptr) {
            return Applied::broken;
        }
        answerer.last_stream_id = m.stream_id;
        *place = {m.stream_id, asked.stream_kind, has_keys(asked.stream_kind) ? 1u : 0u, static_cast<uint8_t>(ours ? 1u : 0u), 0u, {}, asked.from_device,
                  asked.to_device};
        return Applied::done;
    }
    if (asked.stream_id == 0u) {
        return Applied::done;
    }
    if (m.stream_id != asked.stream_id) {
        return Applied::broken;
    }
    Stream *stream = find(session, asked.stream_id);
    if (stream == nullptr) {
        return Applied::gone; // A new configuration has ended it.
    }
    switch (asked.kind) {
    case GM_MEMBER_STREAM_START:
        if ((m.has_timestamp != 0u) != (stream->kind == GM_GROUP_MICROPHONE) ||
            (m.has_token != 0u) != (has_connection(stream->kind) && !answered_by_opener)) {
            return Applied::broken;
        }
        stream->started = 1u;
        break;
    case GM_MEMBER_STREAM_STOP: stream->started = 0u; break;
    case GM_MEMBER_STREAM_CLOSE: *stream = Stream{}; break;
    case GM_MEMBER_STREAM_REKEY: stream->key_epoch = asked.key_epoch; break;
    default: break;
    }
    return Applied::done;
}

void apply_error(Session &session, const Asked &asked, const Message &m) {
    Stream *stream = find(session, asked.stream_id);
    if (stream != nullptr && std::strcmp(m.error_code, "NOT_FOUND") == 0) {
        *stream = Stream{}; // The other end has dropped it.
    }
}

uint32_t close(Session &session, uint32_t problem) {
    session.phase = GM_SESSION_CLOSED;
    session.problem = problem;
    return GM_SESSION_CLOSE;
}

uint32_t refuse(const Message &m, const Refusal &why, Message &answer) {
    const size_t size = answer.struct_size;
    answer = Message{};
    answer.struct_size = size;
    answer.abi_version = GM_ABI_VERSION;
    answer.form = GM_MEMBER_ERROR;
    answer.id = m.id;
    answer.retryable = why.retryable ? 1u : 0u;
    std::memcpy(answer.error_code, why.code, std::min(std::strlen(why.code), sizeof(answer.error_code) - 1u));
    return GM_SESSION_REFUSE;
}

bool may_join(const Session &session, const gm_group_config *group) {
    const uint32_t hub = group == nullptr ? GM_GROUP_NOBODY : gm_group_hub(group);
    return hub != GM_GROUP_NOBODY && hub == place_of(group, session.own);
}

uint32_t receive_request(Session &session, const gm_group_config *group, uint64_t now, const Message &m, Message &answer) {
    Side &peer = session.peer;
    if (m.id <= peer.last_id || !may_wait(peer, m.kind)) {
        return close(session, GM_SESSION_BROKE_RULES);
    }
    peer.last_id = m.id;
    if (!within_limits(peer, m.kind, now, false)) {
        const bool again = peer.excesses != 0u && now - peer.excess_ns < 60u * kSecond;
        peer.excesses = 1u;
        peer.excess_ns = now;
        // An answer out of turn would look like the answer to an earlier request.
        return again || peer.waiting_count != 0u ? close(session, GM_SESSION_TOO_MANY_REQUESTS)
                                                 : refuse(m, {GM_LIMIT_EXCEEDED, "LIMIT_EXCEEDED", true}, answer);
    }
    if (const Refusal why = check_request(session, group, m, false); why.status != GM_OK) {
        if (session.phase == GM_SESSION_HELLO || peer.waiting_count != 0u) {
            return close(session, GM_SESSION_BROKE_RULES);
        }
        return refuse(m, why, answer);
    }
    if (m.kind == GM_MEMBER_SESSION_HELLO) {
        peer.has_group = m.has_group;
        peer.group = m.has_group != 0u ? m.group : gm_member_group{};
        if (session.own.has_group == 0u || (m.has_group == 0u && !may_join(session, group)) ||
            (m.has_group != 0u && place_of(group, peer) == GM_GROUP_NOBODY)) {
            return close(session, GM_SESSION_NOT_A_MEMBER);
        }
    }
    add_waiting(peer, m);
    return GM_SESSION_ACT;
}

uint32_t receive_answer(Session &session, const gm_group_config *group, const Message &m) {
    if (session.own.waiting_count == 0u || session.own.waiting[0].id != m.id ||
        (m.form == GM_MEMBER_RESULT && session.own.waiting[0].kind != m.kind)) {
        return close(session, GM_SESSION_BROKE_RULES);
    }
    const Asked asked = take_waiting(session.own);
    if (m.form == GM_MEMBER_ERROR) {
        apply_error(session, asked, m);
        if (asked.kind == GM_MEMBER_SESSION_HELLO || asked.kind == GM_MEMBER_TRANSPORT_BIND || asked.kind == GM_MEMBER_SESSION_CLOSE) {
            return close(session, asked.kind == GM_MEMBER_SESSION_CLOSE ? GM_SESSION_FINE : GM_SESSION_BROKE_RULES);
        }
        return GM_SESSION_ACT;
    }
    switch (asked.kind) {
    case GM_MEMBER_SESSION_HELLO:
        session.peer.group = m.group;
        session.peer.has_group = 1u;
        if (const uint32_t problem = compare_groups(session.own, session.peer); problem != GM_SESSION_FINE) {
            return close(session, problem);
        }
        if (session.own.has_group != 0u && place_of(group, session.peer) == GM_GROUP_NOBODY) {
            return close(session, GM_SESSION_NOT_A_MEMBER);
        }
        session.phase = GM_SESSION_BIND;
        return GM_SESSION_ACT;
    case GM_MEMBER_TRANSPORT_BIND: session.phase = GM_SESSION_READY; return GM_SESSION_ACT;
    case GM_MEMBER_SESSION_CLOSE: return close(session, GM_SESSION_FINE);
    default: break;
    }
    switch (apply_result(session, asked, m, true)) {
    case Applied::done: return GM_SESSION_ACT;
    case Applied::gone: return GM_SESSION_IGNORE;
    default: return close(session, GM_SESSION_BROKE_RULES);
    }
}

uint32_t receive_event(Session &session, const Message &m) {
    if (session.phase == GM_SESSION_HELLO) {
        return close(session, GM_SESSION_BROKE_RULES);
    }
    if (m.kind == GM_MEMBER_EVENT_GROUP_CHANGED) {
        Side &peer = session.peer;
        if (peer.has_group != 0u && std::memcmp(peer.group.id, m.group.id, sizeof(m.group.id)) == 0 &&
            std::tie(m.group.term, m.group.revision) < std::tie(peer.group.term, peer.group.revision)) {
            return close(session, GM_SESSION_BROKE_RULES); // It cannot go back.
        }
        peer.group = m.group;
        peer.has_group = 1u;
        const uint32_t problem = compare_groups(session.own, peer);
        return problem == GM_SESSION_FINE ? static_cast<uint32_t>(GM_SESSION_ACT) : close(session, problem);
    }
    if (m.kind == GM_MEMBER_EVENT_STREAM_STOPPED) {
        Stream *stream = find(session, m.stream_id);
        if (stream == nullptr) {
            return GM_SESSION_IGNORE;
        }
        if (stream->ours == 0u) {
            return close(session, GM_SESSION_BROKE_RULES); // Who asked for it uses stream.stop.
        }
        if (stream->started == 0u) {
            return GM_SESSION_IGNORE;
        }
        stream->started = 0u;
    }
    return GM_SESSION_ACT;
}

gm_status send_request(Session &session, const gm_group_config *group, uint64_t now, Message &m) {
    if (!may_wait(session.own, m.kind)) {
        return GM_STATE_CONFLICT;
    }
    if (m.kind == GM_MEMBER_SESSION_HELLO &&
        (m.has_group != session.own.has_group || (m.has_group != 0u && !same_version(m.group, session.own.group)))) {
        return GM_BAD_ARGUMENT;
    }
    if (const Refusal why = check_request(session, group, m, true); why.status != GM_OK) {
        return why.status;
    }
    if (session.own.last_id == 0xFFFFFFFFu || !within_limits(session.own, m.kind, now, true)) {
        return GM_LIMIT_EXCEEDED;
    }
    m.id = ++session.own.last_id;
    add_waiting(session.own, m);
    return GM_OK;
}

gm_status send_answer(Session &session, const gm_group_config *group, Message &m) {
    Side &peer = session.peer;
    if (peer.waiting_count == 0u) {
        return GM_STATE_CONFLICT;
    }
    const Asked asked = peer.waiting[0]; // Always the oldest.
    if (m.form == GM_MEMBER_ERROR) {
        m.id = asked.id;
        apply_error(session, take_waiting(peer), m);
        if (asked.kind == GM_MEMBER_SESSION_HELLO || asked.kind == GM_MEMBER_TRANSPORT_BIND || asked.kind == GM_MEMBER_SESSION_CLOSE) {
            session.phase = GM_SESSION_CLOSED;
        }
        return GM_OK;
    }
    if (m.kind != asked.kind) {
        return GM_BAD_ARGUMENT;
    }
    if (asked.kind == GM_MEMBER_SESSION_HELLO) {
        if (!same_version(m.group, session.own.group)) {
            return GM_BAD_ARGUMENT;
        }
        if (place_of(group, peer) == GM_GROUP_NOBODY) {
            return GM_UNAUTHORIZED; // The hub adds a computer that joins before it answers.
        }
    }
    if (asked.kind == GM_MEMBER_STREAM_OPEN) {
        // The configuration may have changed since the request came.
        if (!routed(session, group, asked.stream_kind, false, asked.from_device, asked.to_device)) {
            return GM_UNAUTHORIZED;
        }
        m.stream_id = next_stream_id(session.own, session.opener != 0u);
    } else if (asked.stream_id != 0u) {
        m.stream_id = asked.stream_id;
    }
    m.id = asked.id;
    switch (apply_result(session, asked, m, false)) {
    case Applied::gone: return GM_UNAUTHORIZED;
    case Applied::broken: return GM_BAD_ARGUMENT;
    default: break;
    }
    take_waiting(peer);
    switch (asked.kind) {
    case GM_MEMBER_SESSION_HELLO:
        // The other end learns of the difference from this answer, so both can show it.
        session.problem = compare_groups(session.own, peer);
        session.phase = session.problem == GM_SESSION_FINE ? GM_SESSION_BIND : GM_SESSION_CLOSED;
        break;
    case GM_MEMBER_TRANSPORT_BIND: session.phase = GM_SESSION_READY; break;
    case GM_MEMBER_SESSION_CLOSE: session.phase = GM_SESSION_CLOSED; break;
    default: break;
    }
    return GM_OK;
}

gm_status send_event(Session &session, const Message &m) {
    if (session.phase == GM_SESSION_HELLO) {
        return GM_STATE_CONFLICT;
    }
    if (m.kind == GM_MEMBER_EVENT_GROUP_CHANGED) {
        return session.own.has_group != 0u && same_version(m.group, session.own.group) ? GM_OK : GM_BAD_ARGUMENT;
    }
    if (m.kind == GM_MEMBER_EVENT_STREAM_STOPPED) {
        Stream *stream = find(session, m.stream_id);
        if (stream == nullptr) { // Dropped for a new configuration.
            return handed_out(session.own, session.opener != 0u, m.stream_id) ? GM_OK : GM_STATE_CONFLICT;
        }
        if (stream->ours != 0u || stream->started == 0u) {
            return GM_STATE_CONFLICT;
        }
        stream->started = 0u;
    }
    return GM_OK;
}

bool usable(const Session *session) {
    return session != nullptr && session->struct_size >= sizeof(Session) && session->abi_version == GM_ABI_VERSION;
}
}

gm_status gm_session_init(uint8_t opener, gm_bytes own_key, gm_bytes peer_key, const gm_member_group *version, gm_session *session) {
    if (session == nullptr || session->struct_size < sizeof(Session) || own_key.data == nullptr || own_key.size != GM_GROUP_KEY_BYTES ||
        peer_key.data == nullptr || peer_key.size != GM_GROUP_KEY_BYTES || std::memcmp(own_key.data, peer_key.data, GM_GROUP_KEY_BYTES) == 0) {
        return GM_BAD_ARGUMENT;
    }
    const size_t size = session->struct_size;
    *session = Session{};
    session->struct_size = size;
    session->abi_version = GM_ABI_VERSION;
    session->opener = opener != 0u ? 1u : 0u;
    std::memcpy(session->own.key, own_key.data, GM_GROUP_KEY_BYTES);
    std::memcpy(session->peer.key, peer_key.data, GM_GROUP_KEY_BYTES);
    if (version != nullptr) {
        session->own.group = *version;
        session->own.has_group = 1u;
    }
    return GM_OK;
}

gm_status gm_session_send(gm_session *session, const gm_group_config *group, uint64_t now_ns, gm_member_message *message) {
    if (!usable(session) || message == nullptr || message->struct_size < sizeof(Message)) {
        return GM_BAD_ARGUMENT;
    }
    if (session->phase == GM_SESSION_CLOSED) {
        return GM_STATE_CONFLICT;
    }
    switch (message->form) {
    case GM_MEMBER_REQUEST: return send_request(*session, group, now_ns, *message);
    case GM_MEMBER_RESULT:
    case GM_MEMBER_ERROR: return send_answer(*session, group, *message);
    case GM_MEMBER_EVENT: return send_event(*session, *message);
    default: return GM_BAD_ARGUMENT;
    }
}

uint32_t gm_session_answered(const gm_session *session, uint32_t id) {
    return usable(session) && session->own.waiting_count != 0u && session->own.waiting[0].id == id ? session->own.waiting[0].kind : 0u;
}

uint32_t gm_session_receive(gm_session *session, const gm_group_config *group, uint64_t now_ns, const gm_member_message *message,
                            gm_member_message *answer) {
    if (!usable(session) || session->phase == GM_SESSION_CLOSED) {
        return GM_SESSION_CLOSE;
    }
    if (message == nullptr || message->struct_size < sizeof(Message) || answer == nullptr || answer->struct_size < sizeof(Message)) {
        return close(*session, GM_SESSION_BROKE_RULES);
    }
    switch (message->form) {
    case GM_MEMBER_REQUEST: return receive_request(*session, group, now_ns, *message, *answer);
    case GM_MEMBER_RESULT:
    case GM_MEMBER_ERROR: return receive_answer(*session, group, *message);
    case GM_MEMBER_EVENT: return receive_event(*session, *message);
    default: return close(*session, GM_SESSION_BROKE_RULES);
    }
}

gm_status gm_session_apply_group(gm_session *session, const gm_group_config *group, const gm_member_group *version,
                                 gm_session_stream ended[GM_SESSION_MAX_STREAMS], uint32_t *ended_count) {
    if (!usable(session) || group == nullptr || version == nullptr || ended == nullptr || ended_count == nullptr) {
        return GM_BAD_ARGUMENT;
    }
    *ended_count = 0u;
    session->own.group = *version;
    session->own.has_group = 1u;
    const bool members = place_of(group, session->own) != GM_GROUP_NOBODY && place_of(group, session->peer) != GM_GROUP_NOBODY;
    for (Stream &stream : session->streams) {
        if (stream.id != 0u && (!members || !routed(*session, group, stream.kind, stream.ours != 0u, stream.from_device, stream.to_device))) {
            ended[(*ended_count)++] = stream;
            stream = Stream{};
        }
    }
    if (session->phase == GM_SESSION_CLOSED) {
        return GM_STATE_CONFLICT;
    }
    // Before the hello is answered, a computer that joins may not be known yet.
    if (!members && session->phase != GM_SESSION_HELLO) {
        close(*session, GM_SESSION_NOT_A_MEMBER);
        return GM_UNAUTHORIZED;
    }
    if (const uint32_t problem = compare_groups(session->own, session->peer); problem != GM_SESSION_FINE && session->phase != GM_SESSION_HELLO) {
        close(*session, problem);
        return GM_STATE_CONFLICT;
    }
    return GM_OK;
}

uint8_t gm_session_in_step(const gm_session *session) {
    return usable(session) && session->own.has_group != 0u && session->peer.has_group != 0u &&
                   same_version(session->own.group, session->peer.group)
               ? 1u
               : 0u;
}

const gm_session_stream *gm_session_find(const gm_session *session, uint32_t stream_id) {
    return usable(session) ? find(const_cast<Session &>(*session), stream_id) : nullptr;
}

uint8_t gm_session_replaces(uint8_t old_opener, uint8_t new_opener, uint8_t same_boot, gm_bytes own_key, gm_bytes peer_key) {
    if (own_key.data == nullptr || own_key.size != GM_GROUP_KEY_BYTES || peer_key.data == nullptr || peer_key.size != GM_GROUP_KEY_BYTES) {
        return 0u;
    }
    if (same_boot == 0u || (old_opener != 0u) == (new_opener != 0u)) {
        return 1u;
    }
    const bool own_is_lower = std::memcmp(own_key.data, peer_key.data, GM_GROUP_KEY_BYTES) < 0;
    return own_is_lower == (new_opener != 0u) ? 1u : 0u;
}

gm_status gm_group_reader_take(gm_group_reader *reader, const gm_member_message *result, gm_mut_bytes output) {
    if (reader == nullptr || reader->struct_size < sizeof(gm_group_reader) || result == nullptr || result->struct_size < sizeof(Message) ||
        (output.data == nullptr && output.size != 0u)) {
        return GM_BAD_ARGUMENT;
    }
    if (result->form != GM_MEMBER_RESULT || result->kind != GM_MEMBER_GROUP_READ || result->block_size == 0u ||
        result->block_size > GM_MEMBER_BLOCK_BYTES || result->size > GM_MEMBER_GROUP_MAX_BYTES || result->group.revision == 0u ||
        (reader->revision != 0u && reader->revision != result->group.revision)) {
        return GM_BAD_MESSAGE;
    }
    if (reader->size != 0u &&
        (reader->size != result->size || std::memcmp(reader->signature, result->signature, sizeof(reader->signature)) != 0)) {
        return GM_BAD_MESSAGE;
    }
    if (reader->received > result->size || result->block_size > result->size - reader->received) {
        return GM_BAD_MESSAGE;
    }
    if (output.size < result->size) {
        return GM_BUFFER_TOO_SMALL;
    }
    std::memcpy(output.data + reader->received, result->block, result->block_size);
    std::memcpy(reader->signature, result->signature, sizeof(reader->signature));
    reader->revision = result->group.revision;
    reader->size = result->size;
    reader->received += result->block_size;
    return GM_OK;
}
