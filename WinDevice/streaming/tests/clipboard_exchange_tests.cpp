// Two computers' clipboard rules against each other, without a network or a real clipboard.

#include "clipboard_exchange.h"

#include <cstdio>
#include <deque>
#include <random>
#include <stdexcept>
#include <string>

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

// A computer whose clipboard holds something copied there, or a promise of the other's.
class Computer : public ClipboardHost {
public:
    explicit Computer(bool client) : exchange(*this, client) {}

    void copy(const Bytes &contents, uint32_t formats) {
        ++copy_;
        here = contents;
        formats_ = formats;
        promise = 0u;
        exchange.local_copy(copy_, formats);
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
    void offered(uint32_t change, uint32_t formats) override {
        if (formats != 0u) {
            promise = change;
            promised = formats;
            here.clear();
        } else {
            promise = 0u;
        }
    }

    ClipboardExchange exchange;
    Bytes here;
    uint32_t promise = 0u;
    uint32_t promised = 0u;
    int reads = 0;
    std::deque<Bytes> arriving; // Sent by the other computer.
    int parts = 0;

private:
    uint64_t copy_ = 0u;
    uint32_t formats_ = 0u;
};

struct Pair {
    Computer client{true};
    Computer server{false};

    bool send(Computer &from) {
        from.exchange.work();
        Bytes wire = from.exchange.next(now);
        if (wire.empty()) {
            return false;
        }
        (&from == &client ? server : client).arriving.push_back(std::move(wire));
        return true;
    }
    static bool deliver(Computer &to) {
        if (to.arriving.empty()) {
            return false;
        }
        const Bytes wire = std::move(to.arriving.front());
        to.arriving.pop_front();
        gm_clipboard_header header{};
        header.struct_size = sizeof(header);
        check(gm_clipboard_decode_header(gm_bytes{wire.data(), GM_CLIPBOARD_HEADER_BYTES}, &header) == GM_OK &&
                  header.length + GM_CLIPBOARD_HEADER_BYTES == wire.size(), "every message can be read");
        to.parts += header.type == GM_CLIPBOARD_DATA ? 1 : 0;
        to.exchange.received(header, Bytes(wire.begin() + GM_CLIPBOARD_HEADER_BYTES, wire.end()), now);
        return true;
    }
    void settle() {
        for (bool busy = true; busy;) {
            busy = send(client);
            busy = send(server) || busy;
            busy = deliver(client) || busy;
            busy = deliver(server) || busy;
        }
    }
    std::shared_ptr<ClipboardPaste> paste(Computer &on, uint32_t format) {
        auto result = on.exchange.paste(on.promise, format, now);
        settle();
        return result;
    }
    // What an app on that computer would paste.
    Bytes view(Computer &on) {
        if (on.promise == 0u) {
            return on.here;
        }
        const auto result = paste(on, (on.promised & kText) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG);
        check(result->done && result->ok, "what was promised can be pasted");
        return result->contents;
    }
};

void test_copies() {
    for (const bool from_client : {true, false}) {
        Pair pair;
        Computer &from = from_client ? pair.client : pair.server, &to = from_client ? pair.server : pair.client;
        from.copy(text("hello"), kText);
        pair.settle();
        check(to.promise == 1u && to.exchange.fetched_text(1u) == text("hello") && from.reads == 1, "small text is fetched at once");
        check(pair.view(to) == text("hello") && from.reads == 1, "and pasted without asking again");

        const Bytes large = text(std::string(200'000u, 'x'));
        from.copy(large, kText);
        pair.settle();
        check(!to.exchange.fetched_text(2u) && to.parts == 1, "larger text is not");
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
        check(!to.exchange.paste(4u, GM_CLIPBOARD_TEXT, now)->ok, "which can then not be pasted");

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
    result = pair.server.exchange.paste(pair.server.promise, GM_CLIPBOARD_PNG, now);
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
    auto result = pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    now += milliseconds(4'900);
    check(!pair.send(pair.server) && !result->done, "it waits");
    now += milliseconds(200);
    check(pair.send(pair.server) && result->done && !result->ok, "but not long for the first part");
    pair.settle();
    check(pair.view(pair.server).size() == 1'000'000u, "another try can work");

    result = pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    Pair::deliver(pair.client);
    pair.send(pair.client);
    Pair::deliver(pair.server);
    now += milliseconds(1'900);
    check(!pair.send(pair.server) && !result->done, "it waits for a later part");
    now += milliseconds(200);
    pair.send(pair.server);
    check(result->done && !result->ok, "for less time");
    // It is pasted again before the other computer knows of the cancel.
    for (int count = 0; count < 5; ++count) {
        pair.send(pair.client);
    }
    result = pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.settle();
    check(result->ok && result->contents.size() == 1'000'000u, "parts from before the cancel are not mixed in");

    result = pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.send(pair.server);
    Pair::deliver(pair.client);
    for (int second = 0; second < 9; ++second) {
        now += seconds(1);
        pair.send(pair.client);
        Pair::deliver(pair.server);
        pair.send(pair.server);
    }
    check(!result->done, "a slow network");
    now += seconds(1);
    pair.send(pair.server);
    check(result->done && !result->ok, "takes ten seconds at most");
    result = pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now);
    pair.server.exchange.end();
    check(result->done && !result->ok, "the end of the connection lets go of an app that pastes");
    check(pair.server.exchange.paste(1u, GM_CLIPBOARD_PNG, now)->done, "also of a later one");
}

void test_together() {
    Pair pair;
    pair.client.copy(text("client"), kText);
    pair.server.copy(text("server"), kText);
    pair.settle();
    check(pair.view(pair.client) == text("client") && pair.view(pair.server) == text("client"), "the client's copy wins");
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
        pair.client.exchange.received(header, payload, now);
        pair.client.exchange.received(header, payload, now);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw, what);
}

void test_rules() {
    broken([](auto &, auto &) {}, "the same offer twice");
    broken([](auto &h, auto &) { h.change = 2u; }, "a missing offer");
    broken([](auto &h, auto &) { h.seen = 2u; }, "seeing the future");
    broken([](auto &, auto &p) { p = {9u}; }, "an unknown format");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REQUEST; h.format = GM_CLIPBOARD_TEXT; }, "two requests at once");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REQUEST; h.format = GM_CLIPBOARD_TEXT; h.change = 2u; }, "a request for the future");
    broken([](auto &h, auto &p) { h.type = GM_CLIPBOARD_DATA; h.format = GM_CLIPBOARD_TEXT; p = {'x'}; }, "contents nobody asked for");
    broken([](auto &h, auto &) { h.type = GM_CLIPBOARD_REFUSE; h.format = GM_CLIPBOARD_TEXT; h.reason = 1u; }, "a refusal nobody asked for");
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
                    pastes.push_back(one.exchange.paste(one.promise, (one.promised & kText) != 0u ? GM_CLIPBOARD_TEXT : GM_CLIPBOARD_PNG, now));
                }
                break;
            case 2:
                now += milliseconds(pick(3'000));
                break;
            case 3:
            case 4:
            case 5: pair.send(one); break;
            default: Pair::deliver(one); break;
            }
        }
        crossed += !pair.client.arriving.empty() && !pair.server.arriving.empty() ? 1 : 0;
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
            std::puts(failures == 0 ? "random clipboard test passed" : "random clipboard test failed");
            return failures == 0 ? 0 : 1;
        }
        test_copies();
        test_refusals();
        test_time_limits();
        test_together();
        test_rules();
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
    if (failures == 0) {
        std::puts("all clipboard exchange tests passed");
    }
    return failures == 0 ? 0 : 1;
}
