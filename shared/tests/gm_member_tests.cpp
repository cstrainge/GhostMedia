#include <ghostmedia/gm_core.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

gm_bytes bytes(const std::string &text) {
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

gm_member_message empty() {
    gm_member_message message{};
    message.struct_size = sizeof(message);
    return message;
}

gm_status decode(const std::string &text, uint32_t answered, gm_member_message &message) {
    message = empty();
    return gm_member_decode(bytes(text), answered, &message);
}

std::string encode(const gm_member_message &message, gm_status *status = nullptr) {
    std::string text(8192u, '\0');
    size_t size = 0u;
    const gm_status result = gm_member_encode(&message, {reinterpret_cast<uint8_t *>(text.data()), text.size()}, &size);
    if (status != nullptr) {
        *status = result;
    }
    text.resize(result == GM_OK ? size : 0u);
    return text;
}

struct Example {
    uint32_t answered;
    std::string text;
};

const std::string kGroup = R"("group":{"id":"000102030405060708090a0b0c0d0e0f","term":1,"revision":4,"sha256":")" + std::string(64u, 'a') + "\"}";
const std::string kSession = "\"000102030405060708090a0b0c0d0e0f\"";
const std::string kBoot = "\"00010203-0405-0607-0809-0a0b0c0d0e0f\"";
const std::string kToken = '"' + std::string(64u, 'b') + '"';
const std::string kSignature = '"' + std::string(85u, 'A') + "A==\"";

std::string result(const std::string &inside) {
    return R"({"v":2,"id":9,"type":"result","result":{)" + inside + "}}";
}

std::string request(const std::string &type, const std::string &inside = {}) {
    return R"({"v":2,"id":9,"type":")" + type + '"' + (inside.empty() ? "" : ',' + inside) + '}';
}

const std::string kStereo = R"("profile":{"codec":"pcm_s16le","sample_rate_hz":48000,"channels":2,"channel_layout":"stereo","frames_per_packet":240})";
const std::string kMono = R"("profile":{"codec":"pcm_s16le","sample_rate_hz":48000,"channels":1,"channel_layout":"mono","frames_per_packet":240})";
const std::string kVideo = R"("profile":{"codec":"h264","width":1280,"height":720,"frames_per_second":30})";
const std::string kDevices = R"("from_device":"8412907731","to_device":"18446744073709551615",)";

// Every message once, in the exact bytes that both apps must produce.
const std::vector<Example> kExamples{
    {0u, request("session.hello", "\"versions\":[2],\"boot_id\":" + kBoot + ",\"udp_port\":49152," + kGroup)},
    {0u, request("session.hello", "\"versions\":[2],\"boot_id\":" + kBoot + ",\"udp_port\":49152")},
    {GM_MEMBER_SESSION_HELLO, result("\"version\":2,\"boot_id\":" + kBoot + ",\"udp_port\":51838,\"session_id\":" + kSession + ',' + kGroup)},
    {0u, request("transport.bind", "\"session_id\":" + kSession + ",\"udp_port\":49152")},
    {GM_MEMBER_TRANSPORT_BIND, result(R"("udp_port":51838,"path_state":"bound")")},
    {0u, request("group.read", R"("term":1,"revision":0,"offset":3072)")},
    {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"/+8=","signature":)" + kSignature)},
    {0u, request("device.list", R"("after":"0")")},
    {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":false,"devices":[])")},
    {GM_MEMBER_DEVICE_LIST,
     result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":true,"devices":[{"id":"5","kind":"sound","part":"provide","label":"Speakers \"A\"\\","state":"ready"},)"
            "{\"id\":\"6\",\"kind\":\"camera\",\"part\":\"use\",\"label\":\"Cam\xC3\xA9ra\",\"state\":\"not_permitted\"}]")},
    {0u, request("stream.open", R"("kind":"sound",)" + kDevices + kStereo + R"(,"playout_target_ms":30)")},
    {0u, request("stream.open", R"("kind":"microphone",)" + kDevices + kMono)},
    {0u, request("stream.open", R"("kind":"camera",)" + kDevices + kVideo)},
    {0u, request("stream.open", R"("kind":"input")")},
    {0u, request("stream.open", R"("kind":"clipboard")")},
    {GM_MEMBER_STREAM_OPEN, result(R"("stream_id":2,"state":"open")")},
    {0u, request("stream.start", R"("stream_id":2)")},
    {0u, request("stream.start", R"("stream_id":2,"first_media_timestamp":"0")")},
    {0u, request("stream.start", "\"stream_id\":2,\"attach_token\":" + kToken)},
    {GM_MEMBER_STREAM_START, result(R"("stream_id":2,"state":"started")")},
    {GM_MEMBER_STREAM_START, result(R"("stream_id":2,"state":"started","first_media_timestamp":"77")")},
    {GM_MEMBER_STREAM_START, result("\"stream_id\":2,\"state\":\"started\",\"attach_token\":" + kToken)},
    {0u, request("stream.stop", R"("stream_id":2)")},
    {GM_MEMBER_STREAM_STOP, result(R"("stream_id":2,"state":"stopped")")},
    {0u, request("stream.close", R"("stream_id":4294967295)")},
    {GM_MEMBER_STREAM_CLOSE, result(R"("stream_id":2,"state":"closed")")},
    {0u, request("stream.rekey", R"("stream_id":2,"key_epoch":2)")},
    {GM_MEMBER_STREAM_REKEY, result(R"("stream_id":2,"state":"rekeyed")")},
    {0u, request("camera.keyframe", R"("stream_id":2)")},
    {GM_MEMBER_CAMERA_KEYFRAME, result(R"("stream_id":2,"state":"requested")")},
    {0u, request("ping", R"("token":"a/b")")},
    {GM_MEMBER_PING, result(R"("token":"a/b","monotonic_ns":"123")")},
    {0u, request("session.close")},
    {0u, request("session.close", R"("reason":"duplicate")")},
    {GM_MEMBER_SESSION_CLOSE, result(R"("state":"closed")")},
    {0u, R"({"v":2,"id":9,"type":"error","error":{"code":"RESOURCE_BUSY","message":"in\u000ause","retryable":true}})"},
    {0u, R"({"v":2,"type":"event.group.changed","id":"000102030405060708090a0b0c0d0e0f","term":1,"revision":5,"sha256":")" + std::string(64u, 'a') + "\"}"},
    {0u, R"({"v":2,"type":"event.device.changed"})"},
    {0u, R"({"v":2,"type":"event.stream.stopped","stream_id":2,"reason":"capture_ended"})"},
};

