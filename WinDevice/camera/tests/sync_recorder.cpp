// Records the GhostMedia camera and microphone together, as an app would, to compare when
// a clap is seen and heard. It writes to a folder on this PC only:
//   frames.gray   320x180 brightness pictures, one after another
//   frames.csv    when each picture arrived, in microseconds
//   audio.f32     mono 48 kHz float samples
//   audio.csv     for each packet: when it arrived, when Windows says it was recorded,
//                 its first sample's index, its length, and its flags

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#define NOMINMAX
#include <windows.h>

#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <functiondiscoverykeys_devpkey.h> // Needs the headers above.

namespace {
using Microsoft::WRL::ComPtr;

constexpr UINT32 kWidth = 1280u;
constexpr UINT32 kHeight = 720u;
constexpr UINT32 kStep = 4u;

void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        char text[160];
        std::snprintf(text, sizeof(text), "%s failed: 0x%08lx", what, static_cast<unsigned long>(result));
        throw std::runtime_error(text);
    }
}

int64_t now_us() {
    LARGE_INTEGER count{};
    LARGE_INTEGER frequency{};
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return count.QuadPart / frequency.QuadPart * 1'000'000 + count.QuadPart % frequency.QuadPart * 1'000'000 / frequency.QuadPart;
}

void record_camera(const std::filesystem::path &folder, int64_t end) {
    ComPtr<IMFAttributes> query;
    require(MFCreateAttributes(&query, 1u), "query");
    require(query->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID), "query");
    IMFActivate **devices = nullptr;
    UINT32 count = 0u;
    require(MFEnumDeviceSources(query.Get(), &devices, &count), "list cameras");
    ComPtr<IMFActivate> camera;
    for (UINT32 index = 0u; index < count; ++index) {
        wchar_t name[256]{};
        (void)devices[index]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, name, ARRAYSIZE(name), nullptr);
        if (std::wstring_view(name).starts_with(L"GhostMedia")) {
            camera = devices[index];
        }
        devices[index]->Release();
    }
    CoTaskMemFree(devices);
    if (camera == nullptr) {
        throw std::runtime_error("the GhostMedia camera is not there");
    }
    ComPtr<IMFMediaSource> source;
    require(camera->ActivateObject(IID_PPV_ARGS(&source)), "open the camera");
    ComPtr<IMFAttributes> options;
    require(MFCreateAttributes(&options, 1u), "options");
    require(options->SetUINT32(MF_LOW_LATENCY, TRUE), "options");
    ComPtr<IMFSourceReader> reader;
    require(MFCreateSourceReaderFromMediaSource(source.Get(), options.Get(), &reader), "source reader");
    std::ofstream pictures(folder / "frames.gray", std::ios::binary);
    std::ofstream times(folder / "frames.csv");
    std::vector<char> reduced(size_t{kWidth / kStep} * (kHeight / kStep));
    uint64_t frames = 0u;
    while (now_us() < end) {
        DWORD flags = 0u;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        require(reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0u, nullptr, &flags, &time, &sample),
                "read a frame");
        const int64_t arrived = now_us();
        if (sample == nullptr) {
            continue;
        }
        ComPtr<IMFMediaBuffer> buffer;
        require(sample->ConvertToContiguousBuffer(&buffer), "frame data");
        BYTE *data = nullptr;
        DWORD size = 0u;
        require(buffer->Lock(&data, nullptr, &size), "lock a frame");
        if (size >= kWidth * kHeight) {
            for (UINT32 y = 0u; y < kHeight / kStep; ++y) {
                for (UINT32 x = 0u; x < kWidth / kStep; ++x) {
                    reduced[size_t{y} * (kWidth / kStep) + x] = static_cast<char>(data[size_t{y} * kStep * kWidth + x * kStep]);
                }
            }
            pictures.write(reduced.data(), static_cast<std::streamsize>(reduced.size()));
            times << arrived << ',' << time / 10 << '\n';
            ++frames;
        }
        buffer->Unlock();
    }
    (void)camera->ShutdownObject();
    std::printf("%llu pictures\n", static_cast<unsigned long long>(frames));
}

