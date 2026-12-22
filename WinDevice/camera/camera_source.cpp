// The camera that Windows shows to applications. The Windows camera service loads this
// DLL as Local Service, so it must stay small and must not parse anything from the network.

#include "camera_id.h"
#include "camera_pipe.h"
#include "picture_reader.h"

#define NOMINMAX
#include <windows.h>

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfobjects.h>

#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <wrl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>

namespace {
using namespace ghostmedia::win;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

using Clock = std::chrono::steady_clock;
constexpr LONGLONG kFrameDuration = 10'000'000ll / kCameraFramesPerSecond; // In 100 ns.
constexpr size_t kMaxRequests = 32u;

#define RETURN_IF_FAILED(expression)        \
    do {                                    \
        const HRESULT result_ = expression; \
        if (FAILED(result_)) {              \
            return result_;                 \
        }                                   \
    } while (false)

HRESULT no_such_property(ULONG *returned) {
    if (returned != nullptr) {
        *returned = 0u;
    }
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

HRESULT make_media_type(IMFMediaType **type) {
    ComPtr<IMFMediaType> made;
    RETURN_IF_FAILED(MFCreateMediaType(&made));
    RETURN_IF_FAILED(made->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    RETURN_IF_FAILED(made->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    RETURN_IF_FAILED(MFSetAttributeSize(made.Get(), MF_MT_FRAME_SIZE, kCameraWidth, kCameraHeight));
    RETURN_IF_FAILED(MFSetAttributeRatio(made.Get(), MF_MT_FRAME_RATE, kCameraFramesPerSecond, 1u));
    RETURN_IF_FAILED(MFSetAttributeRatio(made.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_DEFAULT_STRIDE, kCameraWidth));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_SAMPLE_SIZE, kCameraWidth * kCameraHeight * 3u / 2u));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_AVG_BITRATE,
                                     kCameraWidth * kCameraHeight * 12u * kCameraFramesPerSecond));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709));
    RETURN_IF_FAILED(made->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
    *type = made.Detach();
    return S_OK;
}

// The pipe name is part of the activation only in tests.
constexpr GUID kPipeNameAttribute = {0x0c6f1f0a, 0x53b2, 0x4a0e, {0x9b, 0x5d, 0x67, 0x1e, 0x20, 0x8a, 0x44, 0xc3}};

// Waits for the app's next picture. Without one the frame is black.
HRESULT make_frame(PictureReader &pictures, uint64_t &number, Clock::time_point until, bool &black,
                   IMFSample **sample) {
    ComPtr<IMFMediaBuffer> buffer;
    RETURN_IF_FAILED(MFCreate2DMediaBuffer(kCameraWidth, kCameraHeight, MFVideoFormat_NV12.Data1, FALSE, &buffer));
    ComPtr<IMF2DBuffer2> picture;
    RETURN_IF_FAILED(buffer.As(&picture));
    BYTE *first_row = nullptr;
    LONG pitch = 0;
    BYTE *start = nullptr;
    DWORD length = 0u;
    RETURN_IF_FAILED(picture->Lock2DSize(MF2DBuffer_LockFlags_Write, &first_row, &pitch, &start, &length));
    black = !pictures.wait_for_picture(number, until, first_row, pitch);
    if (black) {
        for (unsigned row = 0u; row < kCameraHeight * 3u / 2u; ++row) {
            std::memset(first_row + static_cast<ptrdiff_t>(pitch) * row, row < kCameraHeight ? 16 : 128, kCameraWidth);
        }
    }
    picture->Unlock2D();
    DWORD contiguous = 0u;
    RETURN_IF_FAILED(picture->GetContiguousLength(&contiguous));
    RETURN_IF_FAILED(buffer->SetCurrentLength(contiguous));

    ComPtr<IMFSample> made;
    RETURN_IF_FAILED(MFCreateSample(&made));
    RETURN_IF_FAILED(made->AddBuffer(buffer.Get()));
    RETURN_IF_FAILED(made->SetSampleTime(MFGetSystemTime()));
    RETURN_IF_FAILED(made->SetSampleDuration(kFrameDuration));
    *sample = made.Detach();
    return S_OK;
}

