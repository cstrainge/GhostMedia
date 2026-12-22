// source <dll>    reads the camera source directly, without installing anything
// decoder         decodes video as the Mac sends it, and damaged video
// file <gmv> <height> [picture]  decodes a recorded video connection, and saves the last NV12 picture
// live [seconds]  shows the installed camera to this user and reads it as an application would
// show [seconds]  only shows it, for trying it in other applications
#include "camera_feeder.h"
#include "camera_pipe.h"
#include "test_encoder.h"
#include "video_decoder.h"
#include "virtual_camera.h"

#include <ghostmedia/gm_core.h>

#define NOMINMAX
#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace ghostmedia::win;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

std::atomic<int> failures{0};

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

// Must match camera_source.cpp.
constexpr GUID kPipeNameAttribute = {0x0c6f1f0a, 0x53b2, 0x4a0e, {0x9b, 0x5d, 0x67, 0x1e, 0x20, 0x8a, 0x44, 0xc3}};

// Shows the moving test picture until it is destroyed, encoded and decoded as in real use.
class TestVideo {
public:
    explicit TestVideo(CameraFeeder &feeder) : thread_([this, &feeder] {
        try {
            require(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
            TestEncoder encoder(kCameraWidth, kCameraHeight);
            feeder.begin();
            auto due = Clock::now();
            for (uint64_t number = 0u; !stop_; ++number) {
                check(feeder.frame(encoder.encode(make_test_picture(number, kCameraWidth, kCameraHeight))),
                      "a frame decodes");
                due += std::chrono::nanoseconds(1'000'000'000ll / kCameraFramesPerSecond);
                std::this_thread::sleep_until(due);
            }
            feeder.end();
        } catch (const std::exception &error) {
            std::printf("FAIL: %s\n", error.what());
            ++failures;
        }
    }) {}
    ~TestVideo() {
        stop_ = true;
        thread_.join();
    }

private:
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

bool wait_until(const std::function<bool()> &condition) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        if (Clock::now() > deadline) {
            return false;
        }
        Sleep(10u);
    }
    return true;
}

// Reads frames and checks their size, rate and content.
void read_frames(IMFMediaSource *source, double seconds, bool playing) {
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
                sum = sum * 31u + data[width * 8u + x];
            }
            changed += sum != last_sum ? 1u : 0u;
            last_sum = sum;
            // The middle of the fourth bar is green unless the white line covers it. The
            // first frames can still be black.
            const size_t x = width * 7u / 16u;
            const BYTE luma = data[width * (height / 2u) + x];
            const auto near_to = [luma](int value) { return std::abs(luma - value) <= 12; };
            const bool right = playing ? near_to(134) || near_to(235) || (frames < 15u && luma == 16u) : luma == 16u;
            wrong_color += right ? 0u : 1u;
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
    check(playing ? rate > 27.0 && rate < 33.0 : rate > 15.0 && rate < 33.0, "the frame rate is right");
    check(wrong_size == 0u, "every frame has the full size");
    check(wrong_color == 0u, "the colors are right");
    check(out_of_order == 0u, "the timestamps increase");
    check(playing ? changed * 10u >= frames * 8u : changed <= 1u, playing ? "the picture moves" : "black does not move");
}

