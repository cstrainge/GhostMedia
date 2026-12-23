#pragma once

#include "clipboard_connection.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace ghostmedia::win {

// The user's Windows clipboard, shared with the other computer. What the other computer
// copied is only promised here, and fetched when an app pastes. It never logs contents.
class WindowsClipboard final : public ClipboardEndpoint {
public:
    using Log = std::function<void(const std::string &)>;

    // enabled must outlive this. Throws if the clipboard cannot be watched.
    WindowsClipboard(const std::atomic<bool> &enabled, Log log);
    ~WindowsClipboard() override;
    WindowsClipboard(const WindowsClipboard &) = delete;
    WindowsClipboard &operator=(const WindowsClipboard &) = delete;

    bool enabled() const override { return enabled_; }
    void begin(std::shared_ptr<ClipboardExchange> exchange) override;
    void end() override;
    uint32_t read(uint64_t copy, uint32_t format, std::vector<uint8_t> &contents) override;
    void offered(uint32_t change, uint32_t formats) override;

private:
    struct Impl;
    const std::atomic<bool> &enabled_;
    std::unique_ptr<Impl> impl_;
};

}
