#pragma once

// The connection under online co-op (coop.h): message framing, the handshake's hashing, sockets.
// Internal to src/coop.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace coreoflight::coop {

constexpr uint32_t kMagic = 0x4F434B53;  // "SKCO"
constexpr uint16_t kProtocolVersion = 1;

// Every message: u32 length of what follows (type + payload), u8 type, payload. Little-endian.
enum Msg : uint8_t {
  kHello = 1,      // guest: u32 magic, u16 version
  kChallenge = 2,  // host: 32 random bytes
  kProof = 3,      // guest: SHA-256(challenge || key), 32 bytes
  kWelcome = 4,    // host: u16 width, u16 height, u32 audio rate, u8 channels
  kDenied = 5,     // host: why, text
  kVideo = 10,     // host: u32 frame number, u8 key frame, H.264 (Annex B)
  kAudio = 11,     // host: 16-bit PCM, interleaved
  kRumble = 12,    // host: u16 left, u16 right
  kPad = 20,       // guest: XINPUT_GAMEPAD (u16 buttons, u8 lt, u8 rt, i16 lx, ly, rx, ry)
  kKeyFrame = 21,  // guest: send a key frame (a picture went missing)
  kPing = 30,      // either: u64 sender's clock; answered with kPong, same payload
  kPong = 31,
};

// Before the handshake nothing bigger than this is read; after it, this much.
constexpr uint32_t kMaxHandshakeMessage = 64;
constexpr uint32_t kMaxMessage = 4u << 20;

inline void Put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(uint8_t(x));
  v.push_back(uint8_t(x >> 8));
}
inline void Put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
inline void Put64(std::vector<uint8_t>& v, uint64_t x) {
  for (int i = 0; i < 8; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
inline uint16_t Get16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t Get32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint64_t Get64(const uint8_t* p) { return uint64_t(Get32(p)) | (uint64_t(Get32(p + 4)) << 32); }

// SHA-256 of `data` (Windows' CNG); all zero where there is none.
std::vector<uint8_t> Sha256(const std::vector<uint8_t>& data);
// `n` bytes from the system's random source.
std::vector<uint8_t> RandomBytes(size_t n);
// Constant time, for the proof.
bool SameBytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b);
// What the guest proves: SHA-256(challenge || key).
std::vector<uint8_t> Proof(const std::vector<uint8_t>& challenge, const std::string& key);
// Milliseconds on a steady clock.
uint64_t NowMs();

#ifdef _WIN32
bool StartSockets();  // WSAStartup once

// One TCP connection. Reading from one thread, sending from any (sends are whole messages).
class Connection {
 public:
  explicit Connection(SOCKET s);
  ~Connection();
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  // The next message, blocking; false when the connection ended or sent something too big.
  bool Read(uint8_t& type, std::vector<uint8_t>& payload, uint32_t max_size);
  // The whole message or nothing more ever (false: the connection is gone).
  bool Send(uint8_t type, const void* data, size_t size);
  bool Send(uint8_t type, const std::vector<uint8_t>& payload) { return Send(type, payload.data(), payload.size()); }
  // Ends it: a blocked Read returns.
  void Close();
  bool closed() const { return closed_; }
  // A receive timeout for the handshake (0 = none).
  void SetReadTimeout(int ms);
  std::string peer() const { return peer_; }
  // Bytes sent so far.
  uint64_t sent() const { return sent_; }

 private:
  bool ReadAll(void* to, size_t n);
  SOCKET s_;
  std::mutex send_mutex_;
  std::atomic<bool> closed_{false};
  std::atomic<uint64_t> sent_{0};
  std::string peer_;
};
#endif

}  // namespace coreoflight::coop
