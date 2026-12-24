// Two computers' clipboard rules against each other, without a network or a real clipboard.

#include "clipboard_exchange.h"

#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ghostmedia::win;
using Bytes = std::vector<uint8_t>;
using Clock = ClipboardExchange::Clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition && ++failures <= 20) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

constexpr uint32_t kText = 1u << GM_CLIPBOARD_TEXT;
constexpr uint32_t kImage = 1u << GM_CLIPBOARD_PNG;

Bytes text(const std::string &value) { return {value.begin(), value.end()}; }

Bytes image(size_t size) {
    Bytes bytes{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 9, 0, 0, 0, 9};
    for (size_t index = bytes.size(); index < size; ++index) {
        bytes.push_back(static_cast<uint8_t>(index * 7u));
    }
    return bytes;
}

Clock::time_point now{}; // Moves only when a test says so.

// A computer whose clipboard holds something copied there, or a promise of another's.
class Computer : public ClipboardHost {
public:
    explicit Computer(uint8_t number) : key{number}, group(key) {}

    // One connection's end here.
    struct Link {
        Link(Computer &on, const ClipboardKey &peer) : exchange(on, on.group, peer) {}
        ClipboardExchange exchange;
        std::deque<Bytes> arriving; // Sent by the other computer.
    };
    void join(const Computer &peer) {
        if (links.empty() && unoffered) {
            group.forget_own();
        }
        links[peer.key] = std::make_unique<Link>(*this, peer.key);
    }
    void leave(const Computer &peer) {
        Link &link = *links.at(peer.key);
        if (promise != 0u && promiser == &link.exchange) {
            here = link.exchange.fetched_text(promise).value_or(Bytes{});
            promise = 0u;
        }
        link.exchange.end();
        links.erase(peer.key);
    }

    void copy(const Bytes &contents, uint32_t formats) {
        ++copy_;
        here = contents;
        formats_ = formats;
        promise = 0u;
        unoffered = links.empty();
        if (!unoffered) {
            group.copied(copy_, formats);
            for (const auto &[peer, link] : links) {
                link->exchange.copied_here();
            }
        }
    }
    uint32_t read(uint64_t copy, uint32_t format, Bytes &contents) override {
        ++reads;
        if (copy != copy_ || promise != 0u) {
            return GM_CLIPBOARD_REFUSED_CHANGED;
        }
        check((formats_ & 1u << format) != 0u, "only what was offered is read");
        contents = here;
        return 0u;
    }
    void offered(const ClipboardExchange &from, uint32_t change, uint32_t formats, bool first) override {
        if (first && unoffered) {
            return;
        }
        if (formats != 0u) {
            promise = change;
            promised = formats;
            promiser = &from;
            unoffered = false;
            here.clear();
        } else {
            promise = 0u;
        }
    }
    ClipboardExchange &source() {
        for (const auto &[peer, link] : links) {
            if (&link->exchange == promiser) {
                return link->exchange;
            }
        }
        throw std::logic_error("nobody promised that");
    }

    const ClipboardKey key;
    ClipboardGroup group;
    std::map<ClipboardKey, std::unique_ptr<Link>> links;
    Bytes here;
    uint32_t promise = 0u;
    uint32_t promised = 0u;
    const ClipboardExchange *promiser = nullptr;
    bool unoffered = false;
    int reads = 0;
    int parts = 0;

private:
    uint64_t copy_ = 0u;
    uint32_t formats_ = 0u;
};

bool send(Computer &from, Computer &to) {
    const auto link = from.links.find(to.key);
    if (link == from.links.end()) {
        return false;
    }
    link->second->exchange.work();
    Bytes wire = link->second->exchange.next(now);
    if (wire.empty()) {
        return false;
    }
    to.links.at(from.key)->arriving.push_back(std::move(wire));
    return true;
}

bool deliver(Computer &from, Computer &to) {
    const auto link = to.links.find(from.key);
    if (link == to.links.end() || link->second->arriving.empty()) {
        return false;
    }
    const Bytes wire = std::move(link->second->arriving.front());
    link->second->arriving.pop_front();
    gm_clipboard_header header{};
    header.struct_size = sizeof(header);
    check(gm_clipboard_decode_header(gm_bytes{wire.data(), GM_CLIPBOARD_HEADER_BYTES}, &header) == GM_OK &&
              header.length + GM_CLIPBOARD_HEADER_BYTES == wire.size(), "every message can be read");
    to.parts += header.type == GM_CLIPBOARD_DATA ? 1 : 0;
    link->second->exchange.received(header, Bytes(wire.begin() + GM_CLIPBOARD_HEADER_BYTES, wire.end()), now);
    return true;
}