void test_examples() {
    for (const Example &example : kExamples) {
        gm_member_message message = empty();
        const gm_status status = decode(example.text, example.answered, message);
        check(status == GM_OK, example.text + " decodes: " + gm_status_string(status));
        check(status != GM_OK || encode(message) == example.text, "and encodes the same: " + encode(message));
        uint32_t form = 0u;
        uint32_t id = 0u;
        check(gm_member_peek(bytes(example.text), &form, &id) == GM_OK && form == message.form && id == message.id, "and peeks the same");
        size_t size = 0u;
        check(gm_member_encode(&message, {nullptr, 0u}, &size) == GM_BUFFER_TOO_SMALL && size == example.text.size(), "and gives its size");
        // A field too many.
        std::string more = example.text;
        more.insert(more.size() - 1u, ",\"extra\":1");
        check(decode(more, example.answered, message) != GM_OK, more + " is refused");
        for (uint32_t other = 0u; other <= 30u; ++other) {
            const bool result_of_another = example.answered != 0u && other != example.answered;
            check(!result_of_another || decode(example.text, other, message) != GM_OK, "a result does not pass for another request's: " + example.text);
        }
    }
    gm_member_message message = empty();
    check(decode(kExamples[0].text, 0u, message) == GM_OK && message.boot_id[15] == 15u && message.group.revision == 4u &&
              message.group.sha256[0] == 0xAAu && message.has_group == 1u && message.udp_port == 49152u,
          "a hello's fields");
    check(decode(kExamples[6].text, GM_MEMBER_GROUP_READ, message) == GM_OK && message.block_size == 2u && message.block[0] == 0xFFu &&
              message.block[1] == 0xEFu && message.size == 552u,
          "a block's bytes");
    check(decode(kExamples[10].text, 0u, message) == GM_OK && message.to_device == 0xFFFFFFFFFFFFFFFFull && message.audio.payload_bytes == GM_AUDIO_PCM_S16LE_PAYLOAD_BYTES,
          "a stream's devices and profile");
}

