// The wave filters: one 48 kHz 16-bit stream each, stereo for the speakers and mono for
// the microphone. Windows shares the stream's buffer. This code advances the position in
// real time, signals the end of each period, and for the microphone copies in whatever
// audio has been supplied, or silence. So neither endpoint ever waits on anything.
//
// All code and data here stay resident: some of it runs at DISPATCH_LEVEL.
#include "driver.h"
#include "microphone_interface.h"
#include "microphone_ring.h"
#include "render_clock.h"

namespace {

using namespace ghostmedia::driver;

NTSTATUS on_status(PPCPROPERTY_REQUEST request);
NTSTATUS on_audio(PPCPROPERTY_REQUEST request);

PCPROPERTY_ITEM microphone_properties[] = {
    {&kGhostMediaMicrophoneProperties, kGhostMediaMicrophoneStatus, PCPROPERTY_ITEM_FLAG_GET, on_status},
    {&kGhostMediaMicrophoneProperties, kGhostMediaMicrophoneAudio, PCPROPERTY_ITEM_FLAG_SET, on_audio},
};

DEFINE_PCAUTOMATION_TABLE_PROP(microphone_automation, microphone_properties);

KSDATARANGE analog_range = {
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)};

PKSDATARANGE analog_ranges[] = {&analog_range};

KSDATARANGE_AUDIO speaker_range = {
    {sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
     STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
     STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
     STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)},
    kSpeakerChannels, kBitsPerSample, kBitsPerSample, kSampleRate, kSampleRate};

PKSDATARANGE speaker_ranges[] = {reinterpret_cast<PKSDATARANGE>(&speaker_range)};

PCPIN_DESCRIPTOR speaker_pins[] = {
    {1, 1, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(speaker_ranges), speaker_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR speaker_connections[] = {
    {PCFILTER_NODE, kWavePinStream, PCFILTER_NODE, kWavePinBridge}};

PCFILTER_DESCRIPTOR speaker_description = {
    0, nullptr,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(speaker_pins), speaker_pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(speaker_connections), speaker_connections,
    0, nullptr};

KSDATARANGE_AUDIO microphone_range = {
    {sizeof(KSDATARANGE_AUDIO), 0, 0, 0,
     STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
     STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
     STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)},
    kMicrophoneChannels, kBitsPerSample, kBitsPerSample, kSampleRate, kSampleRate};

PKSDATARANGE microphone_ranges[] = {reinterpret_cast<PKSDATARANGE>(&microphone_range)};

PCPIN_DESCRIPTOR microphone_pins[] = {
    {1, 1, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(microphone_ranges), microphone_ranges,
      KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK, &KSCATEGORY_AUDIO, nullptr, {0}}},
    {0, 0, 0, nullptr,
     {0, nullptr, 0, nullptr, ARRAYSIZE(analog_ranges), analog_ranges,
      KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE, &KSCATEGORY_AUDIO, nullptr, {0}}},
};

PCCONNECTION_DESCRIPTOR microphone_connections[] = {
    {PCFILTER_NODE, kWavePinBridge, PCFILTER_NODE, kWavePinStream}};

PCFILTER_DESCRIPTOR microphone_description = {
    0, &microphone_automation,
    sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(microphone_pins), microphone_pins,
    sizeof(PCNODE_DESCRIPTOR), 0, nullptr,
    ARRAYSIZE(microphone_connections), microphone_connections,
    0, nullptr};

// Audio on its way from the supplying program to the recording stream. It belongs to
// the miniport, so it outlives any stream.
class MicrophoneFeed {
public:
    MicrophoneFeed() { KeInitializeSpinLock(&lock_); }

    // Starts each recording empty, so it never begins with old audio.
    void set_recording(bool recording) {
        KIRQL irql;
        KeAcquireSpinLock(&lock_, &irql);
        ring_.clear();
        state_.recording = recording ? 1u : 0u;
        state_.recordings += recording ? 1u : 0u;
        KeReleaseSpinLock(&lock_, irql);
    }

    void write(const short *samples, ULONG frames) {
        KIRQL irql;
        KeAcquireSpinLock(&lock_, &irql);
        if (state_.recording != 0u) {
            state_.dropped_frames += ring_.write(samples, frames);
        }
        KeReleaseSpinLock(&lock_, irql);
    }

    // Called at DISPATCH_LEVEL with the stream's lock held; the feed's lock is always
    // taken last.
    void read(short *samples, ULONG frames) {
        KeAcquireSpinLockAtDpcLevel(&lock_);
        state_.silent_frames += ring_.read(samples, frames);
        state_.recorded_frames += frames;
        KeReleaseSpinLockFromDpcLevel(&lock_);
    }