void settle(const std::vector<Computer *> &all) {
    for (bool busy = true; busy;) {
        busy = false;
        for (Computer *const one : all) {
            for (Computer *const other : all) {
                busy = (one != other && send(*one, *other)) || busy;
                busy = (one != other && deliver(*one, *other)) || busy;
            }
        }
    }
}

// What an app on that computer would paste.
Bytes view(Computer &on, const std::vector<Computer *> &all) {
    if (on.promise == 0u) {
        return on.here;
    }
    const auto result = on.source().paste(on.promise, (on.promised & kText) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG, now);
    settle(all);
    check(result->done && result->ok, "what was promised can be pasted");
    return result->contents;
}

struct Pair {
    Computer client{1u}; // The lower key.
    Computer server{2u};
    ClipboardExchange &from_client; // The client's end.
    ClipboardExchange &from_server;

    Pair() : from_client(joined(client, server)), from_server(joined(server, client)) { settle(); }
    static ClipboardExchange &joined(Computer &one, Computer &other) {
        one.join(other);
        return one.links.at(other.key)->exchange;
    }
    Computer &other(Computer &one) { return &one == &client ? server : client; }
    bool send(Computer &from) { return ::send(from, other(from)); }
    bool deliver(Computer &to) { return ::deliver(other(to), to); }
    void settle() { ::settle({&client, &server}); }
    std::shared_ptr<ClipboardPaste> paste(Computer &on, uint32_t format) {
        auto result = (&on == &client ? from_client : from_server).paste(on.promise, format, now);
        settle();
        return result;
    }
    Bytes view(Computer &on) { return ::view(on, {&client, &server}); }
};

