#pragma once

#include "key_map.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace ghostmedia::win {

// Releases what the other computer holds down here if this program dies. It starts this same
// program again as a small second process, which waits for the first one to end.
class ReleaseGuard {
public:
    ReleaseGuard();
    ~ReleaseGuard();

    // Does nothing once it runs. Returns false if it could not be started.
    bool start();

    // Say that something is held before pressing it, and that it is not after releasing it.
    void button(uint32_t button, bool held);
    void key(KeyUsage key, bool held);

    // The second process. Call this first in main; if it returns a value, exit with it.
    static std::optional<int> run_if_asked();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