// Reads the camera as RGB. The colors are right only if its media type says how to convert.
void check_rgb(IMFMediaSource *source) {
    ComPtr<IMFAttributes> options;
    require(MFCreateAttributes(&options, 1u), "options");
    require(options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE), "options");
    ComPtr<IMFSourceReader> reader;
    require(MFCreateSourceReaderFromMediaSource(source, options.Get(), &reader), "source reader");
    ComPtr<IMFMediaType> type;
    require(MFCreateMediaType(&type), "RGB type");
    require(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "RGB type");
    require(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32), "RGB type");
    const DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    require(reader->SetCurrentMediaType(video, nullptr, type.Get()), "RGB type");
    // 75% bars: every channel is 0 or 191. Red, green, blue.
    constexpr int kBars[8][3] = {{191, 191, 191}, {191, 191, 0}, {0, 191, 191}, {0, 191, 0},
                                 {191, 0, 191},   {191, 0, 0},   {0, 0, 191},   {0, 0, 0}};
    int worst = 255;
    for (int frame = 0; frame < 45; ++frame) { // Black frames can come first.
        DWORD flags = 0u;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        require(reader->ReadSample(video, 0u, nullptr, &flags, &time, &sample), "read a frame");
        if (sample == nullptr) {
            continue;
        }
        ComPtr<IMFMediaBuffer> buffer;
        require(sample->ConvertToContiguousBuffer(&buffer), "frame data");
        BYTE *data = nullptr;
        DWORD size = 0u;
        require(buffer->Lock(&data, nullptr, &size), "lock a frame");
        if (size == kCameraWidth * kCameraHeight * 4u) {
            int difference = 0;
            for (unsigned bar = 0u; bar < 8u; ++bar) {
                const BYTE *pixel = data + (size_t{kCameraWidth} * (kCameraHeight / 2u) + kCameraWidth * (bar * 2u + 1u) / 16u) * 4u;
                for (int channel = 0; channel < 3; ++channel) {
                    difference = std::max(difference, std::abs(pixel[2 - channel] - kBars[bar][channel]));
                }
            }
            worst = std::min(worst, difference); // The white line can cover one bar.
        }
        buffer->Unlock();
    }
    std::printf("RGB colors differ by at most %d\n", worst);
    check(worst <= 8, "the colors are right after conversion to RGB");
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
    const std::wstring pipe = L"\\\\.\\pipe\\GhostMediaCameraTest" + std::to_wstring(GetCurrentProcessId());
    CameraFeeder feeder(pipe, std::chrono::milliseconds(0), [](const std::string &message) { std::printf("%s\n", message.c_str()); });
    uint64_t last_use = 0u;
    for (const bool video : {false, true, true}) { // The service opens and closes it repeatedly.
        ComPtr<IMFActivate> activate;
        require(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate)), "create");
        require(activate->SetString(kPipeNameAttribute, pipe.c_str()), "pipe name");
        ComPtr<IMFMediaSource> source;
        require(activate->ActivateObject(IID_PPV_ARGS(&source)), "activate");
        check(feeder.in_use() == 0u, "opening the camera alone does not start it");
        {
            const std::unique_ptr<TestVideo> playing = video ? std::make_unique<TestVideo>(feeder) : nullptr;
            std::atomic<uint64_t> use{0u};
            std::atomic<bool> done{false};
            std::thread watcher([&] {
                while (!done) {
                    use = std::max(use.load(), feeder.in_use());
                    Sleep(5u);
                }
            });
            read_frames(source.Get(), 2.0, video);
            done = true;
            watcher.join();
            check(use > last_use, "watching is noticed as a new use");
            last_use = use;
        }
        require(activate->ShutdownObject(), "shut down");
        check(wait_until([&] { return feeder.in_use() == 0u; }), "closing the camera is noticed");
        DWORD characteristics = 0u;
        check(FAILED(source->GetCharacteristics(&characteristics)), "it stays shut down");
    }
    ComPtr<IMFActivate> activate;
    require(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate)), "create");
    require(activate->SetString(kPipeNameAttribute, pipe.c_str()), "pipe name");
    ComPtr<IMFMediaSource> source;
    require(activate->ActivateObject(IID_PPV_ARGS(&source)), "activate");
    {
        const TestVideo playing(feeder);
        check_rgb(source.Get());
    }
    require(activate->ShutdownObject(), "shut down");
}

