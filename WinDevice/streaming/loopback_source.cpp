#include "loopback_source.h"

#include "packet_pacer.h"

#include <ghostmedia/gm_core.h>

#define NOMINMAX
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <chrono>
#include <stdexcept>
#include <utility>

namespace ghostmedia::win {
namespace {
using Microsoft::WRL::ComPtr;

constexpr DWORD kRetryMs = 1000;

void require(HRESULT result, const char *operation) {
    if (FAILED(result)) {
        char code[16]{};
        (void)sprintf_s(code, "0x%08lx", static_cast<unsigned long>(result));
        throw std::runtime_error(std::string(operation) + " failed (" + code + ')');
    }
}

std::wstring device_id(IMMDevice *device) {
    LPWSTR text = nullptr;
    require(device->GetId(&text), "audio device ID");
    std::wstring id(text);
    CoTaskMemFree(text);
    return id;
}

struct Handle {
    HANDLE value;
    ~Handle() { CloseHandle(value); }
};

}

LoopbackSource::LoopbackSource(Log log)
    : log_(std::move(log)), stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    if (stop_event_ == nullptr) {
        throw std::runtime_error("could not create the capture stop event");
    }
    thread_ = std::thread([this] { capture_thread(); });
}

LoopbackSource::~LoopbackSource() {
    SetEvent(stop_event_);
    thread_.join();
    CloseHandle(stop_event_);
}

namespace {

class Tap final : public AudioSource {
public:
    explicit Tap(std::shared_ptr<CaptureQueue> queue) : queue_(std::move(queue)) {}
    void render(uint64_t, PcmPacket &packet) override { queue_->pop(packet); }

private:
    const std::shared_ptr<CaptureQueue> queue_;
};

}

std::unique_ptr<AudioSource> LoopbackSource::tap() {
    auto queue = std::make_shared<CaptureQueue>();
    const std::lock_guard lock(taps_mutex_);
    std::erase_if(taps_, [](const auto &each) { return each.expired(); });
    taps_.push_back(queue);
    return std::make_unique<Tap>(std::move(queue));
}

void LoopbackSource::push(const float *samples, size_t frames) {
    queue_.push(samples, frames);
    const std::lock_guard lock(taps_mutex_);
    for (const auto &each : taps_) {
        if (const auto queue = each.lock()) {
            queue->push(samples, frames);
        }
    }
}

void LoopbackSource::clear() {
    queue_.clear();
    const std::lock_guard lock(taps_mutex_);
    for (const auto &each : taps_) {
        if (const auto queue = each.lock()) {
            queue->clear();
        }
    }
}

void LoopbackSource::render(uint64_t, PcmPacket &packet) {
    queue_.pop(packet);
}

CaptureStats LoopbackSource::stats() const {
    return queue_.stats();
}

void LoopbackSource::capture_thread() {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        const AudioThreadPriority priority;
        while (WaitForSingleObject(stop_event_, 0) == WAIT_TIMEOUT) {
            DWORD retry_ms = 0;
            try {
                capture_device();
            } catch (const std::exception &error) {
                if (last_problem_ != error.what()) {
                    last_problem_ = error.what();
                    log_("system audio unavailable, sending silence: " + last_problem_);
                }
                retry_ms = kRetryMs;
            }
            clear();
            (void)WaitForSingleObject(stop_event_, retry_ms);
        }
    }
    if (SUCCEEDED(initialized)) {
        CoUninitialize();
    }
}

// Captures one device until stopped or until it is no longer the default.
void LoopbackSource::capture_device() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    require(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)),
            "audio device enumerator");
    ComPtr<IMMDevice> device;
    require(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device), "default output device");
    const std::wstring id = device_id(device.Get());
    ComPtr<IAudioClient> client;
    require(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void **>(client.GetAddressOf())),
            "audio client");

    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = kChannels;
    format.nSamplesPerSec = GM_AUDIO_SAMPLE_RATE_HZ;
    format.wBitsPerSample = 32;
    format.nBlockAlign = static_cast<WORD>(kChannels * sizeof(float));
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    // Windows converts from the device's own rate and channel layout.
    constexpr DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    require(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr), "loopback capture");
    const Handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    require(client->SetEventHandle(ready.value), "capture event");
    ComPtr<IAudioCaptureClient> capture;
    require(client->GetService(IID_PPV_ARGS(&capture)), "capture service");
    require(client->Start(), "capture start");
    last_problem_.clear();
    log_("capturing system audio");

    auto next_device_check = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    const HANDLE events[] = {stop_event_, ready.value};
    for (;;) {
        // No events arrive while nothing plays, so wake up to check the device.
        if (WaitForMultipleObjects(2, events, FALSE, kRetryMs) == WAIT_OBJECT_0) {
            break;
        }
        UINT32 pending = 0;
        require(capture->GetNextPacketSize(&pending), "capture");
        while (pending != 0) {
            BYTE *data = nullptr;
            UINT32 frames = 0;
            DWORD buffer_flags = 0;
            require(capture->GetBuffer(&data, &frames, &buffer_flags, nullptr, nullptr), "capture");
            const bool silent = (buffer_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
            push(silent ? nullptr : reinterpret_cast<const float *>(data), frames);
            require(capture->ReleaseBuffer(frames), "capture");
            require(capture->GetNextPacketSize(&pending), "capture");
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_device_check) {
            next_device_check = now + std::chrono::seconds(1);
            ComPtr<IMMDevice> current;
            require(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &current), "default output device");
            if (device_id(current.Get()) != id) {
                log_("default output device changed");
                break;
            }
        }
    }
    (void)client->Stop();
}

}