// The camera's only stream. A thread answers each sample request with the next picture. It
// connects to the GhostMedia app only while the stream runs, which tells the app to start.
class CameraStream final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          Microsoft::WRL::ChainInterfaces<IMFMediaStream2, IMFMediaStream, IMFMediaEventGenerator>, IKsControl> {
public:
    ~CameraStream() override { stop_thread(); }

    HRESULT RuntimeClassInitialize(IMFMediaSource *source, const std::wstring &pipe_name) {
        source_ = source;
        pipe_name_ = pipe_name;
        RETURN_IF_FAILED(MFCreateAttributes(&attributes_, 4u));
        RETURN_IF_FAILED(attributes_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE));
        RETURN_IF_FAILED(attributes_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0u));
        RETURN_IF_FAILED(attributes_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1u));
        RETURN_IF_FAILED(attributes_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,
                                                MFFrameSourceTypes_Color));
        RETURN_IF_FAILED(MFCreateEventQueue(&events_));
        ComPtr<IMFMediaType> type;
        RETURN_IF_FAILED(make_media_type(&type));
        RETURN_IF_FAILED(MFCreateStreamDescriptor(0u, 1u, type.GetAddressOf(), &descriptor_));
        ComPtr<IMFMediaTypeHandler> handler;
        RETURN_IF_FAILED(descriptor_->GetMediaTypeHandler(&handler));
        RETURN_IF_FAILED(handler->SetCurrentMediaType(type.Get()));
        return attributes_->CopyAllItems(descriptor_.Get());
    }

    IMFAttributes *attributes() const { return attributes_.Get(); }

    HRESULT start() {
        {
            const std::lock_guard lock(mutex_);
            if (shut_down_) {
                return MF_E_SHUTDOWN;
            }
            state_ = MF_STREAM_STATE_RUNNING;
            if (!thread_.joinable()) {
                try {
                    thread_ = std::thread([this] { deliver(); });
                } catch (const std::exception &) {
                    return E_OUTOFMEMORY;
                }
            }
        }
        return events_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
    }

    HRESULT stop() {
        {
            const std::lock_guard lock(mutex_);
            if (shut_down_) {
                return MF_E_SHUTDOWN;
            }
            state_ = MF_STREAM_STATE_STOPPED;
            requests_.clear();
        }
        changed_.notify_all();
        return events_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    }

    void shut_down() {
        stop_thread();
        events_->Shutdown();
        const std::lock_guard lock(mutex_);
        source_.Reset(); // The source also refers to this stream.
    }

    // IMFMediaEventGenerator
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback *callback, IUnknown *state) override {
        return events_->BeginGetEvent(callback, state);
    }
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult *result, IMFMediaEvent **event) override {
        return events_->EndGetEvent(result, event);
    }
    IFACEMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **event) override { return events_->GetEvent(flags, event); }
    IFACEMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) override {
        return events_->QueueEventParamVar(type, extended, status, value);
    }

    // IMFMediaStream2
    IFACEMETHODIMP GetMediaSource(IMFMediaSource **source) override {
        if (source == nullptr) {
            return E_POINTER;
        }
        const std::lock_guard lock(mutex_);
        return shut_down_ ? MF_E_SHUTDOWN : source_.CopyTo(source);
    }
    IFACEMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **descriptor) override {
        if (descriptor == nullptr) {
            return E_POINTER;
        }
        const std::lock_guard lock(mutex_);
        return shut_down_ ? MF_E_SHUTDOWN : descriptor_.CopyTo(descriptor);
    }
    IFACEMETHODIMP RequestSample(IUnknown *token) override {
        {
            const std::lock_guard lock(mutex_);
            if (shut_down_) {
                return MF_E_SHUTDOWN;
            }
            if (state_ != MF_STREAM_STATE_RUNNING) {
                return MF_E_INVALIDREQUEST;
            }
            if (requests_.size() >= kMaxRequests) {
                return MF_E_NOTACCEPTING;
            }
            requests_.emplace_back(token);
        }
        changed_.notify_all();
        return S_OK;
    }
    IFACEMETHODIMP SetStreamState(MF_STREAM_STATE state) override {
        switch (state) {
        case MF_STREAM_STATE_RUNNING:
            return start();
        case MF_STREAM_STATE_STOPPED:
            return stop();
        case MF_STREAM_STATE_PAUSED: {
            const std::lock_guard lock(mutex_);
            if (state_ != MF_STREAM_STATE_RUNNING) {
                return MF_E_INVALID_STATE_TRANSITION;
            }
            state_ = state;
            return S_OK;
        }
        default:
            return E_INVALIDARG;
        }
    }
    IFACEMETHODIMP GetStreamState(MF_STREAM_STATE *state) override {
        if (state == nullptr) {
            return E_POINTER;
        }
        const std::lock_guard lock(mutex_);
        *state = state_;
        return shut_down_ ? MF_E_SHUTDOWN : S_OK;
    }

    // IKsControl
    IFACEMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }
    IFACEMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }
    IFACEMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }

private:
    void stop_thread() {
        {
            const std::lock_guard lock(mutex_);
            shut_down_ = true;
            state_ = MF_STREAM_STATE_STOPPED;
            requests_.clear();
        }
        changed_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void deliver() {
        // Pictures set the pace while they arrive, so waiting for one takes a little longer.
        constexpr auto kInterval = std::chrono::nanoseconds(1'000'000'000ll / kCameraFramesPerSecond);
        bool black = true;
        std::unique_ptr<PictureReader> pictures;
        uint64_t number = 0u;
        auto last = Clock::now();
        std::unique_lock lock(mutex_);
        while (!shut_down_) {
            if (state_ != MF_STREAM_STATE_RUNNING) {
                lock.unlock();
                pictures.reset(); // Tells the app that nobody is watching.
                number = 0u;
                lock.lock();
                changed_.wait(lock, [this] { return shut_down_ || state_ == MF_STREAM_STATE_RUNNING; });
                continue;
            }
            if (!pictures) {
                lock.unlock();
                HRESULT opened = S_OK;
                try {
                    pictures = std::make_unique<PictureReader>(pipe_name_.c_str());
                } catch (const std::exception &) {
                    opened = E_OUTOFMEMORY;
                }
                if (FAILED(opened)) {
                    (void)events_->QueueEventParamVar(MEError, GUID_NULL, opened, nullptr);
                    return;
                }
                lock.lock();
                continue;
            }
            if (requests_.empty()) {
                changed_.wait(lock, [this] {
                    return shut_down_ || state_ != MF_STREAM_STATE_RUNNING || !requests_.empty();
                });
                continue;
            }
            const ComPtr<IUnknown> token = std::move(requests_.front());
            requests_.pop_front();
            lock.unlock();
            ComPtr<IMFSample> sample;
            const auto until = last + (black ? kInterval : kInterval * 3 / 2);
            HRESULT result = make_frame(*pictures, number, until, black, &sample);
            // Keep the rate while black, but do not rush after a pause.
            last = black ? std::max(until, Clock::now() - kInterval) : Clock::now();
            if (SUCCEEDED(result) && token != nullptr) {
                result = sample->SetUnknown(MFSampleExtension_Token, token.Get());
            }
            lock.lock();
            if (state_ == MF_STREAM_STATE_STOPPED) {
                continue; // No samples after a stop.
            }
            if (SUCCEEDED(result)) {
                (void)events_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
            } else {
                (void)events_->QueueEventParamVar(MEError, GUID_NULL, result, nullptr);
            }
        }
    }

    // Set once by RuntimeClassInitialize.
    ComPtr<IMFAttributes> attributes_;
    ComPtr<IMFMediaEventQueue> events_;
    ComPtr<IMFStreamDescriptor> descriptor_;
    std::wstring pipe_name_;

    std::mutex mutex_; // Guards everything below except thread_, which start and stop own.
    std::condition_variable changed_;
    ComPtr<IMFMediaSource> source_;
    std::deque<ComPtr<IUnknown>> requests_;
    MF_STREAM_STATE state_ = MF_STREAM_STATE_STOPPED;
    bool shut_down_ = false;
    std::thread thread_;
};

class CameraSource final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          Microsoft::WRL::ChainInterfaces<IMFMediaSourceEx, IMFMediaSource, IMFMediaEventGenerator>,
                          IMFGetService, IKsControl> {
public:
    HRESULT RuntimeClassInitialize(IMFAttributes *activation) {
        RETURN_IF_FAILED(MFCreateAttributes(&attributes_, 4u));
        if (activation != nullptr) {
            RETURN_IF_FAILED(activation->CopyAllItems(attributes_.Get()));
        }
        RETURN_IF_FAILED(MFCreateEventQueue(&events_));
        std::wstring pipe_name = kCameraPipeName;
        wchar_t other[128]{};
        if (SUCCEEDED(attributes_->GetString(kPipeNameAttribute, other, ARRAYSIZE(other), nullptr))) {
            pipe_name = other;
        }
        RETURN_IF_FAILED(Microsoft::WRL::MakeAndInitialize<CameraStream>(&stream_, this, pipe_name));
        ComPtr<IMFStreamDescriptor> stream;
        RETURN_IF_FAILED(stream_->GetStreamDescriptor(&stream));
        RETURN_IF_FAILED(MFCreatePresentationDescriptor(1u, stream.GetAddressOf(), &presentation_));
        return presentation_->SelectStream(0u);
    }

    // IMFMediaEventGenerator
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback *callback, IUnknown *state) override {
        return events_->BeginGetEvent(callback, state);
    }
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult *result, IMFMediaEvent **event) override {
        return events_->EndGetEvent(result, event);
    }
    IFACEMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **event) override { return events_->GetEvent(flags, event); }
    IFACEMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT *value) override {
        return events_->QueueEventParamVar(type, extended, status, value);
    }

    // IMFMediaSource
    IFACEMETHODIMP GetCharacteristics(DWORD *characteristics) override {
        if (characteristics == nullptr) {
            return E_POINTER;
        }
        *characteristics = MFMEDIASOURCE_IS_LIVE;
        const std::lock_guard lock(mutex_);
        return shut_down_ ? MF_E_SHUTDOWN : S_OK;
    }
    IFACEMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **descriptor) override {
        if (descriptor == nullptr) {
            return E_POINTER;
        }
        const std::lock_guard lock(mutex_);
        return shut_down_ ? MF_E_SHUTDOWN : presentation_->Clone(descriptor);
    }
    IFACEMETHODIMP Start(IMFPresentationDescriptor *descriptor, const GUID *format, const PROPVARIANT *) override {
        if (descriptor == nullptr) {
            return E_INVALIDARG;
        }
        if (format != nullptr && *format != GUID_NULL) {
            return MF_E_UNSUPPORTED_TIME_FORMAT;
        }
        const std::lock_guard lock(mutex_);
        if (shut_down_) {
            return MF_E_SHUTDOWN;
        }
        BOOL selected = FALSE;
        ComPtr<IMFStreamDescriptor> stream;
        RETURN_IF_FAILED(descriptor->GetStreamDescriptorByIndex(0u, &selected, &stream));
        if (selected) {
            const MediaEventType type = started_before_ ? MEUpdatedStream : MENewStream;
            RETURN_IF_FAILED(events_->QueueEventParamUnk(type, GUID_NULL, S_OK,
                                                         static_cast<IMFMediaStream2 *>(stream_.Get())));
            started_before_ = true;
        }
        PROPVARIANT now{};
        now.vt = VT_I8;
        now.hVal.QuadPart = MFGetSystemTime();
        RETURN_IF_FAILED(events_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &now));
        return selected ? stream_->start() : stream_->stop();
    }
    IFACEMETHODIMP Stop() override {
        const std::lock_guard lock(mutex_);
        if (shut_down_) {
            return MF_E_SHUTDOWN;
        }
        RETURN_IF_FAILED(stream_->stop());
        return events_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    IFACEMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; } // Live sources do not pause.
    IFACEMETHODIMP Shutdown() override {
        const std::lock_guard lock(mutex_);
        if (shut_down_) {
            return MF_E_SHUTDOWN;
        }
        shut_down_ = true;
        stream_->shut_down();
        return events_->Shutdown();
    }

    // IMFMediaSourceEx
    IFACEMETHODIMP GetSourceAttributes(IMFAttributes **attributes) override {
        if (attributes == nullptr) {
            return E_POINTER;
        }
        return attributes_.CopyTo(attributes);
    }
    IFACEMETHODIMP GetStreamAttributes(DWORD stream, IMFAttributes **attributes) override {
        if (attributes == nullptr) {
            return E_POINTER;
        }
        *attributes = nullptr;
        if (stream != 0u) {
            return MF_E_INVALIDSTREAMNUMBER;
        }
        return ComPtr<IMFAttributes>(stream_->attributes()).CopyTo(attributes);
    }
    IFACEMETHODIMP SetD3DManager(IUnknown *) override { return S_OK; } // Frames stay in ordinary memory.

    // IMFGetService
    IFACEMETHODIMP GetService(REFGUID, REFIID, LPVOID *object) override {
        if (object != nullptr) {
            *object = nullptr;
        }
        return MF_E_UNSUPPORTED_SERVICE;
    }

    // IKsControl
    IFACEMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }
    IFACEMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }
    IFACEMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG *returned) override {
        return no_such_property(returned);
    }

