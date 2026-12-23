#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "clipboard_contents.h"

#include <ghostmedia/gm_core.h>

#include <windows.h>

#include <objidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstring>
#include <stdexcept>

namespace ghostmedia::win {
namespace {

using Microsoft::WRL::ComPtr;

void require(HRESULT result, const char *what) {
    if (FAILED(result)) {
        throw std::runtime_error(std::string(what) + " failed");
    }
}

// COM for the calling thread, which may already have it.
class Com {
public:
    Com() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~Com() {
        if (SUCCEEDED(result_)) {
            CoUninitialize();
        }
    }
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;

private:
    const HRESULT result_;
};

ComPtr<IWICImagingFactory> imaging() {
    ComPtr<IWICImagingFactory> factory;
    require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "imaging");
    return factory;
}

}

Bytes text_to_network(const std::wstring &text) {
    std::wstring lines;
    lines.reserve(text.size());
    for (size_t index = 0u; index < text.size(); ++index) {
        if (text[index] != L'\r') {
            lines += text[index];
        } else if (index + 1u == text.size() || text[index + 1u] != L'\n') {
            lines += L'\n';
        }
    }
    if (lines.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), nullptr, 0, nullptr, nullptr);
    Bytes result(static_cast<size_t>(size));
    WideCharToMultiByte(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), reinterpret_cast<char *>(result.data()), size, nullptr, nullptr);
    return result;
}

std::wstring text_from_network(const Bytes &text) {
    std::string lines;
    lines.reserve(text.size());
    for (const uint8_t byte : text) {
        if (byte == '\n') {
            lines += '\r';
        }
        lines += static_cast<char>(byte);
    }
    if (lines.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), result.data(), size);
    return result;
}

Bytes png_from_bitmap(HBITMAP bitmap) {
    const Com com;
    const auto factory = imaging();
    ComPtr<IWICBitmap> source;
    require(factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &source), "reading the bitmap");
    ComPtr<IWICBitmapSource> pixels;
    require(WICConvertBitmapSource(GUID_WICPixelFormat24bppBGR, source.Get(), &pixels), "converting the bitmap");
    ComPtr<IStream> stream;
    require(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "memory");
    ComPtr<IWICBitmapEncoder> encoder;
    require(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "PNG");
    require(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "PNG");
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    require(encoder->CreateNewFrame(&frame, &options), "PNG");
    // One good filter for all rows is several times faster than trying each, and an app waits.
    wchar_t name[] = L"FilterOption";
    PROPBAG2 option{};
    option.pstrName = name;
    VARIANT filter{};
    filter.vt = VT_UI1;
    filter.bVal = WICPngFilterUp;
    require(options->Write(1u, &option, &filter), "PNG");
    require(frame->Initialize(options.Get()), "PNG");
    require(frame->WriteSource(pixels.Get(), nullptr), "PNG");
    require(frame->Commit(), "PNG");
    require(encoder->Commit(), "PNG");
    STATSTG size{};
    require(stream->Stat(&size, STATFLAG_NONAME), "PNG");
    HGLOBAL memory = nullptr;
    require(GetHGlobalFromStream(stream.Get(), &memory), "PNG");
    const auto *const data = static_cast<const uint8_t *>(GlobalLock(memory));
    if (data == nullptr) {
        throw std::runtime_error("PNG failed");
    }
    Bytes result(data, data + size.cbSize.QuadPart);
    GlobalUnlock(memory);
    return result;
}

Bytes dib_from_png(const Bytes &png) {
    uint32_t width = 0u, height = 0u;
    if (gm_clipboard_png_size(gm_bytes{png.data(), png.size()}, &width, &height) != GM_OK) {
        throw std::runtime_error("not a usable PNG");
    }
    const Com com;
    const auto factory = imaging();
    ComPtr<IWICStream> stream;
    require(factory->CreateStream(&stream), "PNG");
    require(stream->InitializeFromMemory(const_cast<uint8_t *>(png.data()), static_cast<DWORD>(png.size())), "PNG");
    ComPtr<IWICBitmapDecoder> decoder;
    require(factory->CreateDecoder(GUID_ContainerFormatPng, nullptr, &decoder), "PNG");
    require(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand), "PNG");
    ComPtr<IWICBitmapFrameDecode> frame;
    require(decoder->GetFrame(0u, &frame), "PNG");
    UINT real_width = 0u, real_height = 0u;
    require(frame->GetSize(&real_width, &real_height), "PNG");
    if (real_width != width || real_height != height) {
        throw std::runtime_error("the PNG contradicts itself");
    }
    ComPtr<IWICBitmapSource> pixels;
    require(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, frame.Get(), &pixels), "PNG");
    const size_t stride = size_t{width} * 4u;
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = static_cast<LONG>(width);
    header.biHeight = static_cast<LONG>(height);
    header.biPlanes = 1u;
    header.biBitCount = 32u;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(stride * height);
    Bytes result(sizeof(header) + stride * height);
    std::memcpy(result.data(), &header, sizeof(header));
    for (uint32_t row = 0u; row < height; ++row) {
        uint8_t *const line = result.data() + sizeof(header) + stride * (height - 1u - row); // The bottom row is first.
        const WICRect part{0, static_cast<INT>(row), static_cast<INT>(width), 1};
        require(pixels->CopyPixels(&part, static_cast<UINT>(stride), static_cast<UINT>(stride), line), "PNG");
        for (uint32_t column = 0u; column < width; ++column) {
            uint8_t *const pixel = line + size_t{column} * 4u;
            const uint8_t white = static_cast<uint8_t>(255u - pixel[3]);
            for (int channel = 0; channel < 3; ++channel) {
                pixel[channel] = static_cast<uint8_t>(pixel[channel] + white);
            }
            pixel[3] = 255u;
        }
    }
    return result;
}

}