void test_decoder() {
    for (const auto &[width, height] : {std::pair{1280u, 720u}, std::pair{1920u, 1080u}}) {
        TestEncoder encoder(width, height);
        VideoDecoder decoder(width, height);
        std::vector<uint8_t> picture;
        double worst_ms = 0.0;
        for (uint64_t number = 0u; number < 30u; ++number) {
            const std::vector<uint8_t> original = make_test_picture(number, width, height);
            const std::vector<uint8_t> encoded = encoder.encode(original);
            const auto began = Clock::now();
            check(decoder.decode(encoded, picture) == VideoDecoder::Result::picture, "every frame gives a picture at once");
            worst_ms = std::max(worst_ms, std::chrono::duration<double, std::milli>(Clock::now() - began).count());
            uint64_t difference = 0u;
            for (size_t index = 0u; index < original.size() && picture.size() == original.size(); ++index) {
                difference += static_cast<uint64_t>(std::abs(original[index] - picture[index]));
            }
            check(picture.size() == original.size() && difference < original.size() * 4u, "the picture looks the same");
        }
        std::printf("%ux%u: slowest decode %.1f ms\n", width, height, worst_ms);
    }

    bool refused = false;
    try {
        VideoDecoder decoder(1280u, 720u);
        std::vector<uint8_t> picture;
        TestEncoder encoder(1920u, 1080u);
        for (uint64_t number = 0u; number < 5u; ++number) {
            (void)decoder.decode(encoder.encode(make_test_picture(number, 1920u, 1080u)), picture);
        }
    } catch (const std::exception &error) {
        refused = std::string_view(error.what()).find("wrong size") != std::string_view::npos;
    }
    check(refused, "video of another size is refused");

    // Damaged and random input must neither crash nor stop later video from working.
    std::mt19937 random(1u);
    for (int round = 0; round < 6; ++round) {
        TestEncoder encoder(1280u, 720u);
        VideoDecoder decoder(1280u, 720u);
        std::vector<uint8_t> picture;
        try {
            for (uint64_t number = 0u; number < 8u; ++number) {
                std::vector<uint8_t> frame = encoder.encode(make_test_picture(number, 1280u, 720u));
                if (round == 5) {
                    std::generate(frame.begin(), frame.end(), [&] { return static_cast<uint8_t>(random()); });
                } else if (round == 4) {
                    frame.resize(1u + random() % frame.size());
                } else {
                    for (int change = 0; change < 20; ++change) {
                        frame[random() % frame.size()] = static_cast<uint8_t>(random());
                    }
                }
                (void)decoder.decode(frame, picture);
            }
            TestEncoder fresh(1280u, 720u);
            bool recovered = false;
            for (uint64_t number = 0u; number < 5u; ++number) {
                recovered = decoder.decode(fresh.encode(make_test_picture(number, 1280u, 720u)), picture) ==
                                VideoDecoder::Result::picture || recovered;
            }
            check(recovered, "a keyframe recovers from damage");
        } catch (const std::exception &error) {
            std::printf("damaged video ended the decoder: %s\n", error.what()); // Also allowed.
        }
    }
}

void test_file(const std::filesystem::path &path, uint32_t height, const std::filesystem::path &save) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> text((std::istreambuf_iterator<char>(file)), {});
    const auto *bytes = reinterpret_cast<const uint8_t *>(text.data());
    VideoDecoder decoder(height * 16u / 9u, height);
    std::vector<uint8_t> picture;
    size_t at = 0u;
    unsigned frames = 0u;
    unsigned keyframes = 0u;
    unsigned at_once = 0u;
    double worst_ms = 0.0;
    uint64_t last_time = 0u;
    while (at < text.size()) {
        gm_video_frame_header header{};
        header.struct_size = sizeof(header);
        if (text.size() - at < GM_VIDEO_FRAME_HEADER_BYTES ||
            gm_video_decode_frame_header(gm_bytes{bytes + at, GM_VIDEO_FRAME_HEADER_BYTES}, frames == 0u ? 1u : 0u,
                                         &header) != GM_OK ||
            text.size() - at - GM_VIDEO_FRAME_HEADER_BYTES < header.payload_length) {
            throw std::runtime_error("the recording is malformed");
        }
        check(frames == 0u || header.capture_time_us > last_time, "the capture time increases");
        last_time = header.capture_time_us;
        at += GM_VIDEO_FRAME_HEADER_BYTES;
        const auto began = Clock::now();
        const auto result = decoder.decode({bytes + at, header.payload_length}, picture);
        worst_ms = std::max(worst_ms, std::chrono::duration<double, std::milli>(Clock::now() - began).count());
        check(result != VideoDecoder::Result::failed, "every frame decodes");
        at_once += result == VideoDecoder::Result::picture ? 1u : 0u;
        keyframes += header.flags;
        at += header.payload_length;
        ++frames;
    }
    std::printf("%u frames, %u keyframes, %u pictures at once, slowest %.1f ms\n", frames, keyframes, at_once, worst_ms);
    check(frames != 0u && at_once == frames, "every frame gives its picture at once");
    if (!save.empty()) {
        std::ofstream(save, std::ios::binary).write(reinterpret_cast<const char *>(picture.data()),
                                                   static_cast<std::streamsize>(picture.size()));
    }
}