private:
    // Set once by RuntimeClassInitialize.
    ComPtr<IMFAttributes> attributes_;
    ComPtr<IMFMediaEventQueue> events_;
    ComPtr<CameraStream> stream_;
    ComPtr<IMFPresentationDescriptor> presentation_;

    std::mutex mutex_; // Guards everything below.
    bool started_before_ = false;
    bool shut_down_ = false;
};

// What Windows creates first. Its attributes are passed on to the source.
class __declspec(uuid("6B0F3C52-9D1E-4C7A-A835-2E71D409BF16")) CameraActivate final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, Microsoft::WRL::ChainInterfaces<IMFActivate, IMFAttributes>> {
public:
    HRESULT RuntimeClassInitialize() { return MFCreateAttributes(&items_, 4u); }

    IFACEMETHODIMP ActivateObject(REFIID id, void **object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        *object = nullptr;
        const std::lock_guard lock(mutex_);
        if (source_ == nullptr) {
            RETURN_IF_FAILED(Microsoft::WRL::MakeAndInitialize<CameraSource>(&source_, items_.Get()));
        }
        return source_.CopyTo(id, object);
    }
    IFACEMETHODIMP ShutdownObject() override {
        const std::lock_guard lock(mutex_);
        if (source_ != nullptr) {
            (void)source_->Shutdown();
            source_.Reset();
        }
        return S_OK;
    }
    IFACEMETHODIMP DetachObject() override {
        const std::lock_guard lock(mutex_);
        source_.Reset();
        return S_OK;
    }

