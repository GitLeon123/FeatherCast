#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "dpapi_scope.hpp"
#include "file_transfer.hpp"
#include "phone_crypto.hpp"
#include "phone_messages.hpp"
#include "phone_protocol.hpp"
#include "phone_service.hpp"
#include "phone_screen_buffer.hpp"
#include "test_framework.hpp"

#include <chrono>
#include <barrier>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace feathercast::phone;
namespace crypto = feathercast::phone::crypto;

namespace {

Bytes Hex(std::string_view text) { return *HexDecode(text); }

std::string QueryParam(const std::string& uri, const std::string& key) {
  const std::string needle = key + "=";
  size_t pos = uri.find("?" + needle);
  if (pos == std::string::npos) pos = uri.find("&" + needle);
  if (pos == std::string::npos) return {};
  pos += needle.size() + 1;
  const size_t end = uri.find('&', pos);
  return uri.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
}

void TestEncodings() {
  const Bytes data = ToBytes("any carnal pleas");
  assert(Base64UrlEncode(data) == "YW55IGNhcm5hbCBwbGVhcw");
  assert(*Base64UrlDecode("YW55IGNhcm5hbCBwbGVhcw") == data);
  assert(*Base64UrlDecode("YW55IGNhcm5hbCBwbGVhcw==") == data);
  const Bytes binary{0xfb, 0xff, 0x00, 0x10};
  assert(Base64UrlEncode(binary) == "-_8AEA");
  assert(*Base64UrlDecode("-_8AEA") == binary);
  assert(!Base64UrlDecode("a"));
  assert(HexEncode(binary) == "fbff0010");
  assert(*HexDecode("FBFF0010") == binary);
  assert(UrlEncode("My PC #1") == "My%20PC%20%231");
}

void TestFraming() {
  FrameDecoder decoder;
  const Bytes one = EncodeFrame(ToBytes("hello"));
  const Bytes two = EncodeFrame(ToBytes("world!"));
  Bytes stream = one;
  stream.insert(stream.end(), two.begin(), two.end());
  decoder.Push(stream.data(), 3);
  assert(!decoder.Next());
  decoder.Push(stream.data() + 3, stream.size() - 3);
  assert(*decoder.Next() == ToBytes("hello"));
  assert(*decoder.Next() == ToBytes("world!"));
  assert(!decoder.Next());

  // A large transfer must not leave its buffer allocated afterwards.
  FrameDecoder large;
  const Bytes big = EncodeFrame(Bytes(4 * 1024 * 1024, 0x5a));
  for (size_t at = 0; at < big.size(); at += 64 * 1024) {
    large.Push(big.data() + at, std::min<size_t>(64 * 1024, big.size() - at));
  }
  const auto bigFrame = large.Next();
  assert(bigFrame && bigFrame->size() == 4 * 1024 * 1024);
  assert(large.Capacity() <= 256 * 1024);
  large.Push(one.data(), one.size());
  assert(*large.Next() == ToBytes("hello"));

  FrameDecoder hostile;
  const std::uint8_t huge[4] = {0xff, 0xff, 0xff, 0xff};
  hostile.Push(huge, 4);
  assert(!hostile.Next());
  assert(hostile.Failed());

  FrameDecoder handshake;
  Bytes largeHandshake;
  AppendU32(largeHandshake, 64 * 1024 + 1);
  handshake.Push(largeHandshake.data(), largeHandshake.size());
  assert(!handshake.Next(64 * 1024));
  assert(handshake.Failed());

  const Bytes packed = PackPayload("{\"type\":\"x\"}", Bytes{1, 2, 3});
  const auto payload = UnpackPayload(packed);
  assert(payload && payload->json == "{\"type\":\"x\"}");
  assert((payload->binary == Bytes{1, 2, 3}));
  assert(!UnpackPayload(Bytes{0, 0, 0, 9, 'a'}));

  const Bytes nonce = CounterNonce(0x0102);
  assert(nonce.size() == 12 && nonce[10] == 0x01 && nonce[11] == 0x02 && nonce[0] == 0);

  const std::string json =
      Json("t").Str("s", "a\"b\n").Int("n", -5).Bool("b", true).Build();
  const auto parsed = feathercast::json::Parse(json);
  assert(parsed && JsonString(*parsed, "s") == "a\"b\n");
  assert(JsonInt(*parsed, "n") == -5 && JsonBool(*parsed, "b"));
}

void TestCrypto() {
  // Failed HMACs are empty; an empty proof must never match one.
  assert(!crypto::ConstantTimeEquals(Bytes{}, Bytes{}));
  assert(crypto::ConstantTimeEquals(Bytes{1, 2, 3}, Bytes{1, 2, 3}));
  assert(!crypto::ConstantTimeEquals(Bytes{1, 2, 3}, Bytes{1, 2, 4}));
  assert(!crypto::ConstantTimeEquals(Bytes{1, 2}, Bytes{1, 2, 3}));
  // RFC 4231 test case 2.
  assert(HexEncode(crypto::HmacSha256(ToBytes("Jefe"),
                                      ToBytes("what do ya want for nothing?"))) ==
         "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  // RFC 5869 test case 1.
  const Bytes okm = crypto::Hkdf(Bytes(22, 0x0b), Hex("000102030405060708090a0b0c"),
                                 std::string_view("\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9", 10),
                                 42);
  assert(HexEncode(okm) ==
         "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
         "34007208d5b887185865");
  // RFC 5869 rejects lengths over 255 * HashLen and returns empty for 0.
  assert(crypto::Hkdf(Bytes(22, 0x0b), Hex("000102030405060708090a0b0c"), "info", 0).empty());
  assert(crypto::Hkdf(Bytes(22, 0x0b), Hex("000102030405060708090a0b0c"), "info", 255 * 32 + 1)
             .empty());

  // AES-256-GCM, NIST test vector (key/iv all zero, 16 zero bytes).
  const auto sealed = crypto::AesGcmEncrypt(Bytes(32, 0), Bytes(12, 0), Bytes(16, 0));
  assert(sealed && HexEncode(*sealed) ==
                       "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919");
  const Bytes key = crypto::RandomBytes(32);
  const auto message = crypto::AesGcmEncrypt(key, CounterNonce(7), ToBytes("secret"));
  assert(message);
  assert(*crypto::AesGcmDecrypt(key, CounterNonce(7), *message) == ToBytes("secret"));
  assert(!crypto::AesGcmDecrypt(key, CounterNonce(8), *message));
  Bytes tampered = *message;
  tampered[0] ^= 1;
  assert(!crypto::AesGcmDecrypt(key, CounterNonce(7), tampered));
  assert(crypto::AesGcmEncrypt(key, CounterNonce(1), Bytes{}));

  auto a = crypto::EcdhKeyPair::Generate();
  auto b = crypto::EcdhKeyPair::Generate();
  assert(a && b && a->PublicKey().size() == 65 && a->PublicKey()[0] == 0x04);
  const auto ab = a->Agree(b->PublicKey());
  const auto ba = b->Agree(a->PublicKey());
  assert(ab && ba && *ab == *ba && ab->size() == 32);
  auto restored = crypto::EcdhKeyPair::Import(a->ExportPrivate());
  assert(restored && restored->PublicKey() == a->PublicKey());
  assert(*restored->Agree(b->PublicKey()) == *ab);
  assert(!a->Agree(Bytes(65, 0)));

  const auto sealedSecret = crypto::Protect(ToBytes("link"));
  assert(sealedSecret && *crypto::Unprotect(*sealedSecret) == ToBytes("link"));
}

// A minimal phone client used to exercise the real service over loopback.
class FakePhone {
 public:
  // source binds another loopback address, standing in for another device.
  explicit FakePhone(std::uint16_t port, const char* source = nullptr) {
    socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (source) {
      sockaddr_in local{};
      local.sin_family = AF_INET;
      inet_pton(AF_INET, source, &local.sin_addr);
      if (bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) return;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    connected_ = connect(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    DWORD timeout = 5000;
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
               sizeof(timeout));
  }
  ~FakePhone() { closesocket(socket_); }

  bool Connected() const { return connected_; }

  void SendPlain(const std::string& json) {
    const Bytes frame = EncodeFrame(ToBytes(json));
    send(socket_, reinterpret_cast<const char*>(frame.data()), static_cast<int>(frame.size()), 0);
  }

  std::optional<Bytes> ReadFrame() {
    for (;;) {
      if (auto frame = decoder_.Next()) return frame;
      char buffer[4096];
      const int received = recv(socket_, buffer, sizeof(buffer), 0);
      if (received <= 0) return std::nullopt;
      decoder_.Push(reinterpret_cast<std::uint8_t*>(buffer), static_cast<size_t>(received));
    }
  }

  std::optional<feathercast::json::Value> ReadPlain() {
    const auto frame = ReadFrame();
    if (!frame) return std::nullopt;
    return feathercast::json::Parse(
        std::string_view(reinterpret_cast<const char*>(frame->data()), frame->size()));
  }

  void SendSealed(const std::string& json, const Bytes& binary = {}) {
    const auto sealed =
        crypto::AesGcmEncrypt(sendKey, CounterNonce(sendCounter++), PackPayload(json, binary));
    const Bytes frame = EncodeFrame(*sealed);
    send(socket_, reinterpret_cast<const char*>(frame.data()), static_cast<int>(frame.size()), 0);
  }

  std::optional<Payload> ReadSealed() {
    const auto frame = ReadFrame();
    if (!frame) return std::nullopt;
    const auto plain = crypto::AesGcmDecrypt(recvKey, CounterNonce(recvCounter++), *frame);
    if (!plain) return std::nullopt;
    return UnpackPayload(*plain);
  }

  bool Authenticate(const std::string& deviceId, const Bytes& linkKey, const std::string& screen = {}) {
    return BeginAuthentication(deviceId, linkKey, screen) && CompleteAuthentication();
  }

  bool BeginAuthentication(const std::string& deviceId, const Bytes& linkKey, const std::string& screen = {}) {
    linkKey_ = linkKey;
    phoneNonce_ = crypto::RandomBytes(16);
    auto hello = Json("hello").Str("deviceId", deviceId).Str("nonce", Base64UrlEncode(phoneNonce_));
    if (!screen.empty()) hello.Str("screen", screen);
    SendPlain(hello.Build());
    const auto challenge = ReadPlain();
    if (!challenge || JsonString(*challenge, "type") != "challenge") return false;
    pcNonce_ = *Base64UrlDecode(JsonString(*challenge, "nonce"));
    return true;
  }

  bool CompleteAuthentication() {
    const Bytes phoneLabel = ToBytes(kPhoneAuthLabel);
    const Bytes pcLabel = ToBytes(kPcAuthLabel);
    SendPlain(Json("auth")
                  .Str("mac", Base64UrlEncode(crypto::HmacSha256(
                                  linkKey_, Concat({&phoneLabel, &phoneNonce_, &pcNonce_}))))
                  .Build());
    const auto welcome = ReadPlain();
    if (!welcome || JsonString(*welcome, "type") != "welcome") return false;
    const Bytes expected =
        crypto::HmacSha256(linkKey_, Concat({&pcLabel, &phoneNonce_, &pcNonce_}));
    if (*Base64UrlDecode(JsonString(*welcome, "mac")) != expected) return false;
    const Bytes salt = Concat({&phoneNonce_, &pcNonce_});
    sendKey = crypto::Hkdf(linkKey_, salt, kPhoneToPcInfo, 32);
    recvKey = crypto::Hkdf(linkKey_, salt, kPcToPhoneInfo, 32);
    return true;
  }

  Bytes sendKey;
  Bytes recvKey;
  std::uint64_t sendCounter = 0;
  std::uint64_t recvCounter = 0;

 private:
  SOCKET socket_ = INVALID_SOCKET;
  bool connected_ = false;
  FrameDecoder decoder_;
  Bytes linkKey_;
  Bytes phoneNonce_;
  Bytes pcNonce_;
};

// The fixtures below are shared with MessagesTest.kt in android/protocol/src/test:
// phone → PC strings are exactly what the Kotlin builders produce, and PC →
// phone strings are exactly what these builders produce.
Event ParseFixture(std::string_view text, const Bytes& binary = {}) {
  const auto root = feathercast::json::Parse(text);
  assert(root);
  const auto event = ParseSessionMessage(*root, binary, 5000);
  assert(event);
  return *event;
}

void TestMessageFixtures() {
  {
    const auto event = ParseFixture(
        R"({"type":"status","battery":76,"charging":true,"name":"Pixel","features":["media","sms"]})");
    assert(event.kind == EventKind::Status && event.battery == 76 && event.charging);
    assert(event.deviceName == "Pixel");
    assert((event.features == std::vector<std::string>{"media", "sms"}));
  }
  {
    const auto event = ParseFixture(
        R"({"type":"notification.posted","key":"k1","app":"com.whatsapp","appName":"WhatsApp","title":"Anna","text":"Hi","time":1000,"actions":[{"i":0,"title":"Reply","reply":true},{"i":1,"title":"Mark as read","reply":false}]})",
        Bytes{1, 2});
    assert(event.kind == EventKind::NotificationPosted);
    const auto& info = event.notification;
    assert(info.key == "k1" && info.appName == "WhatsApp" && info.time == 1000);
    assert(info.actions.size() == 2 && info.actions[0].reply && !info.actions[1].reply);
    assert(info.actions[1].index == 1 && info.actions[1].title == "Mark as read");
    assert(info.iconPng.size() == 2);
    assert(info.alert);  // older phone apps never send the flag
  }
  {
    const auto event = ParseFixture(
        R"({"type":"notification.posted","key":"k2","app":"com.whatsapp","appName":"WhatsApp","title":"Anna","text":"Hi","time":1000,"alert":false})");
    assert(event.kind == EventKind::NotificationPosted);
    assert(event.notification.key == "k2" && !event.notification.alert);
    assert(event.notification.actions.empty());
  }
  {
    const auto event = ParseFixture(
        R"({"type":"photo.full","id":"p1","error":"The photo is no longer on your phone."})");
    assert(event.kind == EventKind::PhotoSaved && event.photo.id == "p1");
    assert(event.text == "The photo is no longer on your phone.");
    const auto sent = ParseFixture(R"({"type":"photo.full","id":"p1","name":"a.jpg"})", Bytes{1});
    assert(sent.kind == EventKind::PhotoSaved && sent.text.empty());
  }
  {
    const auto event = ParseFixture(
        R"({"type":"file.received","id":"ab12","name":"a.txt","ok":false,"error":"Storage full"})");
    assert(event.kind == EventKind::FileDelivered && event.id == "ab12" && !event.ok);
    assert(event.text == "Storage full" && event.photo.name == "a.txt");
  }
  {
    const auto event = ParseFixture(R"({"type":"ring.state","ringing":true})");
    assert(event.kind == EventKind::RingState && event.ok);
  }
  {
    const auto event = ParseFixture(
        R"({"type":"media.state","app":"com.spotify.music","appName":"Spotify","title":"Song","artist":"Band","playing":true,"pos":1500,"dur":200000,"posAt":4000,"vol":7,"volMax":15})",
        Bytes{9});
    const auto& media = event.media;
    assert(event.kind == EventKind::MediaState && media.active && media.playing);
    assert(media.title == "Song" && media.artist == "Band" && media.appName == "Spotify");
    assert(media.position == 1500 && media.duration == 200000 && media.positionAt == 4000);
    assert(media.volume == 7 && media.volumeMax == 15 && media.artJpeg.size() == 1);
    const auto none = ParseFixture(R"({"type":"media.none"})");
    assert(none.kind == EventKind::MediaState && !none.media.active);
  }
  {
    const auto event = ParseFixture(
        R"({"type":"sms.threads","items":[{"thread":"12","address":"+4917012345","name":"Anna","snippet":"See you","time":3000,"unread":true}]})");
    assert(event.kind == EventKind::SmsThreads && event.smsThreads.size() == 1);
    const auto& thread = event.smsThreads[0];
    assert(thread.thread == "12" && thread.address == "+4917012345" && thread.name == "Anna");
    assert(thread.snippet == "See you" && thread.time == 3000 && thread.unread);
  }
  {
    const auto event = ParseFixture(
        R"({"type":"sms.messages","thread":"12","items":[{"id":"7","body":"Hello","time":2000,"out":true}]})");
    assert(event.kind == EventKind::SmsMessages && event.id == "12");
    assert(event.smsMessages.size() == 1 && event.smsMessages[0].outgoing &&
           event.smsMessages[0].body == "Hello");
  }
  {
    const auto event = ParseFixture(
        R"({"type":"sms.received","thread":"12","address":"+4917012345","name":"Anna","body":"Hi","time":6000})");
    assert(event.kind == EventKind::SmsReceived && event.id == "12");
    assert(event.smsThreads.size() == 1 && event.smsThreads[0].snippet == "Hi");
  }
  {
    const auto event = ParseFixture(R"({"type":"sms.sent","ref":"r1","ok":true})");
    assert(event.kind == EventKind::SmsSent && event.id == "r1" && event.ok);
  }
  {
    const auto event = ParseFixture(
        R"({"type":"call.state","state":"ringing","number":"+4917012345","name":"Anna"})");
    assert(event.kind == EventKind::Call && event.call.state == CallState::Ringing);
    assert(event.call.name == "Anna" && event.call.number == "+4917012345");
  }
  {
    const auto event = ParseFixture(
        R"({"type":"files.list","path":"/Download","items":[{"name":"Music","dir":true,"size":0,"time":100},{"name":"a.pdf","dir":false,"size":2048,"time":200}]})");
    assert(event.kind == EventKind::RemoteFileList && event.remotePath == "/Download");
    assert(event.files.size() == 2 && event.files[0].directory && event.files[1].size == 2048);
    const auto denied = ParseFixture(
        R"({"type":"files.list","path":"/","error":"No access","items":[]})");
    assert(denied.text == "No access" && denied.files.empty());
  }
  {
    const auto event =
        ParseFixture(R"({"type":"file.data","path":"/Download/a.pdf","name":"a.pdf"})");
    assert(event.kind == EventKind::RemoteFileSaved && event.remotePath == "/Download/a.pdf");
  }
  {
    const auto root = feathercast::json::Parse(R"({"type":"future.thing"})");
    assert(!ParseSessionMessage(*root, {}, 0));
  }

  // PC → phone.
  assert(message::Ping() == R"({"type":"ping"})");
  assert(message::NotificationAction("k1", 0, "On my way") ==
         R"({"type":"notification.action","key":"k1","i":0,"text":"On my way"})");
  assert(message::NotificationAction("k1", 1, "") ==
         R"({"type":"notification.action","key":"k1","i":1})");
  assert(message::FileSend("ab12", "a.txt") ==
         R"({"type":"file.send","id":"ab12","name":"a.txt"})");
  assert(message::Ring(true) == R"({"type":"ring.start"})");
  assert(message::Ring(false) == R"({"type":"ring.stop"})");
  assert(message::MediaCommand("toggle", -1) == R"({"type":"media.command","cmd":"toggle"})");
  assert(message::MediaCommand("seek", 30000) ==
         R"({"type":"media.command","cmd":"seek","pos":30000})");
  assert(message::MediaVolume(9) == R"({"type":"media.volume","vol":9})");
  assert(message::SmsThreadsRequest() == R"({"type":"sms.threads.request"})");
  assert(message::SmsMessagesRequest("12", 50) ==
         R"({"type":"sms.messages.request","thread":"12","limit":50})");
  assert(message::SmsSend("r1", "+4917012345", "Hi") ==
         R"({"type":"sms.send","ref":"r1","address":"+4917012345","body":"Hi"})");
  assert(message::CallReject() == R"({"type":"call.reject"})");
  assert(message::CallSilence() == R"({"type":"call.silence"})");
  assert(message::FilesListRequest("/Download") ==
         R"({"type":"files.list.request","path":"/Download"})");
  assert(message::FileRequest("/Download/a.pdf") ==
         R"({"type":"file.request","path":"/Download/a.pdf"})");

  assert(RemotePathJoin("/", "Download") == "/Download");
  assert(RemotePathJoin("/Download", "a.pdf") == "/Download/a.pdf");
  assert(RemotePathParent("/Download/Music") == "/Download");
  assert(RemotePathParent("/Download") == "/");
  assert(RemotePathParent("/") == "/");
}

// A peer that refuses a stream answers once; the frames already on the way
// must not produce an answer or an error each.
void TestTransferEndings() {
  {
    transfer::Receipts receipts;
    receipts.Expect("t1");
    receipts.Expect("bad id!");  // never a valid transfer id
    assert(receipts.Pending("t1") && !receipts.Pending("bad id!"));
    assert(receipts.Settle("t1"));
    assert(!receipts.Settle("t1") && !receipts.Pending("t1"));
    assert(!receipts.Settle("unknown"));
    for (int i = 0; i < 100; ++i) receipts.Expect("t" + std::to_string(i));
    assert(!receipts.Pending("t0") && receipts.Pending("t99"));  // bounded, oldest dropped
  }
  {
    transfer::IdList ids;
    ids.Add("a");
    ids.Add("a");
    assert(ids.Contains("a") && ids.Remove("a") && !ids.Remove("a"));
  }
  const auto dir = std::filesystem::temp_directory_path() /
                   ("feathercast-transfer-endings-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::remove_all(dir);
  {
    transfer::Receiver receiver(dir.wstring());
    const auto begin = [&](const std::string& id) {
      return receiver.Begin(*feathercast::json::Parse(
          Json("file.begin").Str("id", id).Str("name", id + ".bin").Str("purpose", "file").Int("size", 4).Build()),
          id + ".bin");
    };
    const auto chunk = [&](const std::string& id, long long offset) {
      return receiver.Chunk(*feathercast::json::Parse(
          Json("file.chunk").Str("id", id).Int("offset", offset).Build()), Bytes{1, 2});
    };
    // The first bad chunk is an error; the rest of that stream is quiet.
    assert(begin("a").error.empty());
    auto result = chunk("a", 2);
    assert(!result.error.empty() && !result.quiet);
    result = chunk("a", 4);
    assert(result.quiet && result.error.empty() && !result.complete);
    result = receiver.Finish("a");
    assert(result.quiet && result.error.empty() && !result.complete);
    // A transfer this side never saw gets one error, then silence.
    result = chunk("ghost", 0);
    assert(!result.error.empty() && !result.quiet);
    assert(chunk("ghost", 2).quiet);
    // Cancelled by the peer, or by this side for everything: quiet afterwards.
    assert(begin("b").error.empty());
    assert(receiver.Cancel("b").size() == 1);
    assert(chunk("b", 0).quiet && receiver.Finish("b").quiet);
    assert(receiver.Cancel("c").empty());
    assert(chunk("c", 0).quiet);
    assert(begin("d").error.empty());
    receiver.RequestCancel();
    receiver.Maintain();
    assert(chunk("d", 0).quiet);
    // A completed transfer answers a repeated end quietly.
    assert(begin("e").error.empty());
    assert(chunk("e", 0).error.empty() && chunk("e", 2).error.empty());
    result = receiver.Finish("e");
    assert(result.complete && std::filesystem::file_size(result.path) == 4);
    assert(receiver.Finish("e").quiet);
    // An id that ended can start again as a new transfer.
    assert(begin("a").error.empty());
    assert(chunk("a", 0).error.empty());
    result = chunk("a", 0);  // wrong offset: reported again, not swallowed
    assert(!result.error.empty() && !result.quiet);
  }
  std::filesystem::remove_all(dir);
}

void TestServiceEndToEnd() {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("feathercast-phone-test-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);

  std::mutex mutex;
  std::condition_variable cv;
  std::vector<Event> events;
  std::vector<ScreenPacket> screenPackets;
  const auto waitFor = [&](EventKind kind) -> std::optional<Event> {
    std::unique_lock lock(mutex);
    const bool found = cv.wait_for(lock, std::chrono::seconds(5), [&] {
      for (const auto& event : events) {
        if (event.kind == kind) return true;
      }
      return false;
    });
    if (!found) return std::nullopt;
    for (auto it = events.begin(); it != events.end(); ++it) {
      if (it->kind == kind) {
        Event event = *it;
        events.erase(it);
        return event;
      }
    }
    return std::nullopt;
  };

  PhoneService service;
  ServiceConfig config;
  config.pcName = "Test PC";
  config.stateFile = (dir / L"phone-link.dat").wstring();
  config.downloadsDir = (dir / L"downloads").wstring();
  config.apkPath = (dir / L"missing.apk").wstring();
  config.port = 0;  // a free port, so a running FeatherCast or another test never collides
  config.onEvent = [&](Event event) {
    std::lock_guard lock(mutex);
    events.push_back(std::move(event));
    cv.notify_all();
  };
  config.onScreenPacket = [&](ScreenPacket packet) {
    std::lock_guard lock(mutex);
    screenPackets.push_back(std::move(packet));
    cv.notify_all();
  };
  std::string error;
  assert(service.Start(config, &error));
  assert(service.Port() != 0);
  assert(!service.CanSendFile());

  const std::string uri = service.CreatePairingUri();
  if (uri.empty()) {
    // An invite needs an address the phone can reach, which an offline PC lacks.
    assert(LocalNetworkAddresses().empty() && service.ApkUrl().empty());
    std::puts("phone service test skipped: no network address");
    service.Stop();
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    return;
  }
  assert(uri.starts_with("feathercast://pair?v=1&n=Test%20PC"));
  const Bytes pcPublic = *Base64UrlDecode(QueryParam(uri, "k"));
  const Bytes token = *Base64UrlDecode(QueryParam(uri, "t"));
  assert(pcPublic.size() == 65 && token.size() == 16);

  auto phoneKey = crypto::EcdhKeyPair::Generate();
  const Bytes pairLabel = ToBytes(kPairProofLabel);
  const std::string deviceId = "0123456789abcdef";
  Bytes linkKey;
  {
    FakePhone phone(service.Port());
    assert(phone.Connected());
    // A wrong proof is rejected.
    phone.SendPlain(Json("pair")
                        .Str("deviceId", deviceId)
                        .Str("name", "Pixel")
                        .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                        .Str("proof", Base64UrlEncode(Bytes(32, 1)))
                        .Build());
    const auto rejected = phone.ReadPlain();
    assert(rejected && JsonString(*rejected, "type") == "error");
  }
  {
    FakePhone phone(service.Port());
    const Bytes proof = crypto::HmacSha256(
        token, Concat({&pairLabel, &phoneKey->PublicKey(), &pcPublic}));
    phone.SendPlain(Json("pair")
                        .Str("deviceId", deviceId)
                        .Str("name", "Pixel")
                        .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                        .Str("proof", Base64UrlEncode(proof))
                        .Build());
    const auto paired = phone.ReadPlain();
    assert(paired && JsonString(*paired, "type") == "paired");
    const auto shared = phoneKey->Agree(pcPublic);
    linkKey = crypto::Hkdf(*shared, token, kLinkKeyInfo, 32);
    const Bytes pairedLabel = ToBytes(kPairedProofLabel);
    assert(*Base64UrlDecode(JsonString(*paired, "proof")) ==
           crypto::HmacSha256(linkKey, Concat({&pairedLabel, &phoneKey->PublicKey()})));
    assert(waitFor(EventKind::Paired));
    assert(service.Devices().size() == 1);

    assert(phone.Authenticate(deviceId, linkKey));
    assert(waitFor(EventKind::Connected));
    assert(service.Connected());

    // A screen channel has its own single-use key and cannot replace or use the
    // ordinary connection. Two simultaneous challenges may consume it only once.
    const auto screenId = service.StartScreen();
    assert(!screenId.empty());
    const auto screenStart = phone.ReadSealed();
    assert(screenStart);
    const auto startRoot = feathercast::json::Parse(screenStart->json);
    assert(startRoot && JsonString(*startRoot, "type") == "screen.start");
    const auto screenKey = *Base64UrlDecode(JsonString(*startRoot, "key"));
    assert(screenKey.size() == 32 && JsonString(*startRoot, "session") == screenId);
    {
      FakePhone wrongKey(service.Port());
      assert(!wrongKey.Authenticate(deviceId, linkKey, screenId));
      FakePhone wrongDevice(service.Port());
      assert(!wrongDevice.Authenticate("unknown-device", screenKey, screenId));
      FakePhone screenPhone(service.Port());
      FakePhone concurrent(service.Port());
      assert(screenPhone.BeginAuthentication(deviceId, screenKey, screenId));
      assert(concurrent.BeginAuthentication(deviceId, screenKey, screenId));
      assert(screenPhone.CompleteAuthentication());
      assert(!concurrent.CompleteAuthentication());
      assert(service.Connected());
      assert(service.SendScreenInput({screenId, 1, "text", 0, 0, 0, "Grüße 🌻"}));
      const auto typed = screenPhone.ReadSealed();
      assert(typed && typed->json.find("Grüße 🌻") != std::string::npos);
      assert(!service.SendScreenInput({"old-session", 1, "home"}));
      screenPhone.SendSealed(Json("screen.video.config").Str("session", screenId)
          .Int("generation", 1).Int("width", 720).Int("height", 1280).Build(), Bytes{0, 0, 0, 1, 0x67});
      {
        std::unique_lock lock(mutex);
        assert(cv.wait_for(lock, std::chrono::seconds(3), [&] {
          return std::any_of(screenPackets.begin(), screenPackets.end(), [](const auto& p) { return p.kind == ScreenPacketKind::VideoConfig; });
        }));
      }
      service.StopScreen();
      const auto stopped = phone.ReadSealed();
      assert(stopped && stopped->json.find("screen.stop") != std::string::npos);
      assert(!screenPhone.ReadSealed());
      FakePhone reused(service.Port());
      assert(!reused.Authenticate(deviceId, screenKey, screenId));
      assert(service.Connected());
    }

    phone.SendSealed(Json("notification.posted")
                         .Str("key", "k1")
                         .Str("appName", "Messages")
                         .Str("title", "Anna")
                         .Str("text", "Hi there")
                         .Int("time", 1000)
                         .Build(),
                     Bytes{0x89, 'P', 'N', 'G'});
    const auto posted = waitFor(EventKind::NotificationPosted);
    assert(posted && posted->notification.title == "Anna" &&
           posted->notification.iconPng.size() == 4);

    phone.SendSealed(Json("clipboard.set").Str("text", "from phone").Build());
    const auto clip = waitFor(EventKind::Clipboard);
    assert(clip && clip->text == "from phone");

    phone.SendSealed(Json("file.send").Str("name", "../evil.txt").Build(), ToBytes("data"));
    const auto saved = waitFor(EventKind::FileSaved);
    assert(saved && std::filesystem::path(saved->path).parent_path() ==
                        std::filesystem::path(config.downloadsDir));
    assert(std::filesystem::file_size(saved->path) == 4);
    assert(std::filesystem::path(saved->path).filename() == L"_evil.txt");
    {
      // Saved like a browser download, with the mark of the web.
      std::ifstream zone(std::filesystem::path(saved->path + L":Zone.Identifier"), std::ios::binary);
      std::string marker(64, '\0');
      zone.read(marker.data(), static_cast<std::streamsize>(marker.size()));
      marker.resize(static_cast<std::size_t>(zone.gcount()));
      assert(marker.find("ZoneId=3") != std::string::npos);
    }

    // A requested photo is matched by id, and its extension follows its bytes.
    assert(service.RequestPhoto("p9"));
    const auto photoRequest = phone.ReadSealed();
    assert(photoRequest && photoRequest->json.find("\"p9\"") != std::string::npos);
    phone.SendSealed(Json("photo.full").Str("id", "p9").Str("name", "p.png").Build(),
                     Bytes{0xFF, 0xD8, 0xFF, 0xE0});
    const auto photo = waitFor(EventKind::PhotoSaved);
    assert(photo && photo->photo.id == "p9" &&
           std::filesystem::path(photo->path).filename() == L"p.jpg");
    // A photo the phone cannot send is answered with a reason, at once.
    assert(service.RequestPhoto("p8"));
    assert(phone.ReadSealed());
    phone.SendSealed(Json("photo.full").Str("id", "p8").Str("error", "The photo is no longer on your phone.").Build());
    {
      std::unique_lock lock(mutex);
      assert(cv.wait_for(lock, std::chrono::seconds(5), [&] {
        return std::any_of(events.begin(), events.end(), [](const Event& event) {
          return event.kind == EventKind::Error && event.photo.id == "p8" &&
                 event.text == "The photo is no longer on your phone.";
        });
      }));
      assert(std::none_of(events.begin(), events.end(), [](const Event& event) {
        return event.kind == EventKind::PhotoSaved;
      }));
      std::erase_if(events, [](const Event& event) { return event.photo.id == "p8"; });
    }

    // A storage answer carries the path the phone resolved; the event reports the
    // path that was requested and the file is named after it, not the phone's name.
    assert(service.RequestFile("Download//./notes.txt"));
    const auto fileRequest = phone.ReadSealed();
    assert(fileRequest && fileRequest->json.find("file.request") != std::string::npos);
    phone.SendSealed(
        Json("file.data").Str("path", "/Download/notes.txt").Str("name", "notes.exe").Build(),
        ToBytes("note"));
    const auto requested = waitFor(EventKind::RemoteFileSaved);
    assert(requested && requested->remotePath == "Download//./notes.txt" &&
           std::filesystem::path(requested->path).filename() == L"notes.txt");

    assert(service.SendClipboard("from pc"));
    const auto received = phone.ReadSealed();
    assert(received);
    const auto root = feathercast::json::Parse(received->json);
    assert(root && JsonString(*root, "type") == "clipboard.set" &&
           JsonString(*root, "text") == "from pc");

    // PC → phone file transfer and delivery receipt.
    const auto outgoing = dir / L"to-phone.txt";
    std::ofstream(outgoing, std::ios::binary) << "hello phone";
    assert(service.CanSendFile());
    const std::string transferId = service.SendFile(outgoing.wstring());
    assert(!transferId.empty());
    const auto fileMessage = phone.ReadSealed();
    assert(fileMessage && fileMessage->binary == ToBytes("hello phone"));
    // The finished worker hands its slot back before announcing it.
    assert(waitFor(EventKind::SendSlotFree));
    assert(service.CanSendFile());
    const auto fileRoot = feathercast::json::Parse(fileMessage->json);
    assert(fileRoot && JsonString(*fileRoot, "type") == "file.send" &&
           JsonString(*fileRoot, "id") == transferId &&
           JsonString(*fileRoot, "name") == "to-phone.txt");
    phone.SendSealed(Json("file.received").Str("id", transferId).Bool("ok", true).Build());
    const auto delivered = waitFor(EventKind::FileDelivered);
    assert(delivered && delivered->ok && delivered->id == transferId);
    // Only the first receipt counts: a phone refusing a stream answers every
    // chunk on the way, and unknown ids are not reported either.
    phone.SendSealed(Json("file.received").Str("id", transferId).Bool("ok", false).Str("error", "again").Build());
    phone.SendSealed(Json("file.received").Str("id", "never-sent").Bool("ok", true).Build());
    phone.SendSealed(Json("clipboard.set").Str("text", "after receipts").Build());
    const auto afterReceipts = waitFor(EventKind::Clipboard);  // frames are handled in order
    assert(afterReceipts && afterReceipts->text == "after receipts");
    {
      std::lock_guard lock(mutex);
      assert(std::none_of(events.begin(), events.end(), [](const Event& event) {
        return event.kind == EventKind::FileDelivered;
      }));
    }

    // Header/body gather writes preserve consecutive empty and large legacy
    // transfers, including binary NULs and multiple TCP receive fragments.
    const auto emptyFile = dir / L"empty.txt";
    std::ofstream(emptyFile, std::ios::binary).close();
    const auto largeFile = dir / L"large.bin";
    Bytes largeBytes(1024 * 1024);
    for (std::size_t i = 0; i < largeBytes.size(); ++i) {
      largeBytes[i] = static_cast<std::uint8_t>(i);
    }
    {
      std::ofstream output(largeFile, std::ios::binary);
      output.write(reinterpret_cast<const char*>(largeBytes.data()),
                   static_cast<std::streamsize>(largeBytes.size()));
      assert(output);
    }
    const auto emptyId = service.SendFile(emptyFile.wstring());
    assert(!emptyId.empty());
    const auto emptyMessage = phone.ReadSealed();
    assert(emptyMessage && emptyMessage->binary.empty() &&
           emptyMessage->json.find(emptyId) != std::string::npos);
    const auto largeId = service.SendFile(largeFile.wstring());
    assert(!largeId.empty());
    const auto largeMessage = phone.ReadSealed();
    assert(largeMessage && largeMessage->binary == largeBytes &&
           largeMessage->json.find(largeId) != std::string::npos);
    // Cancelling a pending screen request wakes the deadline wait and lets a
    // new request through immediately, without an active screen connection.
    const auto pendingId = service.StartScreen();
    assert(!pendingId.empty());
    assert(phone.ReadSealed());
    service.StopScreen();
    const auto pendingStop = phone.ReadSealed();
    assert(pendingStop && pendingStop->json.find(pendingId) != std::string::npos);
    const auto nextId = service.StartScreen();
    assert(!nextId.empty() && nextId != pendingId);
    const auto nextStart = phone.ReadSealed();
    assert(nextStart && nextStart->json.find(nextId) != std::string::npos);
    service.StopScreen();
    assert(phone.ReadSealed());
    // After going idle, screenSendThread_ exits and respawns cleanly on the next start.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto respawnId = service.StartScreen();
    assert(!respawnId.empty() && respawnId != nextId);
    const auto respawnStart = phone.ReadSealed();
    assert(respawnStart && respawnStart->json.find(respawnId) != std::string::npos);
    service.StopScreen();
    assert(phone.ReadSealed());

    // New peers negotiate streaming without changing the authenticated framing.
    phone.SendSealed(Json("status").Raw("features", "[\"file.stream.v1\"]").Build());
    assert(waitFor(EventKind::Status));
    const auto streamedId = service.SendFile(outgoing.wstring());
    assert(!streamedId.empty());
    const auto beginStream = phone.ReadSealed();
    assert(beginStream);
    const auto beginRoot = feathercast::json::Parse(beginStream->json);
    assert(beginRoot && JsonString(*beginRoot, "type") == "file.begin" && JsonInt(*beginRoot, "size") == 11);
    const auto streamChunk = phone.ReadSealed();
    assert(streamChunk && streamChunk->binary == ToBytes("hello phone"));
    const auto chunkRoot = feathercast::json::Parse(streamChunk->json);
    assert(chunkRoot && JsonString(*chunkRoot, "type") == "file.chunk" && JsonInt(*chunkRoot, "offset", -1) == 0);
    const auto endStream = phone.ReadSealed();
    assert(endStream);
    const auto endRoot = feathercast::json::Parse(endStream->json);
    assert(endRoot && JsonString(*endRoot, "type") == "file.end");
    phone.SendSealed(Json("file.received").Str("id", streamedId).Bool("ok", true).Build());
    const auto streamedReceipt = waitFor(EventKind::FileDelivered);
    assert(streamedReceipt && streamedReceipt->ok && streamedReceipt->id == streamedId);

    phone.SendSealed(Json("file.begin").Str("id", "incoming-stream").Str("name", "stream.txt")
        .Str("purpose", "file").Int("size", 4).Build());
    phone.SendSealed(Json("file.chunk").Str("id", "incoming-stream").Int("offset", 0).Build(), ToBytes("data"));
    phone.SendSealed(Json("file.end").Str("id", "incoming-stream").Build());
    const auto incomingStream = waitFor(EventKind::FileSaved);
    assert(incomingStream && std::filesystem::file_size(incomingStream->path) == 4);
    {
      // Streamed downloads also carry the mark of the web before reaching Downloads.
      std::ifstream zone(std::filesystem::path(incomingStream->path + L":Zone.Identifier"), std::ios::binary);
      std::string marker(64, '\0');
      zone.read(marker.data(), static_cast<std::streamsize>(marker.size()));
      marker.resize(static_cast<std::size_t>(zone.gcount()));
      assert(marker.find("ZoneId=3") != std::string::npos);
    }
    const auto incomingAck = phone.ReadSealed();
    assert(incomingAck);
    const auto ackRoot = feathercast::json::Parse(incomingAck->json);
    assert(ackRoot && JsonString(*ackRoot, "type") == "file.received" && JsonBool(*ackRoot, "ok"));

    // Streamed answers are named like the single-frame ones: a storage file
    // after the requested path, a photo with the extension its bytes call for.
    const auto stream = [&](const std::string& id, const std::string& name, const std::string& purpose,
                            const std::string& ref, const Bytes& bytes) {
      phone.SendSealed(Json("file.begin").Str("id", id).Str("name", name).Str("purpose", purpose)
          .Str("ref", ref).Int("size", static_cast<long long>(bytes.size())).Build());
      phone.SendSealed(Json("file.chunk").Str("id", id).Int("offset", 0).Build(), bytes);
      phone.SendSealed(Json("file.end").Str("id", id).Build());
      const auto ack = phone.ReadSealed();
      assert(ack && ack->json.find("file.received") != std::string::npos);
    };
    stream("stream-storage", "streamed.exe", "storage", "/Download/streamed.txt", ToBytes("note"));
    const auto streamedStorage = waitFor(EventKind::RemoteFileSaved);
    assert(streamedStorage && streamedStorage->remotePath == "/Download/streamed.txt" &&
           std::filesystem::path(streamedStorage->path).filename() == L"streamed.txt");
    stream("stream-photo", "x.exe", "photo", "p10", Bytes{0xFF, 0xD8, 0xFF, 0xE0});
    const auto streamedPhoto = waitFor(EventKind::PhotoSaved);
    assert(streamedPhoto && streamedPhoto->photo.id == "p10" &&
           std::filesystem::path(streamedPhoto->path).filename() == L"x.jpg");

    // Files requested from phone storage are saved to Downloads.
    phone.SendSealed(
        Json("file.data").Str("path", "/Download/report.pdf").Str("name", "report.pdf").Build(),
        ToBytes("pdf!"));
    const auto remote = waitFor(EventKind::RemoteFileSaved);
    assert(remote && remote->remotePath == "/Download/report.pdf" &&
           std::filesystem::file_size(remote->path) == 4);
    phone.SendSealed(
        Json("file.data").Str("path", "/x").Str("name", "x").Str("error", "Too large").Build());
    const auto remoteError = waitFor(EventKind::Error);
    assert(remoteError && remoteError->text == "Too large");

    phone.SendSealed(Json("ping").Build());
    const auto pong = phone.ReadSealed();
    assert(pong && pong->json.find("pong") != std::string::npos);

    // Never answered: ends with an error for that photo when the phone leaves.
    assert(service.RequestPhoto("lost"));
  }
  assert(waitFor(EventKind::Disconnected));
  const auto lost = waitFor(EventKind::Error);
  assert(lost && lost->photo.id == "lost" && !lost->text.empty());

  // The pairing token is single use.
  {
    FakePhone phone(service.Port());
    const Bytes proof = crypto::HmacSha256(
        token, Concat({&pairLabel, &phoneKey->PublicKey(), &pcPublic}));
    phone.SendPlain(Json("pair")
                        .Str("deviceId", "other")
                        .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                        .Str("proof", Base64UrlEncode(proof))
                        .Build());
    const auto rejected = phone.ReadPlain();
    assert(rejected && JsonString(*rejected, "code") == "expired");
  }
  // Unknown devices are refused.
  {
    FakePhone phone(service.Port());
    assert(!phone.Authenticate("unknown-device", linkKey));
  }

  // Racing valid requests must consume an invite exactly once. They come from
  // different addresses, so the per-address handshake limit admits all of them.
  {
    const auto racingUri = service.CreatePairingUri();
    const auto racingToken = *Base64UrlDecode(QueryParam(racingUri, "t"));
    const auto proof = crypto::HmacSha256(
        racingToken, Concat({&pairLabel, &phoneKey->PublicKey(), &pcPublic}));
    std::barrier ready(8);
    std::atomic<int> pairedCount = 0;
    std::vector<std::jthread> clients;
    for (int i = 0; i < 8; ++i) {
      clients.emplace_back([&, i] {
        FakePhone phone(service.Port(), ("127.0.0." + std::to_string(i + 1)).c_str());
        ready.arrive_and_wait();
        phone.SendPlain(Json("pair")
                            .Str("deviceId", "racing-" + std::to_string(i))
                            .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                            .Str("proof", Base64UrlEncode(proof)).Build());
        const auto reply = phone.ReadPlain();
        if (reply && JsonString(*reply, "type") == "paired") ++pairedCount;
      });
    }
    clients.clear();
    assert(pairedCount == 1);
    for (const auto& device : service.Devices()) {
      if (device.id.starts_with("racing-")) service.Forget(device.id);
    }
    assert(service.Devices().size() == 1);
  }

  // Identity and devices survive a restart.
  service.Stop();
  PhoneService restarted;
  assert(restarted.Start(config, &error));
  assert(restarted.Devices().size() == 1);
  {
    FakePhone phone(restarted.Port());
    assert(phone.Authenticate(deviceId, linkKey));
  }
  // Unpairing also revokes a challenge that was already issued.
  {
    FakePhone pending(restarted.Port());
    assert(pending.BeginAuthentication(deviceId, linkKey));
    restarted.Forget(deviceId);
    assert(!pending.CompleteAuthentication());
  }
  assert(restarted.Devices().empty());
  restarted.Stop();

  // Stop must join idle connection workers, and an invite cannot survive it.
  assert(restarted.Start(config, &error));
  const auto stoppedUri = restarted.CreatePairingUri();
  {
    FakePhone idle(restarted.Port());
    const auto before = std::chrono::steady_clock::now();
    restarted.Stop();
    assert(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
  }
  assert(restarted.Start(config, &error));
  {
    FakePhone phone(restarted.Port());
    const auto stoppedToken = *Base64UrlDecode(QueryParam(stoppedUri, "t"));
    const auto proof = crypto::HmacSha256(
        stoppedToken, Concat({&pairLabel, &phoneKey->PublicKey(), &pcPublic}));
    phone.SendPlain(Json("pair").Str("deviceId", "old-invite")
                        .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                        .Str("proof", Base64UrlEncode(proof)).Build());
    const auto reply = phone.ReadPlain();
    assert(reply && JsonString(*reply, "code") == "expired");
  }
  restarted.Stop();

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

}  // namespace

void TestScreenPackets() {
  const auto config = ParseScreenPacket({R"({"type":"screen.video.config","session":"s1","generation":2,"width":720,"height":1280})", Bytes{0, 0, 1, 0x67}});
  assert(config && config->generation == 2 && config->width == 720);
  assert(!ParseScreenPacket({R"({"type":"screen.video.config","session":"s1","generation":2,"width":9000,"height":1280})", Bytes{1}}));
  assert(!ParseScreenPacket({R"({"type":"screen.video","session":"s1","generation":0})", Bytes{1}}));
  assert(!ParseScreenPacket({R"({"type":"screen.audio","session":"s1","generation":1})", Bytes(kMaxScreenPacketBytes + 1)}));
  for (const auto invalid : {"1e30", "1.5", "-1"}) {
    assert(!ParseScreenPacket({std::string(R"({"type":"screen.video","session":"s1","generation":)") + invalid + "}", Bytes{1}}));
  }
  const ScreenInput typed{"s1", 2, "text", 0, 0, 0, "Grüße 🌻"};
  assert(ValidScreenInput(typed));
  assert(ScreenInputJson(typed) == R"({"type":"screen.input","session":"s1","generation":2,"action":"text","x":0,"y":0,"value":0,"text":"Grüße 🌻"})");
  assert(!ValidScreenInput({"s1", 0, "home"}));
  assert(!ValidScreenInput({"s1", 1, "down", -1, 20}));
  const auto fit = FitScreenRect({0, 0, 1000, 1000}, 500, 1000);
  assert(fit.left == 250 && fit.right == 750);
  assert(!ScreenCoordinates(fit, 249, 500));
  assert(!ScreenCoordinates(fit, 750, 500));
  const auto center = ScreenCoordinates(fit, 500, 500);
  assert(center && center->first == 500000 && center->second == 500000);
  const auto rotated = FitScreenRect({0, 0, 1000, 1000}, 1000, 500);
  assert(rotated.top == 250 && rotated.bottom == 750);
  ScreenPacketBuffer buffer;
  assert(buffer.Push(*config));
  ScreenPacket frame;
  frame.kind = ScreenPacketKind::Video; frame.sessionId = "s1"; frame.generation = 2; frame.data = Bytes{1};
  assert(!buffer.Push(frame));  // cannot start on a delta frame
  frame.keyframe = true; assert(buffer.Push(frame)); frame.keyframe = false;
  for (int i = 1; i < 6; ++i) { frame.ptsUs = i * 30'000; assert(buffer.Push(frame)); }
  frame.ptsUs = 250'000; assert(!buffer.Push(frame));
  assert(buffer.Size() == 1);  // only the codec config survives
  frame.keyframe = true; assert(buffer.Push(frame));
}

// Names chosen by the phone can never leave Downloads, hit a device name, hide
// their extension, or give a photo an executable type.
void TestSavedFileNames() {
  assert(SanitizeFileName("../evil.txt") == "_evil.txt");
  assert(SanitizeFileName("..\\evil.txt") == "_evil.txt");
  assert(SanitizeFileName("a:b*c?.txt") == "a_b_c_.txt");
  assert(SanitizeFileName("CON.txt") == "_CON.txt");
  assert(SanitizeFileName("lpt1") == "_lpt1");
  assert(SanitizeFileName("COM10.txt") == "COM10.txt");
  assert(SanitizeFileName("report. . ") == "report");
  assert(SanitizeFileName("photo\xE2\x80\xAEgpj.exe") == "photo_gpj.exe");  // U+202E
  assert(SanitizeFileName("bad\xFF\xC0.txt") == "bad__.txt");
  assert(SanitizeFileName("") == "phone-file");
  assert(SanitizeFileName(" . ", "fallback") == "fallback");
  const auto shortened = SanitizeFileName(std::string(200, 'a') + ".pdf");
  assert(shortened.size() <= kMaxSavedNameBytes && shortened.ends_with(".pdf"));
  std::string umlauts;
  for (int i = 0; i < 100; ++i) umlauts += "\xC3\xBC";
  const auto cut = SanitizeFileName(umlauts);
  assert(cut.size() <= kMaxSavedNameBytes && cut.size() % 2 == 0);  // no split character

  assert(RemoteFileName("/Download/a.pdf/") == "a.pdf");
  assert(RemoteFileName("/Download/..") == "phone-file");
  assert(RemoteFileName("/") == "phone-file");

  const Bytes jpeg{0xFF, 0xD8, 0xFF, 0xE0};
  const Bytes png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  const Bytes executable{'M', 'Z', 0x90, 0};
  assert(DetectImageExtension(jpeg) == ".jpg" && DetectImageExtension(png) == ".png");
  assert(DetectImageExtension(executable).empty());
  assert(PhotoFileName("x.png", jpeg) == "x.jpg");
  assert(PhotoFileName("IMG_1.JPEG", jpeg) == "IMG_1.JPEG");
  assert(PhotoFileName("invoice.pdf.exe", png) == "invoice.pdf.png");
  assert(PhotoFileName("run.exe", executable) == "run.bin");
  assert(PhotoFileName("", jpeg) == "phone-photo.jpg");
}

void TestLimits() {
  const auto root = feathercast::json::Parse(
      R"({"half":1.5,"huge":1e30,"big":3000000000,"neg":-7,"text":"5"})");
  assert(root);
  assert(JsonInt(*root, "half", 9) == 9 && JsonInt(*root, "huge", 9) == 9);
  assert(JsonInt(*root, "big") == 3000000000LL && JsonInt(*root, "neg") == -7);
  assert(JsonInt(*root, "text", 4) == 4 && JsonInt(*root, "missing", 4) == 4);
  assert(JsonInt32(*root, "big", -1) == -1 && JsonInt32(*root, "neg") == -7);

  // Pasted text: 16 KB of UTF-8, and its escaped frame must fit the phone's 32 KB.
  const std::string plain(kMaxScreenTextBytes, 'a');
  assert(ValidScreenInput({"s1", 1, "text", 0, 0, 0, plain}));
  assert(!ValidScreenInput({"s1", 1, "text", 0, 0, 0, plain + "a"}));
  const std::string controls(kMaxScreenTextBytes, '\x01');  // each becomes \u0001
  assert(!ValidScreenInput({"s1", 1, "text", 0, 0, 0, controls}));

  KeyframeThrottle throttle;
  assert(throttle.Allow(0) && !throttle.Allow(100) && !throttle.Allow(499));
  assert(throttle.Allow(500) && !throttle.Allow(900));
  throttle.Reset();
  assert(throttle.Allow(901));
}

void TestIdleServiceShutdown() {
  const auto dir = std::filesystem::temp_directory_path() /
      ("feathercast-phone-idle-test-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);
  PhoneService service;
  ServiceConfig config;
  config.pcName = "Idle Test PC";
  config.stateFile = (dir / L"state.dat").wstring();
  config.downloadsDir = (dir / L"downloads").wstring();
  config.port = 0;
  for (int i = 0; i < 3; ++i) {
    std::string error;
    assert(service.Start(config, &error));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto begin = std::chrono::steady_clock::now();
    service.Stop();
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - begin).count();
    assert(!service.Running());
    std::printf("Idle phone service stop: %.2f ms\n", elapsed);
    assert(elapsed < 1000 * feathercast::test::TimingBudgetScale());
  }
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}

// A transfer cut short when FeatherCast ended leaves its hidden temporary file
// in Downloads; the next start removes it, but never a file of the running
// process or anything that is not such a temporary file.
void TestAbandonedPartialFiles() {
  const auto dir = std::filesystem::temp_directory_path() /
      ("feathercast-phone-partials-test-" + std::to_string(GetCurrentProcessId()));
  const auto downloads = dir / L"downloads";
  std::filesystem::create_directories(downloads);
  const auto create = [&](const std::wstring& name, bool hidden) {
    const auto path = downloads / name;
    std::ofstream(path, std::ios::binary) << "partial";
    if (hidden) SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_HIDDEN);
    return path;
  };
  const auto own = std::to_wstring(GetCurrentProcessId());
  const auto abandoned = create(L".feathercast-abc-1.part", true);
  const auto dashedId = create(L".feathercast-a-b-77.part", true);
  const auto current = create(L".feathercast-abc-" + own + L".part", true);
  const auto visible = create(L".feathercast-def-1.part", false);
  const auto noId = create(L".feathercast--1.part", true);
  const auto noPid = create(L".feathercast-abc-x1.part", true);
  const auto userFile = create(L"keep.part", true);

  PhoneService service;
  ServiceConfig config;
  config.pcName = "Partials Test PC";
  config.stateFile = (dir / L"state.dat").wstring();
  config.downloadsDir = downloads.wstring();
  config.port = 0;
  std::string error;
  assert(service.Start(config, &error));
  service.Stop();
  assert(!std::filesystem::exists(abandoned) && !std::filesystem::exists(dashedId));
  assert(std::filesystem::exists(current) && std::filesystem::exists(visible) &&
         std::filesystem::exists(noId) && std::filesystem::exists(noPid) &&
         std::filesystem::exists(userFile));
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}

// One address may hold only a few unauthenticated connections, so a single
// device on the network cannot lock the phone out; other addresses still get in.
void TestPendingConnectionLimits() {
  const auto dir = std::filesystem::temp_directory_path() /
      ("feathercast-phone-limits-test-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);
  PhoneService service;
  ServiceConfig config;
  config.pcName = "Limits Test PC";
  config.stateFile = (dir / L"state.dat").wstring();
  config.downloadsDir = (dir / L"downloads").wstring();
  config.port = 0;
  std::string error;
  assert(service.Start(config, &error));

  // A served connection answers an unknown phone; a refused one just closes.
  const auto served = [](FakePhone& phone) {
    phone.SendPlain(Json("hello").Str("deviceId", "nobody")
                        .Str("nonce", Base64UrlEncode(crypto::RandomBytes(16))).Build());
    const auto reply = phone.ReadPlain();
    return reply && JsonString(*reply, "code") == "unpaired";
  };
  std::vector<std::unique_ptr<FakePhone>> idle;
  for (int i = 0; i < 3; ++i) {
    idle.push_back(std::make_unique<FakePhone>(service.Port()));
    assert(idle.back()->Connected());
  }
  {
    FakePhone refused(service.Port());
    const auto begin = std::chrono::steady_clock::now();
    assert(!served(refused));
    assert(std::chrono::steady_clock::now() - begin < std::chrono::seconds(3));
  }
  {
    FakePhone other(service.Port(), "127.0.0.2");
    assert(other.Connected() && served(other));
  }
  // The slot comes back when its connection ends.
  idle.erase(idle.begin());
  bool again = false;
  for (int attempt = 0; attempt < 50 && !again; ++attempt) {
    FakePhone retry(service.Port());
    again = served(retry);
    if (!again) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  assert(again);
  idle.clear();
  service.Stop();
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}

// Re-entering SendFile() synchronously from SendSlotFree must never deadlock
// on mutex_ or self-join the finishing worker thread.
void TestSendSlotFreeReentrancy() {
  const auto dir = std::filesystem::temp_directory_path() /
      ("feathercast-phone-reenter-test-" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);
  const auto firstFile = dir / L"first.txt";
  const auto secondFile = dir / L"second.txt";
  std::ofstream(firstFile, std::ios::binary) << "first";
  std::ofstream(secondFile, std::ios::binary) << "second";

  std::mutex mutex;
  std::condition_variable cv;
  int slotFreeCount = 0;
  std::string secondId;
  bool connected = false;

  PhoneService service;
  ServiceConfig config;
  config.pcName = "Reenter Test PC";
  config.stateFile = (dir / L"state.dat").wstring();
  config.downloadsDir = (dir / L"downloads").wstring();
  config.port = 0;
  config.onEvent = [&](Event event) {
    if (event.kind == EventKind::Connected) {
      {
        std::lock_guard lock(mutex);
        connected = true;
      }
      cv.notify_all();
      return;
    }
    if (event.kind == EventKind::SendSlotFree) {
      bool shouldChain = false;
      {
        std::lock_guard lock(mutex);
        ++slotFreeCount;
        shouldChain = (slotFreeCount == 1);
      }
      if (shouldChain) {
        assert(service.CanSendFile());
        const std::string chained = service.SendFile(secondFile.wstring());
        assert(!chained.empty());
        std::lock_guard lock(mutex);
        secondId = chained;
      }
      cv.notify_all();
    }
  };
  std::string error;
  assert(service.Start(config, &error));

  const std::string uri = service.CreatePairingUri();
  const Bytes pcPublic = *Base64UrlDecode(QueryParam(uri, "k"));
  const Bytes token = *Base64UrlDecode(QueryParam(uri, "t"));
  auto phoneKey = crypto::EcdhKeyPair::Generate();
  assert(phoneKey);
  const Bytes pairLabel = ToBytes(kPairProofLabel);
  const Bytes proof = crypto::HmacSha256(
      token, Concat({&pairLabel, &phoneKey->PublicKey(), &pcPublic}));
  const std::string deviceId = "reenter-phone";
  Bytes linkKey;
  {
    FakePhone phone(service.Port());
    phone.SendPlain(Json("pair")
                        .Str("deviceId", deviceId)
                        .Str("name", "Reenter Phone")
                        .Str("pub", Base64UrlEncode(phoneKey->PublicKey()))
                        .Str("proof", Base64UrlEncode(proof))
                        .Build());
    const auto reply = phone.ReadPlain();
    assert(reply && JsonString(*reply, "type") == "paired");
    const auto shared = phoneKey->Agree(pcPublic);
    assert(shared);
    linkKey = crypto::Hkdf(*shared, token, kLinkKeyInfo, 32);
  }
  {
    FakePhone phone(service.Port());
    assert(phone.Authenticate(deviceId, linkKey));
    {
      std::unique_lock lock(mutex);
      assert(cv.wait_for(lock, std::chrono::seconds(5), [&] { return connected; }));
    }
    const std::string firstId = service.SendFile(firstFile.wstring());
    assert(!firstId.empty());
    const auto msg1 = phone.ReadSealed();
    assert(msg1 && msg1->binary == ToBytes("first") &&
           msg1->json.find(firstId) != std::string::npos);
    const auto msg2 = phone.ReadSealed();
    assert(msg2 && msg2->binary == ToBytes("second"));
    std::unique_lock lock(mutex);
    assert(cv.wait_for(lock, std::chrono::seconds(5), [&] { return slotFreeCount >= 2; }));
    assert(!secondId.empty() && msg2->json.find(secondId) != std::string::npos);
  }
  service.Stop();
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}

int main() {
  // This test account may have no user DPAPI master key.
  feathercast::dpapi::AllowMachineScopeFallbackForTests();
  TestEncodings();
  TestFraming();
  TestCrypto();
  TestMessageFixtures();
  TestTransferEndings();
  TestScreenPackets();
  TestSavedFileNames();
  TestLimits();
  TestIdleServiceShutdown();
  TestAbandonedPartialFiles();
  TestPendingConnectionLimits();
  TestSendSlotFreeReentrancy();
  TestServiceEndToEnd();
  std::puts("phone protocol tests passed");
  return 0;
}
