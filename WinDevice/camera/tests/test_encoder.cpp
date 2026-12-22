#include "test_encoder.h"

#include "test_pattern.h"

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

#include <cstring>
#include <stdexcept>
#include <string>

namespace ghostmedia::win {
namespace {
using Microsoft::WRL::ComPtr;
void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        throw std::runtime_error(std::string("test encoder: ") + what + " failed: " + std::to_string(result));
    }
}
}

struct TestEncoder::Impl {
    ComPtr<IMFTransform> transform;
    ComPtr<IMFSample> output;
    std::vector<uint8_t> headers;
    LONGLONG time = 0;
};

TestEncoder::TestEncoder(uint32_t width, uint32_t height) : impl_(std::make_unique<Impl>()) {
    Impl &self = *impl_;
    require(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&self.transform)), "open");
    ComPtr<ICodecAPI> settings;
    require(self.transform.As(&settings), "settings");
    VARIANT on{};
    on.vt = VT_BOOL;
    on.boolVal = VARIANT_TRUE;
    require(settings->SetValue(&CODECAPI_AVLowLatencyMode, &on), "low latency");
    const auto make_type = [&](const GUID &format) {
        ComPtr<IMFMediaType> type;
        require(MFCreateMediaType(&type), "type");
        require(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "type");
        require(type->SetGUID(MF_MT_SUBTYPE, format), "type");
        require(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height), "type");
        require(MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, 30u, 1u), "type");
        require(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "type");
        return type;
    };
    const auto encoded = make_type(MFVideoFormat_H264);
    require(encoded->SetUINT32(MF_MT_AVG_BITRATE, 4'000'000u), "type");
    require(encoded->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main), "type");
    require(self.transform->SetOutputType(0u, encoded.Get(), 0u), "output type");
    require(self.transform->SetInputType(0u, make_type(MFVideoFormat_NV12).Get(), 0u), "input type");
    ComPtr<IMFMediaBuffer> buffer;
    require(MFCreateMemoryBuffer(width * height * 2u, &buffer), "memory");
    require(MFCreateSample(&self.output), "memory");
    require(self.output->AddBuffer(buffer.Get()), "memory");
    require(self.transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0u), "start");
}

TestEncoder::~TestEncoder() = default;

std::vector<uint8_t> TestEncoder::encode(const std::vector<uint8_t> &picture) {
    Impl &self = *impl_;
    ComPtr<IMFMediaBuffer> buffer;
    require(MFCreateMemoryBuffer(static_cast<DWORD>(picture.size()), &buffer), "input");
    BYTE *data = nullptr;
    require(buffer->Lock(&data, nullptr, nullptr), "input");
    std::memcpy(data, picture.data(), picture.size());
    buffer->Unlock();
    require(buffer->SetCurrentLength(static_cast<DWORD>(picture.size())), "input");
    ComPtr<IMFSample> sample;
    require(MFCreateSample(&sample), "input");
    require(sample->AddBuffer(buffer.Get()), "input");
    require(sample->SetSampleTime(self.time), "input");
    require(sample->SetSampleDuration(333'333), "input");
    self.time += 333'333;
    require(self.transform->ProcessInput(0u, sample.Get(), 0u), "input");

    MFT_OUTPUT_DATA_BUFFER result{};
    result.pSample = self.output.Get();
    DWORD status = 0u;
    require(self.transform->ProcessOutput(0u, 1u, &result, &status), "output");
    ComPtr<IMFMediaBuffer> bytes;
    require(self.output->GetBufferByIndex(0u, &bytes), "output");
    DWORD length = 0u;
    require(bytes->Lock(&data, nullptr, &length), "output");
    std::vector<uint8_t> access_unit(data, data + length);
    bytes->Unlock();
    if (self.headers.empty()) { // This encoder can keep the SPS and PPS apart.
        ComPtr<IMFMediaType> type;
        require(self.transform->GetOutputCurrentType(0u, &type), "headers");
        UINT32 size = 0u;
        if (SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size != 0u) {
            self.headers.resize(size);
            require(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, self.headers.data(), size, nullptr), "headers");
            access_unit.insert(access_unit.begin(), self.headers.begin(), self.headers.end());
        } else {
            self.headers.assign(1u, 0u);
        }
    }
    return access_unit;
}

std::vector<uint8_t> make_test_picture(uint64_t number, uint32_t width, uint32_t height) {
    std::vector<uint8_t> picture(size_t{width} * height * 3u / 2u);
    draw_test_pattern(number, width, height, picture.data(), picture.data() + size_t{width} * height,
                      static_cast<long>(width));
    return picture;
}

}
