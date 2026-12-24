#include "clipboard_exchange.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {

constexpr std::chrono::seconds kFirstPart{5};
constexpr std::chrono::seconds kLaterPart{2};
constexpr std::chrono::seconds kWhole{10};
// If the connection itself is stuck. An app is waiting.
constexpr std::chrono::seconds kStuck{11};

[[noreturn]] void broken(const char *what) {
    throw std::runtime_error(what);
}

size_t limit(uint32_t format, bool only_if_small) {
    return format == GM_CLIPBOARD_PNG ? GM_CLIPBOARD_MAX_PNG_BYTES
           : only_if_small            ? GM_CLIPBOARD_SMALL_TEXT_BYTES
                                      : GM_CLIPBOARD_MAX_TEXT_BYTES;
}

bool valid_contents(uint32_t format, const std::vector<uint8_t> &contents) {
    const gm_bytes bytes{contents.data(), contents.size()};
    uint32_t width = 0u, height = 0u;
    return (format == GM_CLIPBOARD_PNG ? gm_clipboard_png_size(bytes, &width, &height) : gm_clipboard_validate_text(bytes)) == GM_OK;
}

}

void ClipboardExchange::copied_here() {
    const std::lock_guard lock(mutex_);
    // An even newer offer may have arrived in the meantime.
    if (!group_.is_newest(their_change_, peer_)) {
        their_change_ = 0u;
        their_formats_ = 0u;
        prefetch_ = false;
        text_.reset();
    }
    wake();
}

// With the lock held, so that it is never called after end().
void ClipboardExchange::wake() const {
    if (wake_) {
        wake_();
    }
}

std::shared_ptr<ClipboardPaste> ClipboardExchange::paste(uint32_t change, uint32_t format, Clock::time_point now) {
    const std::lock_guard lock(mutex_);
    auto wanted = std::make_shared<ClipboardPaste>();
    wanted->change = change;
    wanted->format = format;
    if (format == GM_CLIPBOARD_TEXT && change == their_change_ && text_) {
        wanted->contents = *text_;
        settle(*wanted, 0u, true);
    } else if (ended_ || change == 0u || change != their_change_ || (their_formats_ & 1u << format) == 0u) {
        settle(*wanted, GM_CLIPBOARD_REFUSED_CHANGED, false);
    } else {
        if (paste_) {
            settle(*paste_, GM_CLIPBOARD_REFUSED_CHANGED, false);
        }
        paste_ = wanted;
        paste_due_ = now + kWhole;
        wake();
    }
    return wanted;
}

void ClipboardExchange::wait(const std::shared_ptr<ClipboardPaste> &paste) {
    std::unique_lock lock(mutex_);
    if (!settled_.wait_for(lock, kStuck, [&] { return paste->done; })) {
        settle(*paste, 0u, false);
        if (paste_ == paste) {
            paste_.reset();
        }
    }
}

bool ClipboardExchange::offers(uint32_t change) const {
    const std::lock_guard lock(mutex_);
    return change != 0u && change == their_change_ && group_.is_newest(change, peer_);
}

std::optional<std::vector<uint8_t>> ClipboardExchange::fetched_text(uint32_t change) const {
    const std::lock_guard lock(mutex_);
    return change != 0u && change == their_change_ ? text_ : std::nullopt;
}

void ClipboardExchange::received(const gm_clipboard_header &header, std::vector<uint8_t> payload, Clock::time_point now) {
    const Asked about{header.change, header.format, header.flags == GM_CLIPBOARD_ONLY_IF_SMALL};
    if (header.type != GM_CLIPBOARD_OFFER) {
        const std::lock_guard lock(mutex_);
        if (!heard_) {
            broken("it did not begin with an offer");
        }
    }
    switch (header.type) {
    case GM_CLIPBOARD_OFFER: {
        uint32_t formats = 0u;
        if (gm_clipboard_decode_formats(gm_bytes{payload.data(), payload.size()}, &formats) != GM_OK) {
            broken("an offer has unknown formats");
        }
        take_offer(header, formats);
        return;
    }
    case GM_CLIPBOARD_REQUEST: {
        const std::lock_guard lock(mutex_);
        if (to_read_ || serving_ || refusal_) {
            broken("it asked again before the last answer");
        }
        if (header.change == 0u || header.change > sent_.value_or(0u)) {
            broken("it asked for a copy that was never offered");
        }
        const ClipboardGroup::Own own = group_.own();
        if (header.change != own.number || (own.formats & 1u << header.format) == 0u) {
            refusal_ = {about, GM_CLIPBOARD_REFUSED_CHANGED};
        } else {
            to_read_ = about;
        }
        return;
    }
    case GM_CLIPBOARD_DATA:
        take_part(header, payload, now);
        return;
    case GM_CLIPBOARD_REFUSE: {
        const std::lock_guard lock(mutex_);
        if (!fetching_ || fetching_->asked.change != header.change || fetching_->asked.format != header.format) {
            broken("it refused what nobody asked for");
        }
        finish_fetch(header.reason, false);
        return;
    }
    case GM_CLIPBOARD_CANCEL: {
        const std::lock_guard lock(mutex_);
        // Its answer may already have been on the way, and is then enough.
        const auto matches = [&](const Asked &asked) { return asked.change == header.change && asked.format == header.format; };
        if ((to_read_ && matches(*to_read_)) || (serving_ && matches(serving_->asked))) {
            to_read_.reset();
            serving_.reset();
            refusal_ = {about, GM_CLIPBOARD_REFUSED_CHANGED};
        }
        return;
    }
    default: broken("an unknown message");
    }
}