void test_copies() {
    for (const bool from_client : {true, false}) {
        Pair pair;
        Computer &from = from_client ? pair.client : pair.server, &to = pair.other(from);
        ClipboardExchange &to_end = from_client ? pair.from_server : pair.from_client;
        from.copy(text("hello"), kText);
        pair.settle();
        check(to.promise == 1u && to_end.fetched_text(1u) == text("hello") && from.reads == 1, "small text is fetched at once");
        check(pair.view(to) == text("hello") && from.reads == 1, "and pasted without asking again");

        const Bytes large = text(std::string(200'000u, 'x'));
        from.copy(large, kText);
        pair.settle();
        check(!to_end.fetched_text(2u) && to.parts == 1, "larger text is not");
        check(pair.view(to) == large && to.parts == 1 + 4, "it is fetched in parts when pasted");
        check(pair.view(to) == large && to.parts == 1 + 4, "once");

        const Bytes picture = image(3'000'000u);
        from.copy(picture, kImage);
        const int reads = from.reads;
        pair.settle();
        check(from.reads == reads, "an image is not read before it is pasted");
        check(pair.view(to) == picture, "an image");

        from.copy({}, kText);
        pair.settle();
        check(pair.view(to).empty() && to.promise == 4u, "an empty text");

        from.copy(text("secret"), 0u);
        pair.settle();
        check(to.promise == 0u && from.reads == reads + 2, "a hidden copy removes the last one, and is never read");
        check(!to_end.paste(4u, GM_CLIPBOARD_TEXT, now)->ok, "which can then not be pasted");

        to.copy(text("back"), kText);
        pair.settle();
        check(pair.view(from) == text("back"), "it works in the other direction afterwards");
    }
}

void test_refusals() {
    Pair pair;
    pair.client.copy(text(std::string(GM_CLIPBOARD_MAX_TEXT_BYTES + 1u, 'x')), kText);
    pair.settle();
    auto result = pair.paste(pair.server, GM_CLIPBOARD_TEXT);
    check(result->done && !result->ok && result->refusal == GM_CLIPBOARD_REFUSED_TOO_BIG, "too big");
    pair.client.copy(text("bad\r\n"), kText);
    pair.settle();
    result = pair.paste(pair.server, GM_CLIPBOARD_TEXT);
    check(!result->ok && result->refusal == GM_CLIPBOARD_REFUSED_UNAVAILABLE, "what is not valid is not sent");
    pair.client.copy(image(100u), kImage);
    pair.settle();
    check(!pair.paste(pair.server, GM_CLIPBOARD_TEXT)->ok, "a format that was not offered");
    // Something is copied while the request is on its way.
    result = pair.from_server.paste(pair.server.promise, GM_CLIPBOARD_PNG, now);
    check(pair.send(pair.server), "it asks");
    pair.client.copy(text("newer"), kText);
    pair.settle();
    check(result->done && !result->ok && result->refusal == GM_CLIPBOARD_REFUSED_CHANGED && pair.view(pair.server) == text("newer"),
          "the old copy is gone, and the new one arrives");
}

void test_time_limits() {
    Pair pair;
    pair.client.copy(image(1'000'000u), kImage);
    pair.settle();
    auto result = pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    now += milliseconds(4'900);
    check(!pair.send(pair.server) && !result->done, "it waits");
    now += milliseconds(200);
    check(pair.send(pair.server) && result->done && !result->ok, "but not long for the first part");
    pair.settle();
    check(pair.view(pair.server).size() == 1'000'000u, "another try can work");

    result = pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    pair.deliver(pair.client);
    pair.send(pair.client);
    pair.deliver(pair.server);
    now += milliseconds(1'900);
    check(!pair.send(pair.server) && !result->done, "it waits for a later part");
    now += milliseconds(200);
    pair.send(pair.server);
    check(result->done && !result->ok, "for less time");
    // It is pasted again before the other computer knows of the cancel.
    for (int count = 0; count < 5; ++count) {
        pair.send(pair.client);
    }
    result = pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.settle();
    check(result->ok && result->contents.size() == 1'000'000u, "parts from before the cancel are not mixed in");

    result = pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    pair.deliver(pair.client);
    for (int second = 0; second < 9; ++second) {
        now += seconds(1);
        pair.send(pair.client);
        pair.deliver(pair.server);
        pair.send(pair.server);
    }
    check(!result->done, "a slow network");
    now += seconds(1);
    pair.send(pair.server);
    check(result->done && !result->ok, "takes ten seconds at most");
    result = pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.from_server.end();
    check(result->done && !result->ok, "the end of the connection lets go of an app that pastes");
    check(pair.from_server.paste(1u, GM_CLIPBOARD_PNG, now)->done, "also of a later one");
}

void test_together() {
    Pair pair;
    pair.client.copy(text("client"), kText);
    pair.server.copy(text("server"), kText);
    pair.settle();
    check(pair.view(pair.client) == text("client") && pair.view(pair.server) == text("client"), "the copy of the lower key wins");
    pair.server.copy(text("later"), kText);
    pair.settle();
    check(pair.view(pair.client) == text("later"), "a later one of the server's still counts");
}

template <typename Break> void broken(Break break_it, const char *what) {
    Pair pair;
    pair.client.copy(text("x"), kText);
    pair.settle();
    gm_clipboard_header header{};
    header.struct_size = sizeof(header);
    header.type = GM_CLIPBOARD_OFFER;
    header.change = 1u;
    header.format = 0u;
    Bytes payload;
    break_it(header, payload);
    bool threw = false;
    try {
        pair.from_client.received(header, payload, now);
        pair.from_client.received(header, payload, now);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw, what);
}

void test_rules() {
    broken([](auto &, auto &) {}, "the same offer twice");
    broken([](auto &h, auto &p) { h.change = 0u; p = {1u}; }, "a copy without a number");
    broken([](auto &, auto &p) { p = {9u}; }, "an unknown format");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REQUEST; h.format = GM_CLIPBOARD_TEXT; }, "two requests at once");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REQUEST; h.format = GM_CLIPBOARD_TEXT; h.change = 2u; }, "a request for the future");
    broken([](auto &h, auto &p) { h.type = GM_CLIPBOARD_DATA; h.format = GM_CLIPBOARD_TEXT; p = {'x'}; }, "contents nobody asked for");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REFUSE; h.format = GM_CLIPBOARD_TEXT; h.reason = 1u; }, "a refusal nobody asked for");
}

gm_clipboard_header an_offer(uint32_t change, uint32_t seen) {
    gm_clipboard_header header{};
    header.struct_size = sizeof(header);
    header.type = GM_CLIPBOARD_OFFER;
    header.change = change;
    header.seen = seen;
    return header;
}

