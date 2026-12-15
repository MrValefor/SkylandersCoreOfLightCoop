// Online co-op over UDP (udp_link.h): one socket, connections on it, STUN, hole punching.

#ifdef _WIN32

#include "coop/udp_link.h"

#include <windows.h>
#include <mstcpip.h>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#include <algorithm>
#include <cstring>

namespace coreoflight::coop {

namespace {

constexpr uint8_t kMarker = 0xC0;
constexpr uint8_t kData = 'D', kAck = 'A', kKeepAlive = 'K', kPunchPacket = 'P';
constexpr size_t kHeader = 12;  // marker, kind, u32 id, u16 index, u16 count, u8 type, u8 flags
constexpr size_t kChunk = 1160;  // under IPv6's smallest packet (1280) with the headers
constexpr uint32_t kStunMagic = 0x2112A442;

bool Reliable(uint8_t type) { return type < kVideo || type == kKeyFrame || type == kRumble; }

uint16_t Be16(const uint8_t* p) { return uint16_t((p[0] << 8) | p[1]); }

// A socket address as the dual-stack socket wants it (IPv4 as ::ffff:a.b.c.d).
sockaddr_storage ForSocket(const sockaddr_storage& a, int family) {
  if (family != AF_INET6 || a.ss_family != AF_INET) return a;
  const auto* v4 = reinterpret_cast<const sockaddr_in*>(&a);
  sockaddr_storage out{};
  auto* v6 = reinterpret_cast<sockaddr_in6*>(&out);
  v6->sin6_family = AF_INET6;
  v6->sin6_port = v4->sin_port;
  v6->sin6_addr.s6_addr[10] = 0xFF;
  v6->sin6_addr.s6_addr[11] = 0xFF;
  std::memcpy(&v6->sin6_addr.s6_addr[12], &v4->sin_addr, 4);
  return out;
}

int AddressLength(const sockaddr_storage& a) {
  return a.ss_family == AF_INET6 ? int(sizeof(sockaddr_in6)) : int(sizeof(sockaddr_in));
}

}  // namespace

std::string EndpointText(const sockaddr_storage& a) {
  const std::string address = AddressText(reinterpret_cast<const sockaddr*>(&a));
  const uint16_t port = a.ss_family == AF_INET6 ? ntohs(reinterpret_cast<const sockaddr_in6*>(&a)->sin6_port)
                                                : ntohs(reinterpret_cast<const sockaddr_in*>(&a)->sin_port);
  return (address.find(':') != std::string::npos ? "[" + address + "]" : address) + ":" + std::to_string(port);
}

bool ParseEndpoint(const std::string& text, uint16_t default_port, sockaddr_storage& out) {
  std::string host = text;
  uint16_t port = default_port;
  if (!host.empty() && host[0] == '[') {
    const size_t close = host.find(']');
    if (close == std::string::npos) return false;
    if (close + 2 < host.size() && host[close + 1] == ':') port = uint16_t(std::atoi(host.c_str() + close + 2));
    host = host.substr(1, close - 1);
  } else if (std::count(host.begin(), host.end(), ':') == 1) {
    port = uint16_t(std::atoi(host.c_str() + host.find(':') + 1));
    host.resize(host.find(':'));
  }
  out = {};
  auto* v4 = reinterpret_cast<sockaddr_in*>(&out);
  auto* v6 = reinterpret_cast<sockaddr_in6*>(&out);
  if (inet_pton(AF_INET, host.c_str(), &v4->sin_addr) == 1) {
    v4->sin_family = AF_INET;
    v4->sin_port = htons(port);
    return port != 0;
  }
  if (inet_pton(AF_INET6, host.c_str(), &v6->sin6_addr) == 1) {
    v6->sin6_family = AF_INET6;
    v6->sin6_port = htons(port);
    return port != 0;
  }
  return false;
}

// --- UdpPort ----------------------------------------------------------------------------------

std::shared_ptr<UdpPort> UdpPort::Open(uint16_t port, std::string& error) {
  if (!StartSockets()) {
    error = "Windows' network sockets didn't start.";
    return nullptr;
  }
  std::shared_ptr<UdpPort> p(new UdpPort());
  SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
  bool bound = false;
  if (s != INVALID_SOCKET) {
    DWORD off = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(port);
    a.sin6_addr = in6addr_any;
    bound = bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    if (!bound) closesocket(s);
  }
  if (!bound) {
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    bound = s != INVALID_SOCKET && bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0;
    if (!bound) {
      if (s != INVALID_SOCKET) closesocket(s);
      error = "UDP port " + std::to_string(port) + " is taken.";
      return nullptr;
    }
  }
  // Windows reports an earlier send's "port unreachable" as an error on the next read: off.
  BOOL report = FALSE;
  DWORD returned = 0;
  WSAIoctl(s, SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &returned, nullptr, nullptr);
  int buffer = 4 << 20;
  setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
  buffer = 1 << 20;
  setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
  DWORD timeout = 20;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  sockaddr_storage me{};
  int len = sizeof(me);
  getsockname(s, reinterpret_cast<sockaddr*>(&me), &len);
  p->local_port_ = me.ss_family == AF_INET6 ? ntohs(reinterpret_cast<sockaddr_in6*>(&me)->sin6_port)
                                            : ntohs(reinterpret_cast<sockaddr_in*>(&me)->sin_port);
  p->s_ = s;
  UdpPort* raw = p.get();
  p->thread_ = std::thread([raw] { raw->ReadLoop(); });
  return p;
}

UdpPort::~UdpPort() { Close(); }

void UdpPort::Close() {
  if (stop_.exchange(true)) return;
  if (thread_.joinable()) {
    if (thread_.get_id() == std::this_thread::get_id()) {
      thread_.detach();
    } else {
      thread_.join();
    }
  }
  std::map<std::string, std::weak_ptr<UdpLink>> links;
  {
    std::lock_guard lock(mutex_);
    links.swap(links_);
  }
  for (auto& [key, weak] : links) {
    if (auto l = weak.lock()) l->Close();
  }
  closesocket(s_);
}

std::shared_ptr<UdpLink> UdpPort::Connect(const sockaddr_storage& address) {
  auto link = std::make_shared<UdpLink>(shared_from_this(), address);
  std::lock_guard lock(mutex_);
  links_[EndpointText(address)] = link;
  return link;
}

void UdpPort::SetStrangerHandler(std::function<void(const sockaddr_storage&)> handler) {
  std::lock_guard lock(mutex_);
  stranger_ = std::move(handler);
}

void UdpPort::Punch(const std::vector<sockaddr_storage>& to, int ms) {
  std::lock_guard lock(mutex_);
  punch_to_ = to;
  punch_until_ = NowMs() + uint64_t(ms);
  last_punch_ = 0;
}

void UdpPort::Forget(UdpLink* link) {
  std::lock_guard lock(mutex_);
  for (auto it = links_.begin(); it != links_.end(); ++it) {
    auto l = it->second.lock();
    if (!l || l.get() == link) {
      links_.erase(it);
      return;
    }
  }
}

void UdpPort::SendTo(const sockaddr_storage& to, const uint8_t* data, size_t size) {
  sockaddr_storage family{};
  int len = sizeof(family);
  getsockname(s_, reinterpret_cast<sockaddr*>(&family), &len);
  const sockaddr_storage a = ForSocket(to, family.ss_family);
  sendto(s_, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&a), AddressLength(a));
}

