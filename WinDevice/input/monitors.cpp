#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "monitors.h"

#include <windows.h>

#include <algorithm>
#include <numeric>

namespace ghostmedia::win {
namespace {

struct Found {
    gm_monitor monitor{};
    std::wstring name;
};

BOOL CALLBACK add(HMONITOR handle, HDC, LPRECT, LPARAM context) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(handle, &info)) {
        const RECT &area = info.rcMonitor; // In real pixels, because the thread is aware of the scale.
        Found found;
        found.monitor.main = (info.dwFlags & MONITORINFOF_PRIMARY) != 0u ? 1u : 0u;
        found.monitor.x = area.left;
        found.monitor.y = area.top;
        found.monitor.width = found.monitor.pixel_width = static_cast<uint32_t>(area.right - area.left);
        found.monitor.height = found.monitor.pixel_height = static_cast<uint32_t>(area.bottom - area.top);
        // The device's path names this monitor at this connector. "\\.\DISPLAY1" can change.
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        found.name = EnumDisplayDevicesW(info.szDevice, 0u, &device, EDD_GET_DEVICE_INTERFACE_NAME) && device.DeviceID[0] != L'\0'
                         ? device.DeviceID
                         : info.szDevice;
        reinterpret_cast<std::vector<Found> *>(context)->push_back(std::move(found));
    }
    return TRUE;
}

}

std::vector<uint32_t> monitor_ids(const std::vector<std::wstring> &names) {
    std::vector<size_t> order(names.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return names[a] < names[b]; });
    std::vector<uint32_t> ids(names.size(), 0u);
    for (const size_t index : order) {
        uint32_t id = 2'166'136'261u; // FNV-1a
        const auto mix = [&id](uint32_t value) { id = (id ^ value) * 16'777'619u; };
        for (const wchar_t letter : names[index]) {
            mix(static_cast<uint32_t>(letter) & 0xFFu);
            mix(static_cast<uint32_t>(letter) >> 8u);
        }
        while (id == 0u || std::find(ids.begin(), ids.end(), id) != ids.end()) {
            ++id;
        }
        ids[index] = id;
    }
    return ids;
}

std::vector<gm_monitor> read_monitors() {
    std::vector<Found> found;
    EnumDisplayMonitors(nullptr, nullptr, add, reinterpret_cast<LPARAM>(&found));
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) {
        if (a.monitor.main != b.monitor.main) {
            return a.monitor.main > b.monitor.main;
        }
        return a.monitor.x != b.monitor.x ? a.monitor.x < b.monitor.x : a.monitor.y < b.monitor.y;
    });
    if (found.size() > GM_MAX_MONITORS) {
        found.resize(GM_MAX_MONITORS);
    }
    std::vector<std::wstring> names;
    for (const Found &item : found) {
        names.push_back(item.name);
    }
    const std::vector<uint32_t> ids = monitor_ids(names);
    std::vector<gm_monitor> monitors;
    for (size_t index = 0u; index < found.size(); ++index) {
        found[index].monitor.id = ids[index];
        monitors.push_back(found[index].monitor);
    }
    return monitors;
}

}