// The numbers of docs/14 section 8, against messages written by hand.
void test_numbers() {
    Computer here{5u}, peer{3u};
    here.join(peer);
    ClipboardExchange &exchange = here.links.at(peer.key)->exchange;
    const auto next = [&] {
        const Bytes wire = exchange.next(now);
        gm_clipboard_header header{};
        header.struct_size = sizeof(header);
        check(wire.size() >= GM_CLIPBOARD_HEADER_BYTES && gm_clipboard_decode_header(gm_bytes{wire.data(), GM_CLIPBOARD_HEADER_BYTES}, &header) == GM_OK,
              "there is a message");
        return header;
    };
    const auto refused = [&](const gm_clipboard_header &header) {
        try {
            exchange.received(header, {}, now);
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    };
    gm_clipboard_header request = an_offer(1u, 0u);
    request.type = GM_CLIPBOARD_REQUEST;
    request.format = GM_CLIPBOARD_TEXT;
    check(refused(request), "nothing comes before the first offer");
    gm_clipboard_header sent = next();
    check(sent.type == GM_CLIPBOARD_OFFER && sent.change == 0u && sent.seen == 0u && sent.length == 0u, "an offer begins, also without a copy");
    check(!refused(an_offer(4u, 9u)) && here.promise == 0u, "one that only reports numbers");
    check(!refused(an_offer(4u, 11u)), "can come again");
    here.copy(text("x"), kText);
    sent = next();
    check(sent.change == 12u && sent.seen == 12u && sent.length == 1u, "the next copy is one higher than anyone knows");
    exchange.received(an_offer(12u, 12u), {GM_CLIPBOARD_TEXT}, now);
    check(here.promise == 12u, "the lower key wins with the same number");
    check(refused(an_offer(12u, 12u)), "a copy is offered once");
    check(refused(an_offer(11u, 20u)), "numbers never fall");
    check(!refused(an_offer(40u, 40u)) && here.promise == 0u, "they may skip, and nothing to share replaces the last copy");
}

// A connection that begins again.
void test_again() {
    Computer one{1u}, two{2u};
    const std::vector<Computer *> both{&one, &two};
    const auto connect = [&] {
        one.join(two);
        two.join(one);
        settle(both);
    };
    const auto disconnect = [&] {
        one.leave(two);
        two.leave(one);
    };
    one.copy(text("before"), kText);
    connect();
    check(two.promise == 0u && one.reads == 0, "what was copied before is not offered");
    one.copy(image(100u), kImage);
    settle(both);
    check(view(two, both) == image(100u), "a later copy is");
    disconnect();
    check(two.promise == 0u && two.here.empty(), "it cannot be fetched any longer");
    connect();
    check(view(two, both) == image(100u), "and is offered again");
    disconnect();
    two.copy(text("alone"), kText);
    connect();
    check(view(two, both) == text("alone") && view(one, both) == image(100u), "the first offer leaves alone what nobody was offered");
    one.copy(text("next"), kText);
    settle(both);
    check(view(two, both) == text("next"), "a new copy does not");
    disconnect();
    one.copy(text("private"), kText);
    connect();
    check(one.reads != 0 && view(two, both) == text("next") && two.promise == 0u, "nor is one that was made in between offered");
}

// Three computers copy, paste and lose each other in a random order. In the end all must
// paste the newest copy.
void test_group(unsigned seed) {
    std::mt19937 random(seed + 1'000u);
    const auto pick = [&](size_t count) { return static_cast<size_t>(random() % count); };
    int compared = 0, tied = 0;
    for (int round = 0; round < 1'500 && failures == 0; ++round) {
        Computer a{7u}, b{8u}, c{9u};
        const std::vector<Computer *> all{&a, &b, &c};
        const auto toggle = [&](Computer &one, Computer &other) {
            if (one.links.count(other.key) != 0u) {
                one.leave(other);
                other.leave(one);
            } else {
                one.join(other);
                other.join(one);
            }
        };
        for (size_t first = 0u; first < 3u; ++first) {
            for (size_t second = 0u; second < first; ++second) {
                toggle(*all[first], *all[second]);
            }
        }
        std::map<Computer *, Bytes> last;
        std::vector<std::shared_ptr<ClipboardPaste>> pastes;
        for (size_t step = pick(90u); step > 0u; --step) {
            Computer &one = *all[pick(3u)];
            Computer &other = *all[pick(3u)];
            const size_t what = pick(14u);
            if (what == 0u) {
                const std::string name = std::to_string(one.key[0]) + ":" + std::to_string(step);
                const size_t kind = pick(3u);
                last[&one] = kind == 0u ? image(66'000u + step) : text(kind == 1u ? name : name + std::string(70'000u, '.'));
                one.copy(last[&one], kind == 0u ? kImage : kText);
            } else if (what == 1u && &one != &other) {
                toggle(one, other);
            } else if (what == 2u && one.promise != 0u) {
                pastes.push_back(one.source().paste(one.promise, (one.promised & kText) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG, now));
            } else if (what == 3u) {
                now += milliseconds(pick(3'000u));
            } else if (&one != &other) {
                (void)(what < 9u ? send(one, other) : deliver(one, other));
            }
        }
        for (size_t first = 0u; first < 3u; ++first) {
            for (size_t second = 0u; second < first; ++second) {
                if (all[first]->links.count(all[second]->key) == 0u) {
                    toggle(*all[first], *all[second]);
                }
            }
        }
        settle(all);
        for (const auto &paste : pastes) {
            check(paste->done, "no app is left waiting");
        }
        Computer *newest = nullptr;
        int with_highest = 0;
        for (Computer *const one : all) { // In the order of their keys.
            if (one->group.own().number != 0u && (newest == nullptr || one->group.own().number > newest->group.own().number)) {
                newest = one;
                with_highest = 0;
            }
            with_highest += newest != nullptr && one->group.own().number == newest->group.own().number ? 1 : 0;
        }
        if (newest == nullptr || newest->unoffered) {
            continue; // Its owner has copied something since that nobody gets to know.
        }
        ++compared;
        tied += with_highest > 1 ? 1 : 0;
        for (Computer *const one : all) {
            check(view(*one, all) == (one->unoffered ? last[one] : last[newest]), "all paste the newest copy, in round " + std::to_string(round));
        }
    }
    check(compared > 500 && tied > 20, "enough was compared: " + std::to_string(compared) + ", with the same number " + std::to_string(tied));
}

// Copies, pastes and delays in a random order. In the end both must paste the same.
void test_random(unsigned seed) {
    std::mt19937 random(seed);
    const auto pick = [&](int count) { return static_cast<int>(random() % static_cast<unsigned>(count)); };
    int crossed = 0;
    for (int round = 0; round < 1'000 && failures == 0; ++round) {
        Pair pair;
        int number = 0;
        std::vector<std::shared_ptr<ClipboardPaste>> pastes;
        for (int step = pick(60); step > 0; --step) {
            Computer &one = pick(2) == 0 ? pair.client : pair.server;
            switch (pick(8)) {
            case 0: {
                const std::string name = (&one == &pair.client ? "client " : "server ") + std::to_string(++number);
                const int kind = pick(3);
                one.copy(kind == 0 ? image(66'000u + static_cast<size_t>(number)) : text(kind == 1 ? name : name + std::string(70'000u, '.')),
                         kind == 0 ? kImage : kText);
                break;
            }
            case 1:
                if (one.promise != 0u) {
                    pastes.push_back((&one == &pair.client ? pair.from_client : pair.from_server).paste(one.promise, (one.promised & kText) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG, now));
                }
                break;
            case 2:
                now += milliseconds(pick(3'000));
                break;
            case 3:
            case 4:
            case 5: pair.send(one); break;
            default: pair.deliver(one); break;
            }
        }
        crossed += !pair.client.links.begin()->second->arriving.empty() && !pair.server.links.begin()->second->arriving.empty() ? 1 : 0;
        pair.settle();
        for (const auto &paste : pastes) {
            check(paste->done, "no app is left waiting");
        }
        check(pair.client.promise == 0u || pair.server.promise == 0u, "the two never offer each other's copy");
        if (number != 0) {
            const Bytes client = pair.view(pair.client), server = pair.view(pair.server);
            check(client == server && !client.empty(), "both paste the same, in round " + std::to_string(round));
        }
    }
    check(crossed > 75, "messages crossed often enough to matter");
}

}

int main(int count, char **arguments) {
    try {
        if (count == 2) {
            test_random(static_cast<unsigned>(std::stoul(arguments[1])));
            test_group(static_cast<unsigned>(std::stoul(arguments[1])));
            std::puts(failures == 0 ? "random clipboard test passed" : "random clipboard test failed");
            return failures == 0 ? 0 : 1;
        }
        test_copies();
        test_refusals();
        test_time_limits();
        test_together();
        test_rules();
        test_numbers();
        test_again();
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
    if (failures == 0) {
        std::puts("all clipboard exchange tests passed");
    }
    return failures == 0 ? 0 : 1;
}
