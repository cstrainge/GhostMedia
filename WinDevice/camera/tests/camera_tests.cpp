// source <dll>    reads the camera source directly, without installing anything
// live [seconds]  shows the installed camera to this user and reads it as an application would
// show [seconds]  only shows it, for trying it in other applications
#include "camera_id.h"

#define NOMINMAX
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace ghostmedia::win;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

int failures = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        char text[160];
        std::snprintf(text, sizeof(text), "%s: 0x%08lx", what, static_cast<unsigned long>(result));
        throw std::runtime_error(text);
    }
}

// Reads frames and checks their size, rate and content.
void read_frames(IMFMediaSource *source, double seconds) {
    ComPtr<IMFSourceReader> reader;
    require(MFCreateSourceReaderFromMediaSource(source, nullptr, &reader), "source reader");
    const DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    ComPtr<IMFMediaType> type;
    require(reader->GetCurrentMediaType(video, &type), "media type");
    UINT32 width = 0u;
    UINT32 height = 0u;
    GUID format{};
    require(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height), "frame size");
    require(type->GetGUID(MF_MT_SUBTYPE, &format), "format");
    check(width == kCameraWidth && height == kCameraHeight && format == MFVideoFormat_NV12, "the format is 720p NV12");

    unsigned frames = 0u;
    unsigned changed = 0u;
    unsigned wrong_size = 0u;
    unsigned wrong_color = 0u;
    LONGLONG last_time = 0;
    unsigned out_of_order = 0u;
    uint64_t last_sum = 0u;
    Clock::time_point first{};
    const auto began = Clock::now();
    const auto length = std::chrono::duration<double>(seconds);
    while (first == Clock::time_point{} ? Clock::now() - began < std::chrono::seconds(10) : Clock::now() - first < length) {
        DWORD flags = 0u;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        require(reader->ReadSample(video, 0u, nullptr, &flags, &time, &sample), "read a frame");
        if ((flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) != 0u) {
            throw std::runtime_error("the camera stopped");
        }
        if (sample == nullptr) {
            continue;
        }
        if (first == Clock::time_point{}) {
            first = Clock::now();
        }
        ComPtr<IMFMediaBuffer> buffer;
        require(sample->ConvertToContiguousBuffer(&buffer), "frame data");
        BYTE *data = nullptr;
        DWORD size = 0u;
        require(buffer->Lock(&data, nullptr, &size), "lock a frame");
        if (size != width * height * 3u / 2u) {
            ++wrong_size;
        } else {
            uint64_t sum = 0u;
            for (UINT32 x = 0u; x < width; ++x) {
                sum = sum * 31u + data[x];
            }
            changed += sum != last_sum ? 1u : 0u;
            last_sum = sum;
            // The middle of the fourth bar is green unless the white line covers it.
            const size_t x = width * 7u / 16u;
            const BYTE luma = data[width * (height / 2u) + x];
            wrong_color += luma != 134u && luma != 235u ? 1u : 0u;
        }
        buffer->Unlock();
        out_of_order += frames != 0u && time <= last_time ? 1u : 0u;
        last_time = time;
        ++frames;
    }
    const double elapsed = std::chrono::duration<double>(Clock::now() - first).count();
    const double rate = frames == 0u ? 0.0 : (frames - 1u) / elapsed;
    std::printf("%u frames, %.1f per second, first after %.0f ms, %u changed\n", frames, rate,
                std::chrono::duration<double, std::milli>(first - began).count(), changed);
    check(rate > 28.0 && rate < 32.0, "about 30 frames per second");
    check(wrong_size == 0u, "every frame has the full size");
    check(wrong_color == 0u, "the colors are right");
    check(out_of_order == 0u, "the timestamps increase");
    check(changed + 1u >= frames, "the picture moves");
}

void test_source(const std::wstring &path) {
    const HMODULE library = LoadLibraryW(path.c_str());
    require(library == nullptr ? HRESULT_FROM_WIN32(GetLastError()) : S_OK, "load the DLL");
    const auto get_class = reinterpret_cast<HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, void **)>(
        reinterpret_cast<void *>(GetProcAddress(library, "DllGetClassObject")));
    require(get_class == nullptr ? E_NOINTERFACE : S_OK, "find DllGetClassObject");
    ComPtr<IClassFactory> factory;
    check(get_class(GUID_NULL, IID_PPV_ARGS(&factory)) == CLASS_E_CLASSNOTAVAILABLE, "another class is refused");
    require(get_class(kCameraSourceId, IID_PPV_ARGS(&factory)), "class factory");
    for (int round = 0; round < 2; ++round) { // The service opens and closes it repeatedly.
        ComPtr<IMFActivate> activate;
        require(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate)), "create");
        ComPtr<IMFMediaSource> source;
        require(activate->ActivateObject(IID_PPV_ARGS(&source)), "activate");
        read_frames(source.Get(), 2.0);
        require(activate->ShutdownObject(), "shut down");
        DWORD characteristics = 0u;
        check(FAILED(source->GetCharacteristics(&characteristics)), "it stays shut down");
    }
}

void test_live(double seconds, bool read) {
    ComPtr<IMFVirtualCamera> camera;
    require(MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                  MFVirtualCameraAccess_CurrentUser, kCameraName, kCameraSourceIdText, nullptr, 0u,
                                  &camera),
            "create the virtual camera");
    require(camera->Start(nullptr), "start the virtual camera");
    std::printf("the camera is available\n");
    if (!read) {
        std::fflush(stdout);
        Sleep(static_cast<DWORD>(seconds * 1000.0));
        (void)camera->Remove();
        (void)camera->Shutdown();
        return;
    }

    ComPtr<IMFAttributes> query;
    require(MFCreateAttributes(&query, 1u), "query");
    require(query->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID), "query");
    IMFActivate **devices = nullptr;
    UINT32 count = 0u;
    require(MFEnumDeviceSources(query.Get(), &devices, &count), "list cameras");
    ComPtr<IMFActivate> ours;
    for (UINT32 index = 0u; index < count; ++index) {
        wchar_t name[256]{};
        (void)devices[index]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, name, ARRAYSIZE(name), nullptr);
        std::printf("camera: %ls\n", name);
        if (std::wstring_view(name).starts_with(kCameraName)) {
            ours = devices[index];
        }
        devices[index]->Release();
    }
    CoTaskMemFree(devices);
    check(ours != nullptr, "Windows lists the camera");
    if (ours != nullptr) {
        ComPtr<IMFMediaSource> source;
        require(ours->ActivateObject(IID_PPV_ARGS(&source)), "open the camera");
        read_frames(source.Get(), seconds);
        (void)ours->ShutdownObject();
    }
    (void)camera->Remove();
    (void)camera->Shutdown();
}

}

int wmain(int count, wchar_t **arguments) {
    const std::wstring_view mode = count >= 2 ? arguments[1] : L"";
    try {
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
        require(MFStartup(MF_VERSION), "Media Foundation");
        if (mode == L"source" && count == 3) {
            test_source(arguments[2]);
        } else if (mode == L"live") {
            test_live(count == 3 ? std::stod(arguments[2]) : 5.0, true);
        } else if (mode == L"show") {
            test_live(count == 3 ? std::stod(arguments[2]) : 600.0, false);
        } else {
            std::printf("usage: GhostMediaWinCameraTests source <dll> | live [seconds] | show [seconds]\n");
            return 2;
        }
    } catch (const std::exception &error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
    std::printf(failures == 0 ? "passed\n" : "%d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