std::string UdpPort::Stun(int timeout_ms) {
  static const struct {
    const char* host;
    const char* port;
  } kServers[] = {{"stun.cloudflare.com", "3478"}, {"stun.l.google.com", "19302"}};
  for (const auto& server : kServers) {
    addrinfo hints{};
    hints.ai_family = AF_INET;  // the IPv4 address is the one behind the router's NAT
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(server.host, server.port, &hints, &found) != 0 || !found) continue;
    sockaddr_storage to{};
    std::memcpy(&to, found->ai_addr, found->ai_addrlen);
    freeaddrinfo(found);
    std::vector<uint8_t> request = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    const std::vector<uint8_t> id = RandomBytes(12);
    request.insert(request.end(), id.begin(), id.end());
    std::unique_lock lock(mutex_);
    stun_id_ = id;
    stun_answer_.clear();
    for (int attempt = 0; attempt < 3 && stun_answer_.empty(); ++attempt) {
      lock.unlock();
      SendTo(to, request.data(), request.size());
      lock.lock();
      stun_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms / 3), [&] { return !stun_answer_.empty(); });
    }
    if (!stun_answer_.empty()) return stun_answer_;
  }
  return {};
}

void UdpPort::ReadLoop() {
  std::vector<uint8_t> buffer(2048);
  uint64_t last_tick = 0;
  while (!stop_) {
    sockaddr_storage from{};
    int len = sizeof(from);
    const int got = recvfrom(s_, reinterpret_cast<char*>(buffer.data()), int(buffer.size()), 0,
                             reinterpret_cast<sockaddr*>(&from), &len);
    if (got >= 20 && buffer[0] == 0x01 && buffer[1] == 0x01 && Get32(&buffer[4]) == 0x42A41221) {
      // A STUN answer: XOR-MAPPED-ADDRESS (or the old MAPPED-ADDRESS).
      std::lock_guard lock(mutex_);
      if (stun_id_.size() == 12 && std::memcmp(&buffer[8], stun_id_.data(), 12) == 0) {
        size_t at = 20;
        while (at + 4 <= size_t(got)) {
          const uint16_t type = Be16(&buffer[at]), length = Be16(&buffer[at + 2]);
          const uint8_t* v = &buffer[at + 4];
          if (at + 4 + length > size_t(got)) break;
          if ((type == 0x0020 || type == 0x0001) && length >= 8 && v[1] == 0x01) {
            const bool x = type == 0x0020;
            const uint16_t port = uint16_t(Be16(v + 2) ^ (x ? 0x2112 : 0));
            uint8_t ip[4];
            for (int i = 0; i < 4; ++i) ip[i] = uint8_t(v[4 + i] ^ (x ? uint8_t(kStunMagic >> (24 - 8 * i)) : 0));
            stun_answer_ = std::to_string(ip[0]) + "." + std::to_string(ip[1]) + "." + std::to_string(ip[2]) + "." +
                           std::to_string(ip[3]) + ":" + std::to_string(port);
            if (x) break;
          }
          at += 4 + ((length + 3) & ~3u);
        }
        if (!stun_answer_.empty()) stun_cv_.notify_all();
      }
    } else if (got >= 2 && buffer[0] == kMarker) {
      const std::string key = EndpointText(from);
      std::shared_ptr<UdpLink> link;
      std::function<void(const sockaddr_storage&)> stranger;
      {
        std::lock_guard lock(mutex_);
        auto it = links_.find(key);
        if (it != links_.end()) link = it->second.lock();
        if (!link) stranger = stranger_;
      }
      if (!link && stranger && buffer[1] == kData && size_t(got) >= kHeader && buffer[10] == kHello) {
        stranger(from);  // the host makes a connection for a new guest (or not)
        std::lock_guard lock(mutex_);
        auto it = links_.find(key);
        if (it != links_.end()) link = it->second.lock();
      }
      if (link) link->OnPacket(buffer.data(), size_t(got));
    }
    const uint64_t now = NowMs();
    if (now - last_tick >= 50) {
      last_tick = now;
      std::vector<std::shared_ptr<UdpLink>> links;
      std::vector<sockaddr_storage> punch;
      {
        std::lock_guard lock(mutex_);
        for (auto& [k, weak] : links_) {
          if (auto l = weak.lock()) links.push_back(l);
        }
        if (now < punch_until_ && now - last_punch_ >= 100) {
          last_punch_ = now;
          punch = punch_to_;
        }
      }
      for (auto& l : links) l->Tick(now);
      const uint8_t packet[2] = {kMarker, kPunchPacket};
      for (const auto& to : punch) SendTo(to, packet, sizeof(packet));
    }
  }
}

