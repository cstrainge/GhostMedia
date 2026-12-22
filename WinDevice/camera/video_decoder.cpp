#include "video_decoder.h"

#define NOMINMAX
#include <windows.h>

#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace ghostmedia::win {
namespace {
using Microsoft::WRL::ComPtr;

void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(result));
        throw std::runtime_error(std::string("video decoder: ") + what + " failed: " + code);
    }
}

// COM and Media Foundation, for as long as a decoder exists.
struct Platform {
    Platform() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        com_ = SUCCEEDED(com); // Another mode on this thread works too.
        const HRESULT started = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(started)) {
            if (com_) {
                CoUninitialize();
            }
            require(started, "starting Media Foundation");
        }
    }
    ~Platform() {
        MFShutdown();
        if (com_) {
            CoUninitialize();
        }
    }
    Platform(const Platform &) = delete;
    Platform &operator=(const Platform &) = delete;

private:
    bool com_ = false;
};
}

struct VideoDecoder::Impl {
    Impl(uint32_t picture_width, uint32_t picture_height) : width(picture_width), height(picture_height) {
        require(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&transform)),
                "opening the decoder");
        ComPtr<ICodecAPI> settings;
        if (SUCCEEDED(transform.As(&settings))) {
            VARIANT on{};
            on.vt = VT_UI4;
            on.ulVal = 1u;
            (void)settings->SetValue(&CODECAPI_AVLowLatencyMode, &on); // Otherwise it waits for more frames.
        }
        ComPtr<IMFMediaType> input;
        require(MFCreateMediaType(&input), "input type");
        require(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "input type");
        require(input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264), "input type");
        require(MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height), "input type");
        require(input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "input type");
        require(transform->SetInputType(0u, input.Get(), 0u), "input type");
        choose_output();
        require(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u), "starting");
        require(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0u), "starting");
    }

    void choose_output() {
        ComPtr<IMFMediaType> type;
        for (DWORD index = 0u;; ++index) {
            require(transform->GetOutputAvailableType(0u, index, &type), "output type");
            GUID format{};
            require(type->GetGUID(MF_MT_SUBTYPE, &format), "output type");
            if (format == MFVideoFormat_NV12) {
                break;
            }
        }
        // Coded sizes are multiples of 16, so the visible part can be smaller.
        UINT32 coded_width = 0u;
        UINT32 coded_height = 0u;
        require(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &coded_width, &coded_height), "output size");
        UINT32 visible_width = coded_width;
        UINT32 visible_height = coded_height;
        MFVideoArea area{};
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8 *>(&area), sizeof(area), nullptr))) {
            if (area.OffsetX.value != 0 || area.OffsetY.value != 0) {
                throw std::runtime_error("the video has an unsupported crop");
            }
            visible_width = static_cast<UINT32>(area.Area.cx);
            visible_height = static_cast<UINT32>(area.Area.cy);
        }
        if (visible_width != width || visible_height != height || coded_width < width || coded_height < height) {
            throw std::runtime_error("the video has the wrong size: " + std::to_string(visible_width) + "x" +
                                     std::to_string(visible_height));
        }
        rows = coded_height;
        require(transform->SetOutputType(0u, type.Get(), 0u), "output type");
        MFT_OUTPUT_STREAM_INFO info{};
        require(transform->GetOutputStreamInfo(0u, &info), "output size");
        if ((info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0u) {
            throw std::runtime_error("the decoder does not use ordinary memory");
        }
        ComPtr<IMFMediaBuffer> buffer;
        require(MFCreate2DMediaBuffer(coded_width, coded_height, MFVideoFormat_NV12.Data1, FALSE, &buffer), "picture memory");
        require(MFCreateSample(&output), "picture memory");
        require(output->AddBuffer(buffer.Get()), "picture memory");
    }

    // Returns MF_E_TRANSFORM_NEED_MORE_INPUT when there is no picture.
    HRESULT take_picture(std::vector<uint8_t> &picture) {
        for (int changes = 0; changes < 3; ++changes) {
            MFT_OUTPUT_DATA_BUFFER result{};
            result.pSample = output.Get();
            DWORD status = 0u;
            const HRESULT taken = transform->ProcessOutput(0u, 1u, &result, &status);
            if (result.pEvents != nullptr) {
                result.pEvents->Release();
            }
            if (taken == MF_E_TRANSFORM_STREAM_CHANGE) {
                choose_output();
                continue;
            }
            if (SUCCEEDED(taken)) {
                copy_picture(picture);
            }
            return taken;
        }
        return E_UNEXPECTED;
    }

    void copy_picture(std::vector<uint8_t> &picture) const {
        ComPtr<IMFMediaBuffer> buffer;
        require(output->GetBufferByIndex(0u, &buffer), "reading a picture");
        ComPtr<IMF2DBuffer2> pixels;
        require(buffer.As(&pixels), "reading a picture");
        BYTE *first = nullptr;
        LONG pitch = 0;
        BYTE *start = nullptr;
        DWORD length = 0u;
        require(pixels->Lock2DSize(MF2DBuffer_LockFlags_Read, &first, &pitch, &start, &length), "reading a picture");
        picture.resize(size_t{width} * height * 3u / 2u);
        uint8_t *next = picture.data();
        for (uint32_t row = 0u; row < height + height / 2u; ++row) {
            const uint32_t from = row < height ? row : rows + row - height;
            std::memcpy(next, first + static_cast<ptrdiff_t>(pitch) * from, width);
            next += width;
        }
        pixels->Unlock2D();
    }

    const Platform platform; // Released last.
    const uint32_t width;
    const uint32_t height;
    uint32_t rows = 0u; // Of the coded picture, after which the chroma starts.
    ComPtr<IMFTransform> transform;
    ComPtr<IMFSample> output;
    LONGLONG time = 0;
};

VideoDecoder::VideoDecoder(uint32_t width, uint32_t height) : impl_(std::make_unique<Impl>(width, height)) {}

VideoDecoder::~VideoDecoder() = default;

VideoDecoder::Result VideoDecoder::decode(std::span<const uint8_t> access_unit, std::vector<uint8_t> &picture) {
    Impl &self = *impl_;
    ComPtr<IMFMediaBuffer> buffer;
    require(MFCreateMemoryBuffer(static_cast<DWORD>(access_unit.size()), &buffer), "frame memory");
    BYTE *data = nullptr;
    require(buffer->Lock(&data, nullptr, nullptr), "frame memory");
    std::memcpy(data, access_unit.data(), access_unit.size());
    buffer->Unlock();
    require(buffer->SetCurrentLength(static_cast<DWORD>(access_unit.size())), "frame memory");
    ComPtr<IMFSample> sample;
    require(MFCreateSample(&sample), "frame memory");
    require(sample->AddBuffer(buffer.Get()), "frame memory");
    constexpr LONGLONG kFrame = 333'333; // Only the order matters here.
    require(sample->SetSampleTime(self.time), "frame time");
    require(sample->SetSampleDuration(kFrame), "frame time");
    self.time += kFrame;

    if (FAILED(self.transform->ProcessInput(0u, sample.Get(), 0u))) {
        (void)self.transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0u);
        return Result::failed;
    }
    bool any = false;
    for (;;) { // Only the newest picture is worth showing.
        const HRESULT taken = self.take_picture(picture);
        if (taken == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            return any ? Result::picture : Result::nothing_yet;
        }
        if (FAILED(taken)) {
            (void)self.transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0u);
            return Result::failed;
        }
        any = true;
    }
}

}