    // IMFAttributes
    IFACEMETHODIMP GetItem(REFGUID k, PROPVARIANT *v) override { return items_->GetItem(k, v); }
    IFACEMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE *t) override { return items_->GetItemType(k, t); }
    IFACEMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL *r) override { return items_->CompareItem(k, v, r); }
    IFACEMETHODIMP Compare(IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL *r) override { return items_->Compare(o, t, r); }
    IFACEMETHODIMP GetUINT32(REFGUID k, UINT32 *v) override { return items_->GetUINT32(k, v); }
    IFACEMETHODIMP GetUINT64(REFGUID k, UINT64 *v) override { return items_->GetUINT64(k, v); }
    IFACEMETHODIMP GetDouble(REFGUID k, double *v) override { return items_->GetDouble(k, v); }
    IFACEMETHODIMP GetGUID(REFGUID k, GUID *v) override { return items_->GetGUID(k, v); }
    IFACEMETHODIMP GetStringLength(REFGUID k, UINT32 *n) override { return items_->GetStringLength(k, n); }
    IFACEMETHODIMP GetString(REFGUID k, LPWSTR v, UINT32 s, UINT32 *n) override { return items_->GetString(k, v, s, n); }
    IFACEMETHODIMP GetAllocatedString(REFGUID k, LPWSTR *v, UINT32 *n) override { return items_->GetAllocatedString(k, v, n); }
    IFACEMETHODIMP GetBlobSize(REFGUID k, UINT32 *n) override { return items_->GetBlobSize(k, n); }
    IFACEMETHODIMP GetBlob(REFGUID k, UINT8 *v, UINT32 s, UINT32 *n) override { return items_->GetBlob(k, v, s, n); }
    IFACEMETHODIMP GetAllocatedBlob(REFGUID k, UINT8 **v, UINT32 *n) override { return items_->GetAllocatedBlob(k, v, n); }
    IFACEMETHODIMP GetUnknown(REFGUID k, REFIID i, LPVOID *v) override { return items_->GetUnknown(k, i, v); }
    IFACEMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return items_->SetItem(k, v); }
    IFACEMETHODIMP DeleteItem(REFGUID k) override { return items_->DeleteItem(k); }
    IFACEMETHODIMP DeleteAllItems() override { return items_->DeleteAllItems(); }
    IFACEMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return items_->SetUINT32(k, v); }
    IFACEMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return items_->SetUINT64(k, v); }
    IFACEMETHODIMP SetDouble(REFGUID k, double v) override { return items_->SetDouble(k, v); }
    IFACEMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return items_->SetGUID(k, v); }
    IFACEMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return items_->SetString(k, v); }
    IFACEMETHODIMP SetBlob(REFGUID k, const UINT8 *v, UINT32 n) override { return items_->SetBlob(k, v, n); }
    IFACEMETHODIMP SetUnknown(REFGUID k, IUnknown *v) override { return items_->SetUnknown(k, v); }
    IFACEMETHODIMP LockStore() override { return items_->LockStore(); }
    IFACEMETHODIMP UnlockStore() override { return items_->UnlockStore(); }
    IFACEMETHODIMP GetCount(UINT32 *n) override { return items_->GetCount(n); }
    IFACEMETHODIMP GetItemByIndex(UINT32 i, GUID *k, PROPVARIANT *v) override { return items_->GetItemByIndex(i, k, v); }
    IFACEMETHODIMP CopyAllItems(IMFAttributes *d) override { return items_->CopyAllItems(d); }

private:
    ComPtr<IMFAttributes> items_;
    std::mutex mutex_; // Guards source_.
    ComPtr<CameraSource> source_;
};

class CameraFactory final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory> {
public:
    IFACEMETHODIMP CreateInstance(IUnknown *outer, REFIID id, void **object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        *object = nullptr;
        if (outer != nullptr) {
            return CLASS_E_NOAGGREGATION;
        }
        ComPtr<CameraActivate> activate;
        RETURN_IF_FAILED(Microsoft::WRL::MakeAndInitialize<CameraActivate>(&activate));
        return activate.CopyTo(id, object);
    }
    IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }
};

}

STDAPI DllGetClassObject(REFCLSID type, REFIID id, void **object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (type != kCameraSourceId) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    const auto factory = Microsoft::WRL::Make<CameraFactory>();
    return factory == nullptr ? E_OUTOFMEMORY : factory.CopyTo(id, object);
}

// Its thread could still be returning, so the DLL stays until the process ends.
STDAPI DllCanUnloadNow() { return S_FALSE; }