void ClipboardExchange::take_offer(const gm_clipboard_header &header, uint32_t formats) {
    bool first = false;
    {
        const std::lock_guard lock(mutex_);
        if (header.change == 0u && formats != 0u) {
            broken("it offered a copy without a number");
        }
        // The same number again may only report how far others are.
        if (heard_ && header.change <= *heard_ && (header.change != *heard_ || header.change >= header.seen)) {
            broken("its offers are out of order");
        }
        first = !heard_;
        heard_ = header.change;
        if (!group_.received({header.change, header.seen, formats}, peer_)) {
            return;
        }
        their_change_ = formats != 0u ? header.change : 0u;
        their_formats_ = formats;
        prefetch_ = (formats & 1u << GM_CLIPBOARD_TEXT) != 0u;
        text_.reset();
    }
    host_.offered(*this, header.change, formats, first);
}

void ClipboardExchange::take_part(const gm_clipboard_header &header, const std::vector<uint8_t> &payload, Clock::time_point now) {
    const std::lock_guard lock(mutex_);
    if (!fetching_ || fetching_->asked.change != header.change || fetching_->asked.format != header.format) {
        broken("it sent what nobody asked for");
    }
    const bool last = header.flags == GM_CLIPBOARD_LAST;
    if (!fetching_->cancelled) {
        if (payload.size() > limit(header.format, fetching_->asked.only_if_small) - fetching_->contents.size()) {
            broken("it sent too much");
        }
        fetching_->contents.insert(fetching_->contents.end(), payload.begin(), payload.end());
        fetching_->part_due = now + kLaterPart;
        if (last && !valid_contents(header.format, fetching_->contents)) {
            broken("the contents are not valid");
        }
    }
    if (last) {
        finish_fetch(0u, !fetching_->cancelled);
    }
}

// With the lock held.
void ClipboardExchange::finish_fetch(uint32_t refusal, bool ok) {
    Fetching done = std::move(*fetching_);
    fetching_.reset();
    const Asked &asked = done.asked;
    if (ok && asked.format == GM_CLIPBOARD_TEXT && asked.change == their_change_) {
        text_ = done.contents;
    }
    // One that was cancelled, or asked only for small text, leaves the paste to a new request.
    if (paste_ && paste_->change == asked.change && paste_->format == asked.format && !done.cancelled &&
        refusal != GM_CLIPBOARD_REFUSED_NOT_SMALL) {
        paste_->contents = std::move(done.contents);
        settle(*paste_, refusal, ok);
        paste_.reset();
    }
}

void ClipboardExchange::settle(ClipboardPaste &paste, uint32_t refusal, bool ok) {
    paste.done = true;
    paste.refusal = refusal;
    paste.ok = ok;
    settled_.notify_all();
}

void ClipboardExchange::work() {
    Asked asked;
    uint64_t copy = 0u;
    bool current = false;
    {
        const std::lock_guard lock(mutex_);
        if (!to_read_) {
            return;
        }
        asked = *to_read_;
        const ClipboardGroup::Own own = group_.own();
        copy = own.copy;
        current = own.number == asked.change;
    }
    std::vector<uint8_t> contents;
    uint32_t refusal = current ? host_.read(copy, asked.format, contents) : static_cast<uint32_t>(GM_CLIPBOARD_REFUSED_CHANGED);
    if (refusal == 0u && contents.size() > limit(asked.format, false)) {
        refusal = GM_CLIPBOARD_REFUSED_TOO_BIG;
    } else if (refusal == 0u && contents.size() > limit(asked.format, asked.only_if_small)) {
        refusal = GM_CLIPBOARD_REFUSED_NOT_SMALL;
    } else if (refusal == 0u && !valid_contents(asked.format, contents)) {
        refusal = GM_CLIPBOARD_REFUSED_UNAVAILABLE;
    }
    const std::lock_guard lock(mutex_);
    if (!to_read_) {
        return;
    }
    to_read_.reset();
    if (refusal != 0u) {
        refusal_ = {asked, refusal};
    } else {
        serving_ = Serving{asked, std::move(contents), 0u};
    }
}

