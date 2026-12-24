#include <ghostmedia/gm_core.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}

using Wire = std::array<uint8_t, GM_CLIPBOARD_HEADER_BYTES>;

gm_clipboard_header make(uint32_t type, uint32_t format, uint32_t length = 0u) {
    gm_clipboard_header h{};
    h.struct_size = sizeof(h);
    h.abi_version = GM_ABI_VERSION;
    h.type = type;
    h.format = format;
    h.change = 0x01020304u;
    h.length = length;
    return h;
}

gm_status encode(const gm_clipboard_header &h, Wire &wire) {
    return gm_clipboard_encode_header(&h, gm_mut_bytes{wire.data(), wire.size()});
}

gm_status decode(const Wire &wire, gm_clipboard_header &h) {
    h = {};
    h.struct_size = sizeof(h);
    return gm_clipboard_decode_header(gm_bytes{wire.data(), wire.size()}, &h);
}

void accepted(const gm_clipboard_header &h, const std::string &what) {
    Wire wire{};
    gm_clipboard_header back{};
    check(encode(h, wire) == GM_OK && decode(wire, back) == GM_OK, what);
    check(back.type == h.type && back.format == h.format && back.flags == h.flags && back.reason == h.reason && back.change == h.change &&
              back.seen == h.seen && back.length == h.length,
          what + " is unchanged");
}

void rejected(const gm_clipboard_header &h, const std::string &what) {
    Wire wire{};
    check(encode(h, wire) == GM_BAD_ARGUMENT, what);
}

