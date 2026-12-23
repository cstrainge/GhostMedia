#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "release_guard.h"

#include "injector.h"

#include <ghostmedia/gm_core.h>

#include <windows.h>

#include <array>
#include <cwchar>
#include <string>
#include <vector>

namespace ghostmedia::win {
namespace {

constexpr wchar_t kArgument[] = L"--release-guard";
constexpr uint32_t kKeyboard = 0x07u;
constexpr uint32_t kMedia = 0x0Cu;

struct Held {
    std::array<volatile LONG, GM_INPUT_MAX_BUTTON + 1u> buttons;
    std::array<volatile LONG, 256u> keys;
    std::array<volatile LONG, 256u> media;
};

void close(HANDLE &handle) {
    if (handle != nullptr) {
        CloseHandle(handle);
        handle = nullptr;
    }
}

}

struct ReleaseGuard::Impl {
    HANDLE mapping = nullptr;
    HANDLE quit = nullptr;
    Held *held = nullptr;
    bool running = false;

    void mark(volatile LONG &slot, bool value) { InterlockedExchange(&slot, value ? 1 : 0); }

    void clear() {
        if (held != nullptr) {
            UnmapViewOfFile(held);
            held = nullptr;
        }
        close(mapping);
        close(quit);
    }
};

ReleaseGuard::ReleaseGuard() : impl_(std::make_unique<Impl>()) {}

ReleaseGuard::~ReleaseGuard() {
    if (impl_->running) {
        SetEvent(impl_->quit);
    }
    impl_->clear();
}

bool ReleaseGuard::start() {
    Impl &guard = *impl_;
    if (guard.running) {
        return true;
    }
    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE self = nullptr;
    guard.mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherited, PAGE_READWRITE, 0u, sizeof(Held), nullptr);
    guard.quit = CreateEventW(&inherited, TRUE, FALSE, nullptr);
    if (guard.mapping != nullptr) {
        guard.held = static_cast<Held *>(MapViewOfFile(guard.mapping, FILE_MAP_ALL_ACCESS, 0u, 0u, sizeof(Held)));
    }
    std::array<wchar_t, 32'768u> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (guard.held != nullptr && guard.quit != nullptr && length > 0u && length < path.size() &&
        DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE, TRUE, 0u)) {
        std::wstring command = L"\"" + std::wstring(path.data()) + L"\" " + kArgument;
        std::array<HANDLE, 3> handles{self, guard.quit, guard.mapping};
        for (const HANDLE handle : handles) {
            command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(handle));
        }
        // Only these three handles, and none of the app's connections.
        SIZE_T size = 0u;
        InitializeProcThreadAttributeList(nullptr, 1u, 0u, &size);
        std::vector<std::byte> storage(size);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1u, 0u, &size)) {
            PROCESS_INFORMATION process{};
            guard.running = UpdateProcThreadAttribute(startup.lpAttributeList, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                                      sizeof(handles), nullptr, nullptr) &&
                            CreateProcessW(path.data(), command.data(), nullptr, nullptr, TRUE,
                                           EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &process);
            DeleteProcThreadAttributeList(startup.lpAttributeList);
            close(process.hThread);
            close(process.hProcess);
        }
    }
    close(self);
    if (!guard.running) {
        guard.clear();
    }
    return guard.running;
}

void ReleaseGuard::button(uint32_t button, bool held) {
    if (impl_->held != nullptr && button < impl_->held->buttons.size()) {
        impl_->mark(impl_->held->buttons[button], held);
    }
}

void ReleaseGuard::key(KeyUsage key, bool held) {
    if (impl_->held != nullptr && key.usage < 256u && (key.page == kKeyboard || key.page == kMedia)) {
        impl_->mark((key.page == kKeyboard ? impl_->held->keys : impl_->held->media)[key.usage], held);
    }
}

std::optional<int> ReleaseGuard::run_if_asked() {
    const wchar_t *const at = std::wcsstr(GetCommandLineW(), kArgument);
    if (at == nullptr) {
        return std::nullopt;
    }
    std::array<HANDLE, 3> handles{};
    wchar_t *next = const_cast<wchar_t *>(at + std::size(kArgument) - 1u);
    for (HANDLE &handle : handles) {
        handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::wcstoull(next, &next, 10)));
        if (handle == nullptr) {
            return 2;
        }
    }
    const auto *const held = static_cast<const Held *>(MapViewOfFile(handles[2], FILE_MAP_READ, 0u, 0u, sizeof(Held)));
    if (held == nullptr) {
        return 2;
    }
    // The first program ended, or it no longer needs this one. Either way nothing may stay down.
    if (WaitForMultipleObjects(2u, handles.data(), FALSE, INFINITE) == WAIT_FAILED) {
        return 2;
    }
    for (uint32_t button = 1u; button < held->buttons.size(); ++button) {
        if (held->buttons[button] != 0) {
            inject_button(button, false);
        }
    }
    for (uint32_t usage = 0u; usage < 256u; ++usage) {
        if (held->keys[usage] != 0) {
            (void)inject_key({kKeyboard, usage}, false);
        }
        if (held->media[usage] != 0) {
            (void)inject_key({kMedia, usage}, false);
        }
    }
    return 0;
}

}
