#pragma once

#include <ghostmedia/gm_core.h>

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ghostmedia::win {

// What is remembered about the paired computer's place on the desk.
struct SavedDesk {
    std::optional<gm_desk_place> place; // Only one that a user has set.
    std::vector<gm_monitor> monitors;   // The other computer's, as last seen.
};

std::string to_text(const SavedDesk &desk);
SavedDesk desk_from_text(const std::string &text); // Leaves out what is not valid.

// How the paired computer stands beside this one. It is saved for that computer's identity,
// so it can be shown and changed while the two are not connected. Any thread may use it.
class DeskKeeper {
public:
    using Load = std::function<std::string(const std::string &key)>;
    using Save = std::function<void(const std::string &key, const std::string &text)>;
    using Arrange = std::function<void(const gm_desk_place &)>;

    struct View {
        bool paired = false;
        bool connected = false; // For the mouse and keyboard.
        std::string server;
        SavedDesk desk;
    };

    DeskKeeper(Load load, Save save) : load_(std::move(load)), save_(std::move(save)) {}

    void open(const std::string &key, const std::string &server);
    void close();
    std::optional<gm_desk_place> place() const;
    // Until disconnected() returns, changes go to the other computer through arrange, which
    // must only queue them.
    void connected(Arrange arrange);
    void disconnected();
    // What the two computers agreed on.
    void learned(const std::vector<gm_monitor> &monitors, const std::optional<gm_desk_place> &place);

    // The user moved the other computer. The revision is filled in here.
    void arrange(gm_desk_place place);
    View view() const;

private:
    void store(SavedDesk desk);

    const Load load_;
    const Save save_;
    mutable std::mutex mutex_;
    std::string key_;
    View view_;
    Arrange arrange_;
};

}
