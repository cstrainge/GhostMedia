// The wave filter: one 48 kHz stereo 16-bit render stream. Windows writes audio
// straight into the stream's buffer. This code only advances the play position in
// real time and signals the end of each period, so playback never waits on anything.
//
// All code and data here stay resident: some of it runs at DISPATCH_LEVEL.
#include "driver.h"
#include "render_clock.h"

namespace {

using namespace ghostmedia::driver;

KSDATARANGE_AUDIO pcm_range = {
    {sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
     STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
     STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
     STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)},
    kChannels, kBitsPerSample, kBitsPerSample, kSampleRate, kSampleRate};

KSDATARANGE analog_range = {
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)};

PKSDATARANGE pcm_ranges[] = {reinterpret_cast<PKSDATARANGE>(&pcm_range)};
PKSDATARANGE analog_ranges[] = {&analog_range};

PCPIN_DESCRIPTOR pins[] = {
    {1, 1, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(pcm_ranges), pcm_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR connections[] = {
    {PCFILTER_NODE, kWavePinRender, PCFILTER_NODE, kWavePinBridge}};

PCFILTER_DESCRIPTOR description = {
    0, nullptr,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(pins), pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(connections), connections,
    0, nullptr};

bool format_supported(const KSDATAFORMAT *format) {
    if (format->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(format->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(format->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) ||
        !IsEqualGUIDAligned(format->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
        return false;
    }
    const WAVEFORMATEX &wave = reinterpret_cast<const KSDATAFORMAT_WAVEFORMATEX *>(format)->WaveFormatEx;
    if (wave.nChannels != kChannels || wave.nSamplesPerSec != kSampleRate ||
        wave.wBitsPerSample != kBitsPerSample || wave.nBlockAlign != kBytesPerFrame) {
        return false;
    }
    if (wave.wFormatTag == WAVE_FORMAT_PCM) {
        return true;
    }
    if (wave.wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        format->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE) ||
        wave.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        return false;
    }
    const auto &extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE &>(wave);
    return IsEqualGUIDAligned(extensible.SubFormat, KSDATAFORMAT_SUBTYPE_PCM) &&
           extensible.Samples.wValidBitsPerSample == kBitsPerSample;
}

ULONGLONG ticks_now() {
    return static_cast<ULONGLONG>(KeQueryPerformanceCounter(nullptr).QuadPart);
}

EXT_CALLBACK on_timer;

class WaveStream final : public RefCounted<IMiniportWaveRTStreamNotification> {
public:
    WaveStream() { KeInitializeSpinLock(&lock_); }
    ~WaveStream() override;
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;

    NTSTATUS initialize(PPORTWAVERTSTREAM port);
    void tick();

private:
    static constexpr ULONG kMaxEvents = 8u;

    PPORTWAVERTSTREAM port_ = nullptr;
    PEX_TIMER timer_ = nullptr;
    KSSTATE state_ = KSSTATE_STOP; // Only used by SetState, which PortCls serializes.

    KSPIN_LOCK lock_; // Guards everything below.
    RenderClock clock_;
    ULONG buffer_bytes_ = 0u;
    ULONG period_bytes_ = 0u; // Zero when Windows did not ask for notifications.
    ULONGLONG periods_signaled_ = 0u;
    PKEVENT events_[kMaxEvents] = {};
};

WaveStream::~WaveStream() {
    if (timer_ != nullptr) {
        ExDeleteTimer(timer_, TRUE, TRUE, nullptr); // Also waits for a running callback.
    }
    if (port_ != nullptr) {
        port_->Release();
    }
}

NTSTATUS WaveStream::initialize(PPORTWAVERTSTREAM port) {
    port_ = port;
    port_->AddRef();
    LARGE_INTEGER frequency;
    KeQueryPerformanceCounter(&frequency);
    clock_.reset(static_cast<ULONGLONG>(frequency.QuadPart));
    timer_ = ExAllocateTimer(on_timer, this, EX_TIMER_HIGH_RESOLUTION);
    return timer_ == nullptr ? STATUS_INSUFFICIENT_RESOURCES : STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveStream::QueryInterface(REFIID interface_id, PVOID *object) {
    if (IsEqualGUIDAligned(interface_id, IID_IUnknown) ||
        IsEqualGUIDAligned(interface_id, IID_IMiniportWaveRTStream) ||
        IsEqualGUIDAligned(interface_id, IID_IMiniportWaveRTStreamNotification)) {
        *object = static_cast<PMINIPORTWAVERTSTREAMNOTIFICATION>(this);
        AddRef();
        return STATUS_SUCCESS;
    }
    *object = nullptr;
    return STATUS_INVALID_PARAMETER;
}

VOID on_timer(PEX_TIMER, PVOID context) {
    static_cast<WaveStream *>(context)->tick();
}

// Runs every millisecond at DISPATCH_LEVEL while the stream runs.
void WaveStream::tick() {
    KeAcquireSpinLockAtDpcLevel(&lock_);
    if (clock_.running() && period_bytes_ != 0u) {
        const ULONGLONG periods = clock_.frames(ticks_now()) * kBytesPerFrame / period_bytes_;
        if (periods != periods_signaled_) {
            periods_signaled_ = periods;
            for (PKEVENT event : events_) {
                if (event != nullptr) {
                    KeSetEvent(event, IO_NO_INCREMENT, FALSE);
                }
            }
        }
    }
    KeReleaseSpinLockFromDpcLevel(&lock_);
}

STDMETHODIMP_(NTSTATUS) WaveStream::SetState(KSSTATE state) {
    KIRQL irql;
    if (state == KSSTATE_RUN && state_ != KSSTATE_RUN) {
        KeAcquireSpinLock(&lock_, &irql);
        clock_.start(ticks_now());
        KeReleaseSpinLock(&lock_, irql);
        constexpr LONGLONG kMillisecond = 10'000; // In 100 ns units.
        ExSetTimer(timer_, -kMillisecond, kMillisecond, nullptr);
    } else if (state != KSSTATE_RUN && state_ == KSSTATE_RUN) {
        ExCancelTimer(timer_, nullptr);
        KeAcquireSpinLock(&lock_, &irql);
        clock_.pause(ticks_now());
        KeReleaseSpinLock(&lock_, irql);
    }
    if (state == KSSTATE_STOP) {
        LARGE_INTEGER frequency;
        KeQueryPerformanceCounter(&frequency);
        KeAcquireSpinLock(&lock_, &irql);
        clock_.reset(static_cast<ULONGLONG>(frequency.QuadPart));
        periods_signaled_ = 0u;
        KeReleaseSpinLock(&lock_, irql);
    }
    state_ = state;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveStream::GetPosition(PKSAUDIO_POSITION position) {
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    const ULONGLONG offset =
        buffer_bytes_ == 0u ? 0u : clock_.frames(ticks_now()) * kBytesPerFrame % buffer_bytes_;
    KeReleaseSpinLock(&lock_, irql);
    position->PlayOffset = offset;
    position->WriteOffset = offset;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveStream::SetFormat(PKSDATAFORMAT) {
    return STATUS_NOT_SUPPORTED; // The endpoint has one fixed format.
}

STDMETHODIMP_(NTSTATUS) WaveStream::AllocateBufferWithNotification(ULONG notifications, ULONG requested,
                                                                   PMDL *mdl, ULONG *actual, ULONG *offset,
                                                                   MEMORY_CACHING_TYPE *caching) {
    const ULONG bytes = usable_buffer_bytes(requested, notifications);
    if (bytes == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    PHYSICAL_ADDRESS highest;
    highest.QuadPart = MAXLONGLONG;
    PMDL pages = port_->AllocatePagesForMdl(highest, bytes);
    if (pages == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    buffer_bytes_ = bytes;
    period_bytes_ = bytes / notifications;
    KeReleaseSpinLock(&lock_, irql);
    *mdl = pages;
    *actual = bytes;
    *offset = 0u;
    *caching = MmCached;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(VOID) WaveStream::FreeAudioBuffer(PMDL mdl, ULONG) {
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    buffer_bytes_ = 0u;
    period_bytes_ = 0u;
    KeReleaseSpinLock(&lock_, irql);
    if (mdl != nullptr) {
        port_->FreePagesFromMdl(mdl);
    }
}

STDMETHODIMP_(NTSTATUS) WaveStream::AllocateAudioBuffer(ULONG requested, PMDL *mdl, ULONG *actual,
                                                        ULONG *offset, MEMORY_CACHING_TYPE *caching) {
    const NTSTATUS status = AllocateBufferWithNotification(1u, requested, mdl, actual, offset, caching);
    if (NT_SUCCESS(status)) {
        KIRQL irql;
        KeAcquireSpinLock(&lock_, &irql);
        period_bytes_ = 0u;
        KeReleaseSpinLock(&lock_, irql);
    }
    return status;
}

STDMETHODIMP_(VOID) WaveStream::FreeBufferWithNotification(PMDL mdl, ULONG size) {
    FreeAudioBuffer(mdl, size);
}

STDMETHODIMP_(NTSTATUS) WaveStream::RegisterNotificationEvent(PKEVENT event) {
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    PKEVENT *free_slot = nullptr;
    for (PKEVENT &slot : events_) {
        if (slot == event) {
            free_slot = nullptr;
            status = STATUS_UNSUCCESSFUL; // Already registered.
            break;
        }
        if (slot == nullptr && free_slot == nullptr) {
            free_slot = &slot;
        }
    }
    if (free_slot != nullptr) {
        *free_slot = event;
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&lock_, irql);
    return status;
}

STDMETHODIMP_(NTSTATUS) WaveStream::UnregisterNotificationEvent(PKEVENT event) {
    NTSTATUS status = STATUS_NOT_FOUND;
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    for (PKEVENT &slot : events_) {
        if (slot == event) {
            slot = nullptr;
            status = STATUS_SUCCESS;
            break;
        }
    }
    KeReleaseSpinLock(&lock_, irql);
    return status;
}

STDMETHODIMP_(NTSTATUS) WaveStream::GetClockRegister(PKSRTAUDIO_HWREGISTER) {
    return STATUS_NOT_IMPLEMENTED; // Windows then asks GetPosition instead.
}

STDMETHODIMP_(NTSTATUS) WaveStream::GetPositionRegister(PKSRTAUDIO_HWREGISTER) {
    return STATUS_NOT_IMPLEMENTED;
}

STDMETHODIMP_(VOID) WaveStream::GetHWLatency(PKSRTAUDIO_HWLATENCY latency) {
    latency->FifoSize = 0u;
    latency->ChipsetDelay = 0u;
    latency->CodecDelay = 0u;
}

class WaveMiniport final : public RefCounted<IMiniportWaveRT> {
public:
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportWaveRT;
};

STDMETHODIMP_(NTSTATUS) WaveMiniport::QueryInterface(REFIID interface_id, PVOID *object) {
    if (IsEqualGUIDAligned(interface_id, IID_IUnknown) || IsEqualGUIDAligned(interface_id, IID_IMiniport) ||
        IsEqualGUIDAligned(interface_id, IID_IMiniportWaveRT)) {
        *object = static_cast<PMINIPORTWAVERT>(this);
        AddRef();
        return STATUS_SUCCESS;
    }
    *object = nullptr;
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS) WaveMiniport::GetDescription(PPCFILTER_DESCRIPTOR *filter) {
    *filter = &description;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveMiniport::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID,
                                                            PULONG) {
    return STATUS_NOT_IMPLEMENTED; // PortCls then picks the only format.
}

STDMETHODIMP_(NTSTATUS) WaveMiniport::Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) {
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveMiniport::NewStream(PMINIPORTWAVERTSTREAM *stream, PPORTWAVERTSTREAM port, ULONG pin,
                                                BOOLEAN capture, PKSDATAFORMAT format) {
    *stream = nullptr;
    if (pin != kWavePinRender || capture) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!format_supported(format)) {
        return STATUS_NO_MATCH;
    }
    auto *created = new (kPoolTag) WaveStream();
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    const NTSTATUS status = created->initialize(port);
    if (!NT_SUCCESS(status)) {
        created->Release();
        return status;
    }
    *stream = created;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveMiniport::GetDeviceDescription(PDEVICE_DESCRIPTION device) {
    RtlZeroMemory(device, sizeof(*device));
    device->Master = TRUE;
    device->ScatterGather = TRUE;
    device->Dma32BitAddresses = TRUE;
    device->InterfaceType = PCIBus;
    device->MaximumLength = MAXULONG;
    return STATUS_SUCCESS;
}

}

NTSTATUS create_wave_miniport(PUNKNOWN *miniport) {
    auto *created = new (kPoolTag) WaveMiniport();
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *miniport = static_cast<PMINIPORTWAVERT>(created);
    return STATUS_SUCCESS;
}