void record_microphone(const std::filesystem::path &folder, int64_t end) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    require(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)), "audio devices");
    ComPtr<IMMDeviceCollection> devices;
    require(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &devices), "list microphones");
    UINT count = 0u;
    require(devices->GetCount(&count), "list microphones");
    ComPtr<IMMDevice> microphone;
    for (UINT index = 0u; index < count; ++index) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        PROPVARIANT name;
        PropVariantInit(&name);
        if (SUCCEEDED(devices->Item(index, &device)) && SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties)) &&
            SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR &&
            std::wstring_view(name.pwszVal).find(L"GhostMedia") != std::wstring_view::npos) {
            microphone = device;
        }
        (void)PropVariantClear(&name);
    }
    if (microphone == nullptr) {
        throw std::runtime_error("the GhostMedia microphone is not there");
    }
    ComPtr<IAudioClient> client;
    require(microphone->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf())),
            "microphone");
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 1;
    format.nSamplesPerSec = 48'000;
    format.wBitsPerSample = 32;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = 192'000;
    require(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                               AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                   AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                               0, 0, &format, nullptr),
            "open the microphone");
    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    require(client->SetEventHandle(ready), "microphone event");
    ComPtr<IAudioCaptureClient> capture;
    require(client->GetService(IID_PPV_ARGS(&capture)), "microphone service");
    require(client->Start(), "start the microphone");
    std::ofstream samples(folder / "audio.f32", std::ios::binary);
    std::ofstream times(folder / "audio.csv");
    uint64_t total = 0u;
    while (now_us() < end) {
        (void)WaitForSingleObject(ready, 200u);
        const int64_t arrived = now_us();
        UINT32 pending = 0u;
        require(capture->GetNextPacketSize(&pending), "record");
        while (pending != 0u) {
            BYTE *data = nullptr;
            UINT32 frames = 0u;
            DWORD flags = 0u;
            UINT64 position = 0u;
            UINT64 recorded = 0u; // In 100 ns units, on the same clock as now_us().
            require(capture->GetBuffer(&data, &frames, &flags, &position, &recorded), "record");
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0u) {
                const std::vector<float> silence(frames);
                samples.write(reinterpret_cast<const char *>(silence.data()), std::streamsize{frames} * 4);
            } else {
                samples.write(reinterpret_cast<const char *>(data), std::streamsize{frames} * 4);
            }
            times << arrived << ',' << recorded / 10u << ',' << total << ',' << frames << ',' << flags << '\n';
            total += frames;
            require(capture->ReleaseBuffer(frames), "record");
            require(capture->GetNextPacketSize(&pending), "record");
        }
    }
    (void)client->Stop();
    CloseHandle(ready);
    std::printf("%.1f s of sound\n", static_cast<double>(total) / 48'000.0);
}
}

int wmain(int count, wchar_t **arguments) {
    if (count != 3) {
        std::fprintf(stderr, "usage: GhostMediaWinSyncRecorder <folder> <seconds>\n");
        return 2;
    }
    const std::filesystem::path folder = arguments[1];
    std::filesystem::create_directories(folder);
    const int64_t end = now_us() + static_cast<int64_t>(std::wcstod(arguments[2], nullptr) * 1e6);
    std::atomic<bool> failed{false};
    const auto guarded = [&](auto &&record) {
        return std::thread([&failed, record, folder, end] {
            (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            (void)MFStartup(MF_VERSION, MFSTARTUP_LITE);
            try {
                record(folder, end);
            } catch (const std::exception &error) {
                std::fprintf(stderr, "%s\n", error.what());
                failed = true;
            }
            (void)MFShutdown();
            CoUninitialize();
        });
    };
    std::thread camera = guarded(record_camera);
    std::thread microphone = guarded(record_microphone);
    camera.join();
    microphone.join();
    return failed ? 1 : 0;
}