    GhostMediaMicrophoneState state() {
        KIRQL irql;
        KeAcquireSpinLock(&lock_, &irql);
        GhostMediaMicrophoneState copy = state_;
        copy.queued_frames = ring_.queued();
        KeReleaseSpinLock(&lock_, irql);
        copy.version = kGhostMediaMicrophoneVersion;
        return copy;
    }

private:
    KSPIN_LOCK lock_;
    MicrophoneRing ring_;
    GhostMediaMicrophoneState state_ = {};
};

bool format_supported(const KSDATAFORMAT *format, ULONG channels) {
    if (format->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(format->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(format->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) ||
        !IsEqualGUIDAligned(format->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
        return false;
    }
    const WAVEFORMATEX &wave = reinterpret_cast<const KSDATAFORMAT_WAVEFORMATEX *>(format)->WaveFormatEx;
    if (wave.nChannels != channels || wave.nSamplesPerSec != kSampleRate ||
        wave.wBitsPerSample != kBitsPerSample || wave.nBlockAlign != channels * kBytesPerSample) {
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
    // The miniport owns feed, which is null for the speakers, and outlives its streams.
    WaveStream(ULONG channels, MicrophoneFeed *feed) : bytes_per_frame_(channels * kBytesPerSample), feed_(feed) {
        KeInitializeSpinLock(&lock_);
    }
    ~WaveStream() override;
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;

    NTSTATUS initialize(PPORTWAVERTSTREAM port, PUNKNOWN owner);
    void tick();

private:
    static constexpr ULONG kMaxEvents = 8u;

    ULONGLONG advance();

    const ULONG bytes_per_frame_;
    MicrophoneFeed *const feed_;
    PUNKNOWN owner_ = nullptr; // Keeps the miniport, and so feed_, alive.

    PPORTWAVERTSTREAM port_ = nullptr;
    PEX_TIMER timer_ = nullptr;
    KSSTATE state_ = KSSTATE_STOP; // Only used by SetState, which PortCls serializes.

    KSPIN_LOCK lock_; // Guards everything below.
    RenderClock clock_;
    PUCHAR buffer_ = nullptr; // Only mapped for the microphone.
    ULONGLONG frames_recorded_ = 0u;
    ULONG buffer_bytes_ = 0u;
    ULONG period_bytes_ = 0u; // Zero when Windows did not ask for notifications.
    ULONGLONG periods_signaled_ = 0u;
    PKEVENT events_[kMaxEvents] = {};
};

WaveStream::~WaveStream() {
    if (timer_ != nullptr) {
        ExDeleteTimer(timer_, TRUE, TRUE, nullptr); // Also waits for a running callback.
    }
    if (feed_ != nullptr && state_ == KSSTATE_RUN) {
        feed_->set_recording(false);
    }
    if (port_ != nullptr) {
        port_->Release();
    }
    if (owner_ != nullptr) {
        owner_->Release();
    }
}

NTSTATUS WaveStream::initialize(PPORTWAVERTSTREAM port, PUNKNOWN owner) {
    owner_ = owner;
    owner_->AddRef();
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

// Returns the current position in bytes. For the microphone, everything before it has
// been recorded into the buffer. Called with the lock held.
ULONGLONG WaveStream::advance() {
    const ULONGLONG frames = clock_.frames(ticks_now());
    if (feed_ != nullptr && buffer_ != nullptr) {
        const ULONG buffer_frames = buffer_bytes_ / bytes_per_frame_;
        if (frames - frames_recorded_ > buffer_frames) {
            frames_recorded_ = frames - buffer_frames; // After a long stall, only the newest part fits.
        }
        while (frames_recorded_ < frames) {
            const ULONG at = static_cast<ULONG>(frames_recorded_ % buffer_frames);
            const ULONGLONG wanted = frames - frames_recorded_;
            const ULONG count = wanted < buffer_frames - at ? static_cast<ULONG>(wanted) : buffer_frames - at;
            feed_->read(reinterpret_cast<short *>(buffer_ + SIZE_T{at} * bytes_per_frame_), count);
            frames_recorded_ += count;
        }
    }
    return frames * bytes_per_frame_;
}

// Runs every millisecond at DISPATCH_LEVEL while the stream runs.
void WaveStream::tick() {
    KeAcquireSpinLockAtDpcLevel(&lock_);
    const ULONGLONG position = clock_.running() ? advance() : 0u;
    if (clock_.running() && period_bytes_ != 0u) {
        const ULONGLONG periods = position / period_bytes_;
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
        if (feed_ != nullptr) {
            feed_->set_recording(true);
        }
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
        if (feed_ != nullptr) {
            feed_->set_recording(false);
        }
    }
    if (state == KSSTATE_STOP) {
        LARGE_INTEGER frequency;
        KeQueryPerformanceCounter(&frequency);
        KeAcquireSpinLock(&lock_, &irql);
        clock_.reset(static_cast<ULONGLONG>(frequency.QuadPart));
        periods_signaled_ = 0u;
        frames_recorded_ = 0u;
        KeReleaseSpinLock(&lock_, irql);
    }
    state_ = state;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) WaveStream::GetPosition(PKSAUDIO_POSITION position) {
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    const ULONGLONG offset = buffer_bytes_ == 0u ? 0u : advance() % buffer_bytes_;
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
    const ULONG bytes = usable_buffer_bytes(requested, notifications, bytes_per_frame_);
    if (bytes == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    PHYSICAL_ADDRESS highest;
    highest.QuadPart = MAXLONGLONG;
    PMDL pages = port_->AllocatePagesForMdl(highest, bytes);
    if (pages == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    PUCHAR mapped = nullptr;
    if (feed_ != nullptr) {
        mapped = static_cast<PUCHAR>(port_->MapAllocatedPages(pages, MmCached));
        if (mapped == nullptr) {
            port_->FreePagesFromMdl(pages);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(mapped, bytes);
    }
    KIRQL irql;
    KeAcquireSpinLock(&lock_, &irql);
    buffer_ = mapped;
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
    PUCHAR mapped = buffer_;
    buffer_ = nullptr;
    buffer_bytes_ = 0u;
    period_bytes_ = 0u;
    KeReleaseSpinLock(&lock_, irql);
    if (mdl != nullptr) {
        if (mapped != nullptr) {
            port_->UnmapAllocatedPages(mapped, mdl);
        }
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
    WaveMiniport(PCFILTER_DESCRIPTOR &description, bool capture) : description_(description), capture_(capture) {}
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID interface_id, PVOID *object) override;
    IMP_IMiniportWaveRT;

    MicrophoneFeed &feed() { return feed_; }

private:
    PCFILTER_DESCRIPTOR &description_;
    const bool capture_;
    MicrophoneFeed feed_; // Unused by the speakers.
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
    *filter = &description_;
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
    if (pin != kWavePinStream || (capture != FALSE) != capture_) {
        return STATUS_INVALID_PARAMETER;
    }
    const ULONG channels = capture_ ? kMicrophoneChannels : kSpeakerChannels;
    if (!format_supported(format, channels)) {
        return STATUS_NO_MATCH;
    }
    auto *created = new (kPoolTag) WaveStream(channels, capture_ ? &feed_ : nullptr);
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    const NTSTATUS status = created->initialize(port, static_cast<PMINIPORTWAVERT>(this));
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

// PortCls passes a private copy of the caller's data, never a user-mode pointer.
MicrophoneFeed &requested_feed(PPCPROPERTY_REQUEST request) {
    return static_cast<WaveMiniport *>(reinterpret_cast<PMINIPORTWAVERT>(request->MajorTarget))->feed();
}

NTSTATUS on_status(PPCPROPERTY_REQUEST request) {
    if (request->ValueSize == 0u) {
        request->ValueSize = sizeof(GhostMediaMicrophoneState);
        return STATUS_BUFFER_OVERFLOW; // Tells the caller how much room is needed.
    }
    if (request->ValueSize < sizeof(GhostMediaMicrophoneState) || request->Value == nullptr) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    const GhostMediaMicrophoneState state = requested_feed(request).state();
    RtlCopyMemory(request->Value, &state, sizeof(state));
    request->ValueSize = sizeof(state);
    return STATUS_SUCCESS;
}

NTSTATUS on_audio(PPCPROPERTY_REQUEST request) {
    if (request->Value == nullptr || request->ValueSize == 0u || request->ValueSize % kBytesPerSample != 0u ||
        request->ValueSize > MicrophoneRing::kCapacity * kBytesPerSample) {
        return STATUS_INVALID_PARAMETER;
    }
    requested_feed(request).write(static_cast<const short *>(request->Value), request->ValueSize / kBytesPerSample);
    return STATUS_SUCCESS;
}

NTSTATUS create(PCFILTER_DESCRIPTOR &description, bool capture, PUNKNOWN *miniport) {
    auto *created = new (kPoolTag) WaveMiniport(description, capture);
    if (created == nullptr) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *miniport = static_cast<PMINIPORTWAVERT>(created);
    return STATUS_SUCCESS;
}

}

NTSTATUS create_speaker_wave(PUNKNOWN *miniport) {
    return create(speaker_description, false, miniport);
}

NTSTATUS create_microphone_wave(PUNKNOWN *miniport) {
    return create(microphone_description, true, miniport);
}
