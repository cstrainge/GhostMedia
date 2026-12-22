// Plays a tone into the installed GhostMedia endpoint and captures it back, checking
// the signal and the endpoint's clock. Needs the driver, so it is run by hand:
//   GhostMediaWinEndpointTests [seconds]
#include <windows.h>

#include <initguid.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <propvarutil.h>
#include <functiondiscoverykeys_devpkey.h> // Needs the headers above.
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

constexpr double kToneStep = 2.0 * std::numbers::pi * 1000.0 / 48000.0;

void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(result));
        throw std::runtime_error(std::string(what) + " failed: " + code);
    }
}

ComPtr<IMMDevice> find_endpoint() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    require(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
            "device enumerator");
    ComPtr<IMMDeviceCollection> devices;
    require(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices), "device list");
    UINT count = 0u;
    require(devices->GetCount(&count), "device count");
    for (UINT index = 0u; index < count; ++index) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        PROPVARIANT name;
        PropVariantInit(&name);
        if (SUCCEEDED(devices->Item(index, &device)) &&
            SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties)) &&
            SUCCEEDED(properties->GetValue(PKEY_DeviceInterface_FriendlyName, &name))) {
            const bool match = name.vt == VT_LPWSTR && std::wstring(name.pwszVal) == L"GhostMedia";
            PropVariantClear(&name);
            if (match) {
                return device;
            }
        }
    }
    throw std::runtime_error("no active GhostMedia endpoint; is the driver installed?");
}

int run(int seconds) {
    const ComPtr<IMMDevice> device = find_endpoint();
    WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
    constexpr DWORD kConvert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    ComPtr<IAudioClient> player;
    ComPtr<IAudioRenderClient> output;
    ComPtr<IAudioClock> clock;
    require(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &player), "open for playing");
    require(player->Initialize(AUDCLNT_SHAREMODE_SHARED, kConvert | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0,
                               &format, nullptr), "start playing");
    require(player->SetEventHandle(ready), "playback event");
    require(player->GetService(IID_PPV_ARGS(&output)), "playback buffer");
    require(player->GetService(IID_PPV_ARGS(&clock)), "playback clock");
    UINT32 capacity = 0u;
    require(player->GetBufferSize(&capacity), "playback buffer size");

    ComPtr<IAudioClient> recorder;
    ComPtr<IAudioCaptureClient> input;
    require(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &recorder), "open for capture");
    require(recorder->Initialize(AUDCLNT_SHAREMODE_SHARED, kConvert | AUDCLNT_STREAMFLAGS_LOOPBACK, 2'000'000, 0,
                                 &format, nullptr), "start capture");
    require(recorder->GetService(IID_PPV_ARGS(&input)), "capture buffer");

    std::vector<float> captured;
    uint64_t played = 0u;
    uint32_t discontinuities = 0u;
    int timeouts = 0;
    UINT64 frequency = 0u;
    require(clock->GetFrequency(&frequency), "clock frequency");
    UINT64 first_position = 0u, first_time = 0u, last_position = 0u, last_time = 0u;
    double worst_ms = 0.0;

    const auto fill = [&] {
        UINT32 queued = 0u;
        require(player->GetCurrentPadding(&queued), "playback level");
        const UINT32 frames = capacity - queued;
        BYTE *data = nullptr;
        require(output->GetBuffer(frames, &data), "get playback buffer");
        auto *samples = reinterpret_cast<float *>(data);
        for (UINT32 frame = 0u; frame < frames; ++frame, ++played) {
            const auto sample = static_cast<float>(0.25 * std::sin(kToneStep * static_cast<double>(played % 48u)));
            samples[2u * frame] = sample;
            samples[2u * frame + 1u] = -sample; // Opposite phase shows that the channels stay separate.
        }
        require(output->ReleaseBuffer(frames, 0), "release playback buffer");
    };

    fill();
    require(recorder->Start(), "run capture");
    require(player->Start(), "run playback");
    const ULONGLONG began = GetTickCount64();
    while (GetTickCount64() - began < static_cast<ULONGLONG>(seconds) * 1000u) {
        if (WaitForSingleObject(ready, 200) != WAIT_OBJECT_0) {
            ++timeouts;
            continue;
        }
        fill();
        UINT64 position = 0u, time = 0u;
        if (clock->GetPosition(&position, &time) == S_OK && GetTickCount64() - began > 1000u) {
            if (first_time == 0u) {
                first_position = position;
                first_time = time;
            }
            last_position = position;
            last_time = time;
            const double by_position = static_cast<double>(position - first_position) / static_cast<double>(frequency);
            const double by_time = static_cast<double>(time - first_time) / 1e7;
            worst_ms = (std::max)(worst_ms, std::abs(by_position - by_time) * 1000.0);
        }
        UINT32 available = 0u;
        while (SUCCEEDED(input->GetNextPacketSize(&available)) && available != 0u) {
            BYTE *data = nullptr;
            UINT32 frames = 0u;
            DWORD flags = 0u;
            require(input->GetBuffer(&data, &frames, &flags, nullptr, nullptr), "get captured audio");
            if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0u && !captured.empty()) {
                ++discontinuities;
            }
            const auto *samples = reinterpret_cast<const float *>(data);
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0u) {
                captured.insert(captured.end(), 2u * frames, 0.0f);
            } else {
                captured.insert(captured.end(), samples, samples + 2u * frames);
            }
            require(input->ReleaseBuffer(frames), "release captured audio");
        }
    }
    player->Stop();
    recorder->Stop();
    CloseHandle(ready);

    // Every sample of a clean 1 kHz tone equals the one 48 frames earlier.
    size_t frames = captured.size() / 2u;
    size_t broken = 0u;
    float peak = 0.0f;
    size_t crossed = 0u;
    for (size_t frame = 48'000u; frame < frames; ++frame) {
        const float left = captured[2u * frame];
        const float right = captured[2u * frame + 1u];
        peak = (std::max)(peak, std::abs(left));
        broken += std::abs(left - captured[2u * (frame - 48u)]) > 0.001f ? 1u : 0u;
        crossed += std::abs(left + right) > 0.001f ? 1u : 0u;
    }
    const double rate = last_time == first_time ? 0.0
        : static_cast<double>(last_position - first_position) / static_cast<double>(frequency) /
              (static_cast<double>(last_time - first_time) / 1e7);
    const double error_ppm = (rate - 1.0) * 1e6;
    std::cout << "captured " << frames << " frames, peak " << peak << ", broken samples " << broken
              << ", channel errors " << crossed << ", discontinuities " << discontinuities << ", missed events "
              << timeouts << ", clock error " << error_ppm << " ppm, worst position error " << worst_ms << " ms\n";
    const bool passed = frames > static_cast<size_t>(seconds) * 47'000u && peak > 0.24f && peak < 0.26f &&
                        broken == 0u && crossed == 0u && discontinuities == 0u && timeouts == 0 &&
                        std::abs(error_ppm) < 2000.0 / seconds && worst_ms < 5.0;
    std::cout << (passed ? "PASS" : "FAIL") << '\n';
    return passed ? 0 : 1;
}

}

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? std::clamp(std::atoi(argv[1]), 3, 3600) : 10;
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int result = 1;
    try {
        require(initialized, "COM");
        result = run(seconds);
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
    }
    if (SUCCEEDED(initialized)) {
        CoUninitialize();
    }
    return result;
}
