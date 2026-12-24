#include "clipboard_group.h"

#include <algorithm>
#include <limits>

namespace ghostmedia::win {

void ClipboardGroup::copied(uint64_t copy, uint32_t formats) {
    const std::lock_guard lock(mutex_);
    if (highest_ == std::numeric_limits<uint32_t>::max()) {
        own_.formats = 0u; // The numbers are used up, and the old copy is gone.
        return;
    }
    own_ = {++highest_, copy, formats};
    newest_ = Copy{own_.number, key_};
}

void ClipboardGroup::forget_own() {
    const std::lock_guard lock(mutex_);
    own_.formats = 0u;
}

ClipboardGroup::Own ClipboardGroup::own() const {
    const std::lock_guard lock(mutex_);
    return own_;
}

ClipboardOffer ClipboardGroup::report() const {
    const std::lock_guard lock(mutex_);
    return {own_.number, highest_, newest_is(own_.number, key_) ? own_.formats : 0u};
}

bool ClipboardGroup::received(const ClipboardOffer &offer, const ClipboardKey &owner) {
    const std::lock_guard lock(mutex_);
    highest_ = std::max({highest_, offer.change, offer.seen});
    if (offer.change == 0u || offer.change != highest_) {
        return false; // It only reports numbers.
    }
    const Copy copy{offer.change, owner};
    if (newest_ && newest_->number == copy.number && newest_->owner < copy.owner) {
        return false;
    }
    newest_ = copy;
    return true;
}

bool ClipboardGroup::is_newest(uint32_t number, const ClipboardKey &owner) const {
    const std::lock_guard lock(mutex_);
    return newest_is(number, owner);
}

bool ClipboardGroup::newest_is(uint32_t number, const ClipboardKey &owner) const {
    return number != 0u && number == highest_ && newest_ == Copy{number, owner};
}

}