void test_refused() {
    const std::string other_order = R"({"type":"ping","token":"x", "id":9,"v":2})";
    gm_member_message message = empty();
    check(decode(other_order, 0u, message) == GM_OK, "another order and spaces are fine");
    check(decode(request("session.hello", "\"versions\":[3,2],\"boot_id\":" + kBoot + ",\"udp_port\":1"), 0u, message) == GM_OK, "a newer version beside ours");
    check(decode(R"({"v":1,"id":1,"type":"ping","token":"x"})", 0u, message) == GM_UNSUPPORTED_VERSION, "0.2 is told apart");
    const std::string hello = "\"boot_id\":" + kBoot + ",\"udp_port\":1,\"versions\":";
    const std::vector<Example> bad{
        {0u, ""}, {0u, "[]"}, {0u, "{}"}, {0u, request("status.get")}, {0u, request("event.group.changed")},
        {0u, request("session.hello", hello + "[]")}, {0u, request("session.hello", hello + "[3]")}, {0u, request("session.hello", hello + "[2,2]")},
        {0u, request("session.hello", hello + "[2,3]")}, {0u, request("session.hello", hello + "[2,0]")},
        {0u, request("transport.bind", "\"session_id\":" + kSession + ",\"udp_port\":0")},
        {0u, request("transport.bind", "\"session_id\":" + kSession + ",\"udp_port\":65536")},
        {0u, request("transport.bind", "\"session_id\":\"000102030405060708090A0B0C0D0E0F\",\"udp_port\":1")},
        {0u, request("transport.bind", "\"session_id\":\"" + std::string(32u, '0') + "\",\"udp_port\":1")},
        {0u, request("group.read", R"("term":0,"revision":0,"offset":0)")},
        {0u, request("group.read", R"("term":1,"revision":0,"offset":55316)")},
        {0u, request("device.list", R"("after":0)")}, {0u, request("device.list", R"("after":"01")")},
        {0u, request("device.list", R"("after":"18446744073709551616")")},
        {0u, request("stream.open", R"("kind":"screen",)" + kDevices + kVideo)},
        {0u, request("stream.open", R"("kind":"input",)" + kDevices + kVideo)},
        {0u, request("stream.open", R"("kind":"microphone",)" + kDevices + kStereo)},
        {0u, request("stream.open", R"("kind":"sound",)" + kDevices + kMono + R"(,"playout_target_ms":30)")},
        {0u, request("stream.open", R"("kind":"sound",)" + kDevices + kStereo + R"(,"playout_target_ms":14)")},
        {0u, request("stream.open", R"("kind":"sound",)" + kDevices + kStereo)},
        {0u, request("stream.open", R"("kind":"camera","from_device":"0","to_device":"1",)" + kVideo)},
        {0u, request("stream.start", R"("stream_id":0)")},
        {0u, request("stream.start", "\"stream_id\":2,\"first_media_timestamp\":\"0\",\"attach_token\":" + kToken)},
        {0u, request("stream.start", R"("stream_id":2,"attach_token":"bb")")},
        {0u, request("stream.rekey", R"("stream_id":2,"key_epoch":1)")},
        {0u, request("ping", R"("token":"")")}, {0u, request("ping", "\"token\":\"" + std::string(65u, 'x') + '"')},
        {0u, request("ping", R"("token":"a\u0000b")")}, {0u, request("session.close", R"("reason":"")")},
        {0u, R"({"v":2,"id":0,"type":"ping","token":"x"})"}, {0u, R"({"v":2,"type":"ping","token":"x"})"},
        {0u, R"({"v":2,"id":1,"type":"error","error":{"code":"ODD","message":"","retryable":true}})"},
        {0u, R"({"v":2,"id":1,"type":"event.device.changed"})"},
        {GM_MEMBER_STREAM_STOP, result(R"("stream_id":2,"state":"closed")")},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":1,"data":"/+8=","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"/+9=","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"/+8","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"/=8=","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"====","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"","signature":)" + kSignature)},
        {GM_MEMBER_GROUP_READ, result(R"("revision":4,"size":552,"data":"/+8=","signature":"AAAA")")},
        {GM_MEMBER_GROUP_READ, result("\"revision\":4,\"size\":55316,\"data\":\"" + std::string(4100u, 'A') + "\",\"signature\":" + kSignature)},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":true,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","more":false,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("input":"ready","clipboard":"stopped","more":false,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"","input":"ready","clipboard":"stopped","more":false,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"a\nb","input":"ready","clipboard":"stopped","more":false,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"off","clipboard":"ready","more":false,"devices":[])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":false,"devices":[{"id":"6","kind":"sound","part":"use","label":"a","state":"ready"},{"id":"6","kind":"sound","part":"use","label":"b","state":"ready"}])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":false,"devices":[{"id":"6","kind":"input","part":"use","label":"a","state":"ready"}])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":false,"devices":[{"id":"6","kind":"sound","part":"use","label":"","state":"ready"}])")},
        {GM_MEMBER_DEVICE_LIST, result(R"("name":"Studio","input":"ready","clipboard":"stopped","more":false,"devices":[{"id":"6","kind":"sound","part":"use","label":"a\nb","state":"ready"}])")},
    };
    for (const Example &each : bad) {
        check(decode(each.text, each.answered, message) != GM_OK, "refused: " + each.text.substr(0u, 160u));
        check(message.form == 0u && message.id == 0u && message.stream_id == 0u, "and nothing is left of it");
    }
}