std::vector<uint8_t> ClipboardExchange::message(uint32_t type, const Asked &about, const std::vector<uint8_t> &payload, uint32_t flags,
                                                uint32_t reason, uint32_t seen) const {
    gm_clipboard_header header{};
    header.struct_size = sizeof(header);
    header.abi_version = GM_ABI_VERSION;
    header.type = type;
    header.format = about.format;
    header.flags = flags;
    header.reason = reason;
    header.change = about.change;
    header.seen = seen;
    header.length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(GM_CLIPBOARD_HEADER_BYTES + payload.size());
    if (gm_clipboard_encode_header(&header, gm_mut_bytes{wire.data(), GM_CLIPBOARD_HEADER_BYTES}) != GM_OK) {
        throw std::logic_error("a clipboard message cannot be encoded");
    }
    std::copy(payload.begin(), payload.end(), wire.begin() + GM_CLIPBOARD_HEADER_BYTES);
    return wire;
}

// With the lock held.
std::vector<uint8_t> ClipboardExchange::offer() {
    const ClipboardOffer report = group_.report();
    sent_ = report.change;
    std::vector<uint8_t> formats;
    for (const uint32_t format : {GM_CLIPBOARD_TEXT, GM_CLIPBOARD_PNG}) {
        if ((report.formats & 1u << format) != 0u) {
            formats.push_back(static_cast<uint8_t>(format));
        }
    }
    return message(GM_CLIPBOARD_OFFER, Asked{report.change, 0u, false}, formats, 0u, 0u, report.seen);
}

std::vector<uint8_t> ClipboardExchange::next(Clock::time_point now) {
    const std::lock_guard lock(mutex_);
    if (!sent_) {
        return offer(); // Before anything else.
    }
    if (paste_ && now >= paste_due_) {
        settle(*paste_, 0u, false);
        paste_.reset();
    }
    if (fetching_ && !fetching_->cancelled && now >= std::min(fetching_->part_due, fetching_->due)) {
        fetching_->cancelled = true;
        fetching_->contents = {};
        if (paste_ && paste_->change == fetching_->asked.change && paste_->format == fetching_->asked.format) {
            settle(*paste_, 0u, false);
            paste_.reset();
        }
    }
    if (refusal_) {
        const auto [asked, reason] = *refusal_;
        refusal_.reset();
        return message(GM_CLIPBOARD_REFUSE, asked, {}, 0u, reason);
    }
    if (fetching_ && fetching_->cancelled && !fetching_->cancel_sent) {
        fetching_->cancel_sent = true;
        return message(GM_CLIPBOARD_CANCEL, fetching_->asked);
    }
    if (group_.own().number > *sent_) {
        return offer();
    }
    if (!fetching_ && (paste_ || prefetch_)) {
        const Asked asked = paste_ ? Asked{paste_->change, paste_->format, false} : Asked{their_change_, GM_CLIPBOARD_TEXT, true};
        if (asked.format == GM_CLIPBOARD_TEXT) {
            prefetch_ = false;
        }
        fetching_ = Fetching{asked, {}, now + kFirstPart, now + kWhole, false, false};
        return message(GM_CLIPBOARD_REQUEST, asked, {}, asked.only_if_small ? GM_CLIPBOARD_ONLY_IF_SMALL : 0u);
    }
    if (serving_) {
        const size_t size = std::min<size_t>(serving_->contents.size() - serving_->sent, GM_CLIPBOARD_MAX_PART_BYTES);
        const auto start = serving_->contents.begin() + static_cast<std::ptrdiff_t>(serving_->sent);
        const std::vector<uint8_t> part(start, start + static_cast<std::ptrdiff_t>(size));
        serving_->sent += size;
        const Asked asked = serving_->asked;
        const bool last = serving_->sent == serving_->contents.size();
        if (last) {
            serving_.reset();
        }
        return message(GM_CLIPBOARD_DATA, asked, part, last ? GM_CLIPBOARD_LAST : 0u);
    }
    return {};
}

void ClipboardExchange::end() {
    const std::lock_guard lock(mutex_);
    ended_ = true;
    wake_ = nullptr;
    if (paste_) {
        settle(*paste_, 0u, false);
        paste_.reset();
    }
}

}
