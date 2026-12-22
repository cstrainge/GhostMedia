#include "microphone_device.h"

#define NOMINMAX
#include <windows.h>

#include <cfgmgr32.h>
#include <initguid.h>
#include <ks.h>
#include <ksmedia.h>

#include "../driver/microphone_interface.h"

#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ghostmedia::win {
namespace {

// The driver's INF gives the filter this reference string, which ends its path.
constexpr std::wstring_view kFilterName = L"\\wavemicrophone";

[[noreturn]] void fail(const char *operation, DWORD error) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

DWORD property(HANDLE device, ULONG id, ULONG flags, void *data, DWORD size) {
    KSPROPERTY request{};
    request.Set = kGhostMediaMicrophoneProperties;
    request.Id = id;
    request.Flags = flags;
    DWORD returned = 0u;
    if (!DeviceIoControl(device, IOCTL_KS_PROPERTY, &request, sizeof(request), data, size, &returned, nullptr)) {
        fail("GhostMedia microphone", GetLastError());
    }
    return returned;
}

std::wstring find_filter() {
    GUID category = KSCATEGORY_CAPTURE;
    std::vector<wchar_t> paths;
    CONFIGRET result = CR_BUFFER_SMALL;
    while (result == CR_BUFFER_SMALL) { // The list can grow between the two calls.
        ULONG length = 0u;
        result = CM_Get_Device_Interface_List_SizeW(&length, &category, nullptr,
                                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result != CR_SUCCESS) {
            break;
        }
        paths.assign(length, L'\0');
        result = CM_Get_Device_Interface_ListW(&category, nullptr, paths.data(), length,
                                               CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    }
    if (result != CR_SUCCESS) {
        fail("list audio devices", CM_MapCrToWin32Err(result, ERROR_GEN_FAILURE));
    }
    for (const wchar_t *path = paths.data(); *path != L'\0'; path += std::wstring_view(path).size() + 1u) {
        const std::wstring_view text(path);
        if (text.size() > kFilterName.size() &&
            CompareStringOrdinal(text.data() + text.size() - kFilterName.size(),
                                 static_cast<int>(kFilterName.size()), kFilterName.data(),
                                 static_cast<int>(kFilterName.size()), TRUE) == CSTR_EQUAL) {
            return std::wstring(text);
        }
    }
    fail("find the GhostMedia microphone", ERROR_DEV_NOT_EXIST);
}

}

MicrophoneDevice::MicrophoneDevice() {
    handle_ = CreateFileW(find_filter().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
        fail("open the GhostMedia microphone", GetLastError());
    }
    try {
        (void)state(); // Also checks that the driver speaks the same version.
    } catch (...) {
        CloseHandle(handle_);
        throw;
    }
}

MicrophoneDevice::~MicrophoneDevice() {
    CloseHandle(handle_);
}

MicrophoneState MicrophoneDevice::state() const {
    GhostMediaMicrophoneState raw{};
    if (property(handle_, kGhostMediaMicrophoneStatus, KSPROPERTY_TYPE_GET, &raw, sizeof(raw)) != sizeof(raw) ||
        raw.version != kGhostMediaMicrophoneVersion) {
        fail("GhostMedia microphone version", ERROR_REVISION_MISMATCH);
    }
    return {raw.recording != 0u, raw.recordings,    raw.queued_frames,
            raw.recorded_frames, raw.silent_frames, raw.dropped_frames};
}

void MicrophoneDevice::write(std::span<const int16_t> samples) const {
    if (samples.empty() || samples.size() > kMaxFrames) {
        throw std::invalid_argument("microphone audio must be 1 to 4800 frames");
    }
    // The driver only reads the data; the call takes a writable pointer for both directions.
    (void)property(handle_, kGhostMediaMicrophoneAudio, KSPROPERTY_TYPE_SET,
                   const_cast<int16_t *>(samples.data()), static_cast<DWORD>(samples.size_bytes()));
}

}
