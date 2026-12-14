// The connection under online co-op (coop_net.h), and coop.h's MakeKey and LocalAddresses.

#include "coop/coop_net.h"
#include "coop/coop.h"

#include <chrono>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#endif

namespace coreoflight::coop {

uint64_t NowMs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

bool SameBytes(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
  if (a.size() != b.size()) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < a.size(); ++i) diff |= uint8_t(a[i] ^ b[i]);
  return diff == 0;
}

std::vector<uint8_t> Proof(const std::vector<uint8_t>& challenge, const std::string& key) {
  std::vector<uint8_t> data(challenge);
  data.insert(data.end(), key.begin(), key.end());
  return Sha256(data);
}

std::string MakeKey() {
  static constexpr char kLetters[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";  // 31: no 0/O, 1/I/L
  std::string key;
  for (uint8_t b : RandomBytes(16)) {
    if (b >= 248) continue;  // 248 = 8 * 31: no letter more likely than another
    key += kLetters[b % 31];
    if (key.size() == 8) break;
  }
  while (key.size() < 8) key += kLetters[RandomBytes(1)[0] % 31];
  return key;
}

#ifdef _WIN32

std::vector<uint8_t> Sha256(const std::vector<uint8_t>& data) {
  std::vector<uint8_t> out(32, 0);
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return out;
  BCRYPT_HASH_HANDLE hash = nullptr;
  if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
    BCryptHashData(hash, const_cast<PUCHAR>(data.data()), ULONG(data.size()), 0);
    BCryptFinishHash(hash, out.data(), ULONG(out.size()), 0);
    BCryptDestroyHash(hash);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return out;
}

std::vector<uint8_t> RandomBytes(size_t n) {
  std::vector<uint8_t> out(n, 0);
  BCryptGenRandom(nullptr, out.data(), ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  return out;
}

bool StartSockets() {
  static const bool ok = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return ok;
}

namespace {
std::string AddressText(const sockaddr* a) {
  char text[INET6_ADDRSTRLEN] = {};
  if (a->sa_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a)->sin_addr, text, sizeof(text));
    return text;
  }
  if (a->sa_family == AF_INET6) {
    const auto* a6 = reinterpret_cast<const sockaddr_in6*>(a);
    // An IPv4 guest on the host's dual-stack socket arrives as ::ffff:a.b.c.d.
    if (IN6_IS_ADDR_V4MAPPED(&a6->sin6_addr)) {
      in_addr v4;
      std::memcpy(&v4, &a6->sin6_addr.s6_addr[12], 4);
      inet_ntop(AF_INET, &v4, text, sizeof(text));
      return text;
    }
    inet_ntop(AF_INET6, &a6->sin6_addr, text, sizeof(text));
    return text;
  }
  return "?";
}
}  // namespace

Connection::Connection(SOCKET s) : s_(s) {
  BOOL on = TRUE;
  setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
  int buffer = 1 << 20;
  setsockopt(s_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
  // The send buffer small: a slow connection backs up in the host's own queue, where old
  // pictures can be dropped, not in Windows' where they can't.
  buffer = 256 << 10;
  setsockopt(s_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
  sockaddr_storage addr{};
  int len = sizeof(addr);
  if (getpeername(s_, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
    peer_ = AddressText(reinterpret_cast<sockaddr*>(&addr));
  }
}

Connection::~Connection() {
  Close();
  closesocket(s_);
}

void Connection::Close() {
  if (!closed_.exchange(true)) shutdown(s_, SD_BOTH);
}

void Connection::SetReadTimeout(int ms) {
  DWORD t = DWORD(ms);
  setsockopt(s_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}

bool Connection::ReadAll(void* to, size_t n) {
  char* p = static_cast<char*>(to);
  while (n > 0) {
    const int got = recv(s_, p, int(n > (1 << 20) ? (1 << 20) : n), 0);
    if (got <= 0) return false;
    p += got;
    n -= size_t(got);
  }
  return true;
}

bool Connection::Read(uint8_t& type, std::vector<uint8_t>& payload, uint32_t max_size) {
  if (closed_) return false;
  uint8_t head[5];
  if (!ReadAll(head, sizeof(head))) return false;
  const uint32_t length = Get32(head);
  if (length < 1 || length > max_size) return false;  // nothing past this is read
  type = head[4];
  payload.resize(length - 1);
  return payload.empty() || ReadAll(payload.data(), payload.size());
}

bool Connection::Send(uint8_t type, const void* data, size_t size) {
  if (closed_ || size + 1 > kMaxMessage) return false;
  uint8_t head[5];
  const uint32_t length = uint32_t(size + 1);
  for (int i = 0; i < 4; ++i) head[i] = uint8_t(length >> (8 * i));
  head[4] = type;
  std::lock_guard lock(send_mutex_);
  auto send_all = [&](const void* from, size_t n) {
    const char* p = static_cast<const char*>(from);
    while (n > 0) {
      const int put = send(s_, p, int(n > (1 << 20) ? (1 << 20) : n), 0);
      if (put <= 0) return false;
      p += put;
      n -= size_t(put);
    }
    return true;
  };
  if (!send_all(head, sizeof(head)) || (size && !send_all(data, size))) {
    Close();
    return false;
  }
  sent_ += sizeof(head) + size;
  return true;
}

std::vector<std::string> LocalAddresses() {
  std::vector<std::string> best, rest;
  ULONG size = 16 << 10;
  std::vector<uint8_t> buffer(size);
  auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &size);
  if (r == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, list, &size);
  }
  if (r != NO_ERROR) return {};
  for (auto* a = list; a; a = a->Next) {
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      const sockaddr* sa = u->Address.lpSockaddr;
      if (sa->sa_family == AF_INET6) {
        const auto* a6 = reinterpret_cast<const sockaddr_in6*>(sa);
        // Link-local and temporary (privacy) addresses don't help a friend.
        if (IN6_IS_ADDR_LINKLOCAL(&a6->sin6_addr) || u->SuffixOrigin == IpSuffixOriginRandom) continue;
      }
      const std::string text = AddressText(sa);
      // Tailscale's 100.64.0.0/10 and the private LAN ranges first, IPv6 after.
      (sa->sa_family == AF_INET ? best : rest).push_back(text);
    }
  }
  best.insert(best.end(), rest.begin(), rest.end());
  return best;
}

#else  // !_WIN32

std::vector<uint8_t> Sha256(const std::vector<uint8_t>&) { return std::vector<uint8_t>(32, 0); }
std::vector<uint8_t> RandomBytes(size_t n) {
  std::vector<uint8_t> out(n);
  uint64_t x = NowMs() * 0x9E3779B97F4A7C15ull;
  for (auto& b : out) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    b = uint8_t(x);
  }
  return out;
}
std::vector<std::string> LocalAddresses() { return {}; }

#endif

}  // namespace coreoflight::coop