void test_encode_checks() {
    gm_status status = GM_OK;
    gm_member_message message = empty();
    message.form = GM_MEMBER_REQUEST;
    message.kind = GM_MEMBER_PING;
    message.id = 1u;
    encode(message, &status);
    check(status == GM_BAD_ARGUMENT, "a ping needs a token");
    std::memset(message.token, 'x', sizeof(message.token));
    encode(message, &status);
    check(status == GM_BAD_ARGUMENT, "with an end");
    message.token[4] = '\0';
    check(encode(message, &status) == R"({"v":2,"id":1,"type":"ping","token":"xxxx"})", "then it encodes");
    message.id = 0u;
    encode(message, &status);
    check(status == GM_BAD_ARGUMENT, "a request needs a number");
    check(gm_member_encode(nullptr, {nullptr, 0u}, nullptr) == GM_BAD_ARGUMENT, "no message");

    // The largest messages must stay inside the limits of the parser.
    message = empty();
    message.form = GM_MEMBER_RESULT;
    message.kind = GM_MEMBER_GROUP_READ;
    message.id = 0xFFFFFFFFu;
    message.group.revision = 0xFFFFFFFFu;
    message.size = GM_MEMBER_GROUP_MAX_BYTES;
    message.block_size = GM_MEMBER_BLOCK_BYTES;
    std::memset(message.block, 0xFF, sizeof(message.block));
    gm_member_message back = empty();
    std::string text = encode(message);
    check(decode(text, GM_MEMBER_GROUP_READ, back) == GM_OK && encode(back) == text && std::memcmp(back.block, message.block, sizeof(back.block)) == 0,
          "a full block of slashes");
    message = empty();
    message.form = GM_MEMBER_RESULT;
    message.kind = GM_MEMBER_DEVICE_LIST;
    message.input_state = GM_MEMBER_DEVICE_STOPPED;
    std::memset(message.name, '"', GM_GROUP_LABEL_BYTES);
    message.clipboard_state = GM_MEMBER_DEVICE_NOT_PERMITTED;
    message.id = 1u;
    message.more = 1u;
    message.device_count = GM_MEMBER_MAX_DEVICES;
    for (uint32_t index = 0u; index < GM_MEMBER_MAX_DEVICES; ++index) {
        gm_member_device &device = message.devices[index];
        device.id = 0xFFFFFFFFFFFFFFF0ull + index;
        device.kind = GM_GROUP_MICROPHONE;
        device.part = GM_MEMBER_PROVIDES;
        device.state = GM_MEMBER_DEVICE_NOT_PERMITTED;
        std::memset(device.label, '"', GM_MEMBER_DEVICE_LABEL_BYTES);
    }
    text = encode(message);
    check(decode(text, GM_MEMBER_DEVICE_LIST, back) == GM_OK && encode(back) == text, "a full list of devices");
}

// Whatever arrives is refused, or encodes to a message that means the same.
void test_noise() {
    std::mt19937 random(5u);
    constexpr char kUseful[] = "{}[],:\"\\0129abfntruesl.-=+/ ";
    size_t accepted = 0u;
    for (int round = 0; round < 60000; ++round) {
        const Example &example = kExamples[random() % kExamples.size()];
        std::string text = example.text;
        for (uint32_t change = round % 2 == 0 ? 2u : random() % 3u; change < 3u; ++change) { // Mostly one.
            const size_t at = random() % text.size();
            switch (random() % 4u) {
            case 0u: text[at] = static_cast<char>(random()); break;
            case 1u: text.erase(at, 1u + random() % 3u); break;
            case 2u: text.insert(at, 1u, kUseful[random() % (sizeof(kUseful) - 1u)]); break;
            default: text[at] = kUseful[random() % (sizeof(kUseful) - 1u)]; break;
            }
            if (text.empty()) {
                text = "{";
            }
        }
        gm_member_message message = empty();
        if (decode(text, example.answered, message) != GM_OK) {
            continue;
        }
        ++accepted;
        const std::string once = encode(message);
        gm_member_message again = empty();
        check(!once.empty() && decode(once, example.answered, again) == GM_OK && encode(again) == once, "noise survives a round trip: " + text);
    }
    check(accepted > 1000u && accepted < 59000u, "the noise reached both outcomes: " + std::to_string(accepted));
}
}

int main() {
    test_examples();
    test_refused();
    test_encode_checks();
    test_noise();
    if (failures == 0) {
        std::puts("all member message tests passed");
    }
    return failures == 0 ? 0 : 1;
}