void test_headers() {
    auto offer = make(GM_CLIPBOARD_OFFER, 0u, 2u);
    offer.seen = 0xA0B0C0D0u;
    accepted(offer, "an offer");
    Wire wire{};
    check(encode(offer, wire) == GM_OK && wire == Wire{1, 0, 0, 0, 1, 2, 3, 4, 0xA0, 0xB0, 0xC0, 0xD0, 0, 0, 0, 2}, "its bytes");
    accepted(make(GM_CLIPBOARD_OFFER, 0u), "an empty offer");
    auto nothing = make(GM_CLIPBOARD_OFFER, 0u);
    nothing.change = 0u;
    nothing.seen = 7u;
    accepted(nothing, "the first offer of a computer that has not copied anything");
    nothing.length = 1u;
    rejected(nothing, "formats without a copy");
    rejected(make(GM_CLIPBOARD_OFFER, 0u, 3u), "more formats than there are");
    rejected(make(GM_CLIPBOARD_OFFER, GM_CLIPBOARD_TEXT, 1u), "an offer with a format in its header");
    for (const uint32_t format : {GM_CLIPBOARD_TEXT, GM_CLIPBOARD_PNG}) {
        accepted(make(GM_CLIPBOARD_REQUEST, format), "a request");
        accepted(make(GM_CLIPBOARD_CANCEL, format), "a cancel");
        accepted(make(GM_CLIPBOARD_DATA, format, GM_CLIPBOARD_MAX_PART_BYTES), "a full part");
        rejected(make(GM_CLIPBOARD_DATA, format, GM_CLIPBOARD_MAX_PART_BYTES + 1u), "too large a part");
        rejected(make(GM_CLIPBOARD_DATA, format), "an empty part that is not the last");
        rejected(make(GM_CLIPBOARD_REQUEST, format, 1u), "a request with a payload");
        rejected(make(GM_CLIPBOARD_REFUSE, format), "a refusal without a reason");
        for (uint32_t reason = GM_CLIPBOARD_REFUSED_CHANGED; reason <= GM_CLIPBOARD_REFUSED_NOT_SMALL + 1u; ++reason) {
            auto refuse = make(GM_CLIPBOARD_REFUSE, format);
            refuse.reason = reason;
            reason <= GM_CLIPBOARD_REFUSED_NOT_SMALL ? accepted(refuse, "a refusal") : rejected(refuse, "an unknown reason");
        }
    }
    auto last = make(GM_CLIPBOARD_DATA, GM_CLIPBOARD_TEXT);
    last.flags = GM_CLIPBOARD_LAST;
    accepted(last, "an empty text");
    last.format = GM_CLIPBOARD_PNG;
    rejected(last, "an empty image");
    last.length = 1u;
    accepted(last, "a last part");
    last.flags = GM_CLIPBOARD_ONLY_IF_SMALL;
    rejected(last, "an unknown flag");
    auto request = make(GM_CLIPBOARD_REQUEST, GM_CLIPBOARD_TEXT);
    request.flags = GM_CLIPBOARD_LAST;
    rejected(request, "a request with the wrong flag");
    request.flags = GM_CLIPBOARD_ONLY_IF_SMALL;
    accepted(request, "a request for small text");
    request.format = GM_CLIPBOARD_PNG;
    rejected(request, "a request for a small image");
    request = make(GM_CLIPBOARD_REQUEST, GM_CLIPBOARD_TEXT);
    request.seen = 1u;
    rejected(request, "a request with a seen change");
    request = make(GM_CLIPBOARD_REQUEST, GM_CLIPBOARD_TEXT);
    request.reason = 1u;
    rejected(request, "a request with a reason");
    request = make(GM_CLIPBOARD_REQUEST, GM_CLIPBOARD_TEXT);
    request.change = 0u;
    rejected(request, "a request for no change");
    rejected(make(GM_CLIPBOARD_REQUEST, 0u), "a request for no format");
    rejected(make(GM_CLIPBOARD_REQUEST, 3u), "a request for an unknown format");
    rejected(make(0u, GM_CLIPBOARD_TEXT), "type 0");
    rejected(make(6u, GM_CLIPBOARD_TEXT), "type 6");

    // Whatever is decoded can be encoded to the same bytes again.
    int understood = 0;
    for (uint32_t type = 0u; type < 8u; ++type) {
        for (uint32_t format = 0u; format < 4u; ++format) {
            for (uint32_t flags = 0u; flags < 4u; ++flags) {
                for (uint32_t reason = 0u; reason < 6u; ++reason) {
                    for (uint8_t length = 0u; length < 4u; ++length) {
                        const Wire bytes{static_cast<uint8_t>(type), static_cast<uint8_t>(format), static_cast<uint8_t>(flags),
                                         static_cast<uint8_t>(reason), 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, length};
                        gm_clipboard_header header{};
                        Wire again{};
                        if (decode(bytes, header) == GM_OK) {
                            ++understood;
                            check(encode(header, again) == GM_OK && again == bytes, "the same bytes");
                        } else {
                            check(header.type == 0u && header.length == 0u, "nothing is left of a bad header");
                        }
                    }
                }
            }
        }
    }
    // 3 offers, 3 requests, 2 cancels, 10 refusals, and 13 parts: 6 that are not last and 7 that are.
    check(understood == 31, "only the described headers are understood, not " + std::to_string(understood));
    gm_clipboard_header header = make(0u, 0u);
    check(gm_clipboard_decode_header(gm_bytes{wire.data(), wire.size() - 1u}, &header) == GM_BAD_MESSAGE, "a short header");
    check(gm_clipboard_encode_header(&offer, gm_mut_bytes{wire.data(), wire.size() - 1u}) == GM_BUFFER_TOO_SMALL, "a short buffer");
}

void test_attach() {
    gm_clipboard_attach attach{};
    attach.struct_size = sizeof(attach);
    attach.abi_version = GM_ABI_VERSION;
    attach.stream_id = 5u;
    std::memset(attach.session_id, 0x11, sizeof(attach.session_id));
    std::memset(attach.token, 0x22, sizeof(attach.token));
    std::array<uint8_t, GM_CLIPBOARD_ATTACH_BYTES> wire{};
    gm_clipboard_attach back = attach;
    check(gm_clipboard_encode_attach(&attach, gm_mut_bytes{wire.data(), wire.size()}) == GM_OK && std::memcmp(wire.data(), "GMC1", 4) == 0 &&
              gm_clipboard_decode_attach(gm_bytes{wire.data(), wire.size()}, &back) == GM_OK && back.stream_id == 5u &&
              std::memcmp(back.token, attach.token, sizeof(back.token)) == 0 &&
              std::memcmp(back.session_id, attach.session_id, sizeof(back.session_id)) == 0,
          "attach");
    gm_input_attach input{};
    input.struct_size = sizeof(input);
    check(gm_input_decode_attach(gm_bytes{wire.data(), wire.size()}, &input) == GM_BAD_MESSAGE, "it does not attach as input");
    wire[3] = '2';
    check(gm_clipboard_decode_attach(gm_bytes{wire.data(), wire.size()}, &back) == GM_BAD_MESSAGE, "another version");
}