// --- UdpLink ----------------------------------------------------------------------------------

UdpLink::UdpLink(std::shared_ptr<UdpPort> port, const sockaddr_storage& peer)
    : port_(port), peer_(peer), peer_text_(AddressText(reinterpret_cast<const sockaddr*>(&peer))) {}

UdpLink::~UdpLink() { Close(); }

void UdpLink::Close() {
  if (closed_.exchange(true)) return;
  cv_.notify_all();
  if (auto p = port_.lock()) p->Forget(this);
}

bool UdpLink::Send(uint8_t type, const void* data, size_t size) {
  if (closed_ || size > kMaxMessage) return false;
  auto port = port_.lock();
  if (!port) return false;
  const bool reliable = Reliable(type);
  const size_t count = std::max<size_t>(1, (size + kChunk - 1) / kChunk);
  uint32_t id;
  {
    std::lock_guard lock(mutex_);
    id = next_id_++;
  }
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  std::vector<uint8_t> packet;
  for (size_t i = 0; i < count; ++i) {
    const size_t from = i * kChunk, n = std::min(kChunk, size - std::min(size, from));
    packet.clear();
    packet.push_back(kMarker);
    packet.push_back(kData);
    Put32(packet, id);
    Put16(packet, uint16_t(i));
    Put16(packet, uint16_t(count));
    packet.push_back(type);
    packet.push_back(reliable ? 1 : 0);
    if (n) packet.insert(packet.end(), bytes + from, bytes + from + n);
    port->SendTo(peer_, packet.data(), packet.size());
    sent_ += packet.size();
    // A big picture goes out in short bursts, not all at once into the router's queue.
    if (i % 32 == 31) Sleep(1);
  }
  std::lock_guard lock(mutex_);
  last_sent_ = NowMs();
  if (reliable && count == 1) pending_[id] = Pending{packet, last_sent_, last_sent_};
  return true;
}

