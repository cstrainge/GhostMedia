// Pairs this PC with one GhostMedia server, such as a Mac. A person must run it and compare the IDs themselves.

#include "pairing_store.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <exception>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace ghostmedia::win;

std::string in_groups(const std::string &id) {
    std::string text;
    for (size_t index = 0u; index < id.size(); index += 4u) {
        text += (index == 0u ? "" : " ") + id.substr(index, 4u);
    }
    return text;
}

void show(const PairingStore &store, const SpkiDigest &own) {
    std::cout << "This PC's ID (GhostMedia protocol 1):\n\n    " << in_groups(encode_peer_id(own)) << "\n\n";
    if (const auto server = store.server()) {
        std::cout << "Paired with " << server->label << ":\n\n    " << in_groups(encode_peer_id(server->digest))
                  << "\n\n";
    } else {
        std::cout << "Not paired with a server yet.\n\n";
    }
}

int pair(const PairingStore &store, const SpkiDigest &own) {
    show(store, own);
    std::cout << "Enter this PC's ID in GhostMedia on the server, then paste the server's ID here.\n"
                 "Server's ID (or just Enter to stop): "
              << std::flush;
    std::string line;
    if (!std::getline(std::cin, line) || line.empty()) {
        std::cout << "Nothing changed.\n";
        return 1;
    }
    const std::optional<SpkiDigest> digest = decode_peer_id(line);
    if (!digest) {
        std::cerr << "That isn't a complete GhostMedia ID. It has 52 letters and digits.\n";
        return 1;
    }
    if (*digest == own) {
        std::cerr << "That is this PC's own ID. Copy the one shown on the server.\n";
        return 1;
    }
    std::cout << "\nCheck that the server shows exactly this ID:\n\n    " << in_groups(encode_peer_id(*digest))
              << "\n\nAllow this PC to connect to it" << (store.server() ? ", replacing the current pairing" : "")
              << "? [y/N] " << std::flush;
    if (!std::getline(std::cin, line) || (line != "y" && line != "Y" && line != "yes")) {
        std::cout << "Nothing changed.\n";
        return 1;
    }
    store.approve(*digest, "the server");
    std::cout << "Paired. This PC will remember it.\n";
    return 0;
}

}

// Keeps the window open when it exists only for this program.
struct KeepWindow {
    ~KeepWindow() {
        DWORD process = 0u;
        if (GetConsoleProcessList(&process, 1u) == 1u) {
            std::cout << "\nPress Enter to close this window." << std::flush;
            std::string line;
            std::cin.clear();
            (void)std::getline(std::cin, line);
        }
    }
};

int main(int argument_count, char **arguments) {
    const KeepWindow keep_window;
    const std::string_view command = argument_count == 2 ? arguments[1] : "";
    if (argument_count > 2 || (!command.empty() && command != "show" && command != "forget")) {
        std::cerr << "usage: GhostMediaPair [show|forget]\n"
                     "Without a command it pairs this PC with a server.\n";
        return 2;
    }
    try {
        const PairingStore store = PairingStore::for_current_user();
        if (command == "forget") {
            store.forget();
            std::cout << "This PC no longer trusts any server. Revoke this PC on the server too.\n";
            return 0;
        }
        const SpkiDigest own = identity_digest(store.load_or_create_identity().get());
        if (command == "show") {
            show(store, own);
            return 0;
        }
        return pair(store, own);
    } catch (const std::exception &error) {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