// Every picture must come out in order, once, and late by the chosen delay.
void test_delay() {
    const std::wstring pipe = L"\\\\.\\pipe\\GhostMediaCameraDelayTest" + std::to_wstring(GetCurrentProcessId());
    CameraFeeder feeder(pipe, std::chrono::milliseconds(110), [](const std::string &message) { std::printf("%s\n", message.c_str()); });
    HANDLE client = INVALID_HANDLE_VALUE;
    check(wait_until([&] {
              client = CreateFileW(pipe.c_str(), GENERIC_READ, 0u, nullptr, OPEN_EXISTING, 0u, nullptr);
              return client != INVALID_HANDLE_VALUE;
          }),
          "the pipe opens");
    constexpr int kPictures = 90;
    std::vector<Clock::time_point> shown(kPictures);
    std::thread sender([&] {
        for (int index = 0; index < kPictures; ++index) {
            Sleep(33u);
            shown[static_cast<size_t>(index)] = Clock::now();
            feeder.show(std::vector<uint8_t>(kCameraPictureBytes, static_cast<uint8_t>(index)));
        }
    });
    const auto read = [&](void *data, size_t size) {
        for (size_t at = 0u; at < size;) {
            DWORD done = 0u;
            if (!ReadFile(client, static_cast<uint8_t *>(data) + at, static_cast<DWORD>(size - at), &done, nullptr)) {
                return false;
            }
            at += done;
        }
        return true;
    };
    std::vector<uint8_t> picture(kCameraPictureBytes);
    double least = 1e9;
    double most = 0.0;
    int next = 0;
    CameraPipeHeader header{};
    while (next < kPictures && read(&header, sizeof(header)) && read(picture.data(), picture.size()) &&
           picture.front() == next && picture.back() == next) {
        const double late = std::chrono::duration<double, std::milli>(Clock::now() - shown[static_cast<size_t>(next)]).count();
        least = std::min(least, late);
        most = std::max(most, late);
        ++next;
    }
    sender.join();
    CloseHandle(client);
    std::printf("%d pictures, %.1f to %.1f ms late\n", next, least, most);
    check(next == kPictures, "every picture arrives once and in order");
    check(least >= 109.0 && most < 160.0, "each is late by the delay");
}

void test_live(double seconds, bool read) {
    const VirtualCamera camera;
    std::printf("the camera is available\n");
    // Like the real app, unless that is already running.
    CameraFeeder feeder(std::chrono::milliseconds(0), [](const std::string &message) { std::printf("%s\n", message.c_str()); });
    const TestVideo playing(feeder);
    if (!read) {
        std::fflush(stdout);
        Sleep(static_cast<DWORD>(seconds * 1000.0));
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
        read_frames(source.Get(), seconds, true);
        (void)ours->ShutdownObject();
    }
}

}

int wmain(int count, wchar_t **arguments) {
    const std::wstring_view mode = count >= 2 ? arguments[1] : L"";
    try {
        require(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
        require(MFStartup(MF_VERSION), "Media Foundation");
        if (mode == L"source" && count == 3) {
            test_source(arguments[2]);
        } else if (mode == L"decoder") {
            test_decoder();
        } else if (mode == L"file" && count >= 4) {
            test_file(arguments[2], static_cast<uint32_t>(std::stoul(arguments[3])), count == 5 ? arguments[4] : L"");
        } else if (mode == L"delay") {
            test_delay();
        } else if (mode == L"live") {
            test_live(count == 3 ? std::stod(arguments[2]) : 5.0, true);
        } else if (mode == L"show") {
            test_live(count == 3 ? std::stod(arguments[2]) : 600.0, false);
        } else {
            std::printf("usage: GhostMediaWinCameraTests source <dll> | decoder | delay | file <gmv> <height> [picture] | live [seconds] | show [seconds]\n");
            return 2;
        }
    } catch (const std::exception &error) {
        std::printf("FAIL: %s\n", error.what());
        return 1;
    }
    std::printf(failures == 0 ? "passed\n" : "%d checks failed\n", failures.load());
    return failures == 0 ? 0 : 1;
}