bool UdpLink::Read(uint8_t& type, std::vector<uint8_t>& payload, uint32_t max_size) {
  std::unique_lock lock(mutex_);
  for (;;) {
    if (!ready_.empty()) {
      auto& front = ready_.front();
      if (front.second.size() + 1 > max_size) {
        ready_.pop_front();
        Close();
        return false;
      }
      type = front.first;
      payload = std::move(front.second);
      ready_.pop_front();
      return true;
    }
    if (closed_) return false;
    const int timeout = read_timeout_ms_;
    if (timeout <= 0) {
      cv_.wait(lock);
    } else if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout),
                             [&] { return !ready_.empty() || closed_.load(); })) {
      return false;  // nothing in time
    }
  }
}

void UdpLink::OnPacket(const uint8_t* data, size_t size) {
  last_heard_ = NowMs();
  if (size < 2) return;
  auto port = port_.lock();
  if (data[1] == kAck && size >= 6) {
    std::lock_guard lock(mutex_);
    pending_.erase(Get32(data + 2));
    return;
  }
  if (data[1] != kData || size < kHeader) return;  // keep-alive, punch
  const uint32_t id = Get32(data + 2);
  const uint16_t index = Get16(data + 6), count = Get16(data + 8);
  const uint8_t type = data[10];
  const bool reliable = data[11] & 1;
  if (count == 0 || index >= count || size_t(count) * kChunk > kMaxMessage + kChunk) return;
  if (reliable && port) {
    uint8_t ack[6] = {kMarker, kAck};
    std::memcpy(ack + 2, data + 2, 4);
    port->SendTo(peer_, ack, sizeof(ack));
  }
  std::lock_guard lock(mutex_);
  if (reliable) {
    if (!seen_reliable_.insert(id).second) return;  // a resend of one already had
    if (seen_reliable_.size() > 512) seen_reliable_.erase(seen_reliable_.begin());
  }
  if (count == 1) {
    ready_.emplace_back(type, std::vector<uint8_t>(data + kHeader, data + size));
    cv_.notify_all();
    return;
  }
  Partial& p = partial_[id];
  if (p.count == 0) {
    p.count = count;
    p.type = type;
    p.parts.resize(count);
    p.since = last_heard_;
  }
  if (p.count != count || !p.parts[index].empty()) return;
  p.parts[index].assign(data + kHeader, data + size);
  if (p.parts[index].empty()) p.parts[index].push_back(0);  // can't happen: only the last can be short
  if (++p.have == p.count) {
    std::vector<uint8_t> whole;
    for (auto& part : p.parts) whole.insert(whole.end(), part.begin(), part.end());
    ready_.emplace_back(p.type, std::move(whole));
    partial_.erase(id);
    cv_.notify_all();
  }
  // Pieces of a picture that won't be whole any more (lost on the way) go after a second.
  for (auto it = partial_.begin(); it != partial_.end();) {
    if (last_heard_ - it->second.since > 1000 || partial_.size() > 64) {
      it = partial_.erase(it);
    } else {
      ++it;
    }
  }
}

void UdpLink::Tick(uint64_t now) {
  if (closed_) return;
  auto port = port_.lock();
  if (!port) return;
  std::vector<std::vector<uint8_t>> resend;
  bool keep_alive = false;
  {
    std::lock_guard lock(mutex_);
    for (auto it = pending_.begin(); it != pending_.end();) {
      // A Hello is resent for 2 minutes (the host may still be pasting the reply code), the rest 10 s.
      const uint64_t give_up = it->second.packet.size() > 10 && it->second.packet[10] == kHello ? 120000 : 10000;
      if (now - it->second.first > give_up) {
        it = pending_.erase(it);
        continue;
      }
      if (now - it->second.last >= 250) {
        it->second.last = now;
        resend.push_back(it->second.packet);
      }
      ++it;
    }
    if (now - last_sent_ >= 1000) {
      last_sent_ = now;
      keep_alive = true;
    }
  }
  for (const auto& p : resend) port->SendTo(peer_, p.data(), p.size());
  if (keep_alive) {
    const uint8_t packet[2] = {kMarker, kKeepAlive};
    port->SendTo(peer_, packet, sizeof(packet));
  }
}

}  // namespace coreoflight::coop

#endif