gm_status formats(const std::vector<uint8_t> &payload, uint32_t &out) {
    return gm_clipboard_decode_formats(gm_bytes{payload.data(), payload.size()}, &out);
}

void test_formats() {
    uint32_t found = 99u;
    check(formats({}, found) == GM_OK && found == 0u, "nothing to share");
    check(formats({2, 1}, found) == GM_OK && found == (1u << GM_CLIPBOARD_TEXT | 1u << GM_CLIPBOARD_PNG), "both, in any order");
    check(formats({1, 1}, found) == GM_BAD_MESSAGE && found == 0u, "one twice");
    check(formats({0}, found) == GM_BAD_MESSAGE && formats({3}, found) == GM_BAD_MESSAGE && formats({255}, found) == GM_BAD_MESSAGE, "unknown ones");
}

bool text_ok(const std::string &text) {
    return gm_clipboard_validate_text(gm_bytes{reinterpret_cast<const uint8_t *>(text.data()), text.size()}) == GM_OK;
}

void test_text() {
    for (const char *const good : {"", "plain\n\ttext", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80", "\xF0\x90\x80\x80",
                                   "\xF4\x8F\xBF\xBF", "Chlo\xC3\xAB \xF0\x9F\x91\xBB"}) {
        check(text_ok(good), "valid text");
    }
    for (const char *const bad : {"a\r\nb", "\x80", "\xC0\x80", "\xC1\xBF", "\xC2", "\xC2 ", "\xE0\x9F\xBF", "\xED\xA0\x80", "\xE2\x82", "\xE2\x82 ",
                                  "\xF0\x8F\xBF\xBF", "\xF4\x90\x80\x80", "\xF0\x9F\x91", "\xF0\x9F\x91 ", "\xF5\x80\x80\x80", "\xFF"}) {
        check(!text_ok(bad), "invalid text");
    }
    check(!text_ok(std::string("a\0b", 3u)), "a NUL");
    check(text_ok(std::string(GM_CLIPBOARD_MAX_TEXT_BYTES, 'x')) && !text_ok(std::string(GM_CLIPBOARD_MAX_TEXT_BYTES + 1u, 'x')), "the size limit");
}

void test_png() {
    const auto png = [](uint32_t width, uint32_t height) {
        std::vector<uint8_t> bytes{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
        for (const uint32_t value : {width, height}) {
            for (int shift = 24; shift >= 0; shift -= 8) {
                bytes.push_back(static_cast<uint8_t>(value >> shift));
            }
        }
        return bytes;
    };
    uint32_t width = 0u, height = 0u;
    const auto ok = [&](const std::vector<uint8_t> &bytes) {
        return gm_clipboard_png_size(gm_bytes{bytes.data(), bytes.size()}, &width, &height) == GM_OK;
    };
    check(ok(png(3840u, 2160u)) && width == 3840u && height == 2160u, "a 4K screenshot");
    check(ok(png(16384u, 3906u)) && !ok(png(16384u, 3907u)) && width == 0u, "the pixel limit");
    check(!ok(png(16385u, 1u)) && !ok(png(1u, 16385u)) && !ok(png(0u, 5u)) && !ok(png(5u, 0u)) && !ok(png(UINT32_MAX, UINT32_MAX)), "the sides");
    auto bytes = png(1u, 1u);
    bytes.pop_back();
    check(!ok(bytes), "cut short");
    bytes = png(1u, 1u);
    bytes[1] = 'J';
    check(!ok(bytes), "not a PNG");
}
}

int main() {
    test_headers();
    test_attach();
    test_formats();
    test_text();
    test_png();
    if (failures == 0) {
        std::puts("all clipboard message tests passed");
    }
    return failures == 0 ? 0 : 1;
}
