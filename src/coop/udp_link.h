#pragma once

// Online co-op over UDP (coop.h): what lets two PCs behind home routers reach each other without a
// server in between. Both send first (hole punching): a router lets in answers to what went out.
// UdpPort is one UDP socket with a thread reading it; UdpLink is a Connection to one address on it.
// A public STUN server tells a PC its address as the internet sees it (only where the router
// couldn't say, Fin's choice 2026-12-14). Internal to src/coop; Windows only.

#ifdef _WIN32

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <thread>

#include "coop/coop_net.h"

namespace coreoflight::coop {

class UdpLink;

class UdpPort : public std::enable_shared_from_this<UdpPort> {
 public:
  // A socket on `port` (0: any), IPv6 and IPv4. nullptr if it can't be had.
  static std::shared_ptr<UdpPort> Open(uint16_t port, std::string& error);
  ~UdpPort();
  void Close();

  // A connection to `address` ("ip" and port) over this socket.
  std::shared_ptr<UdpLink> Connect(const sockaddr_storage& address);
  // A packet from an address without a connection: `hello` true when it is a Hello, the first
  // message of a guest (the host makes a connection for it, see SetStrangerHandler).
  void SetStrangerHandler(std::function<void(const sockaddr_storage&)> handler);
  // Small "punch" packets to these addresses every 100 ms for `ms`, so this router lets in what
  // comes back from them (the host, once it has the guest's reply code).
  void Punch(const std::vector<sockaddr_storage>& to, int ms);
  // This socket's address as a STUN server sees it ("1.2.3.4:5678"), or "" after `timeout_ms`.
  std::string Stun(int timeout_ms);
  uint16_t local_port() const { return local_port_; }

  void SendTo(const sockaddr_storage& to, const uint8_t* data, size_t size);
  void Forget(UdpLink* link);

 private:
  UdpPort() = default;
  void ReadLoop();
  SOCKET s_ = INVALID_SOCKET;
  uint16_t local_port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, std::weak_ptr<UdpLink>> links_;  // by address text with port
  std::function<void(const sockaddr_storage&)> stranger_;
  std::vector<sockaddr_storage> punch_to_;
  uint64_t punch_until_ = 0, last_punch_ = 0;
  // STUN: the answer waited for.
  std::condition_variable stun_cv_;
  std::vector<uint8_t> stun_id_;
  std::string stun_answer_;
};

class UdpLink final : public Connection {
 public:
  UdpLink(std::shared_ptr<UdpPort> port, const sockaddr_storage& peer);
  ~UdpLink() override;

  bool Read(uint8_t& type, std::vector<uint8_t>& payload, uint32_t max_size) override;
  bool Send(uint8_t type, const void* data, size_t size) override;
  using Connection::Send;
  void Close() override;
  bool closed() const override { return closed_; }
  void SetReadTimeout(int ms) override { read_timeout_ms_ = ms; }
  std::string peer() const override { return peer_text_; }
  uint64_t sent() const override { return sent_; }
  const char* kind() const override { return "UDP"; }

  // From the port's thread.
  void OnPacket(const uint8_t* data, size_t size);
  void Tick(uint64_t now);  // resends, keep-alive
  const sockaddr_storage& address() const { return peer_; }
  uint64_t last_heard() const { return last_heard_; }

 private:
  struct Partial {
    uint8_t type = 0;
    uint16_t count = 0, have = 0;
    std::vector<std::vector<uint8_t>> parts;
    uint64_t since = 0;
  };
  struct Pending {
    std::vector<uint8_t> packet;
    uint64_t first = 0, last = 0;
  };
  std::weak_ptr<UdpPort> port_;
  sockaddr_storage peer_{};
  std::string peer_text_;
  std::atomic<bool> closed_{false};
  std::atomic<uint64_t> sent_{0};
  std::atomic<int> read_timeout_ms_{0};
  std::atomic<uint64_t> last_heard_{0};
  uint64_t last_sent_ = 0;

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<std::pair<uint8_t, std::vector<uint8_t>>> ready_;
  std::map<uint32_t, Partial> partial_;
  std::map<uint32_t, Pending> pending_;  // reliable messages not acknowledged yet
  std::set<uint32_t> seen_reliable_;
  uint32_t next_id_ = 1;
};

// "a.b.c.d:port" / "[v6]:port" / bare address + default port into a socket address.
bool ParseEndpoint(const std::string& text, uint16_t default_port, sockaddr_storage& out);
std::string EndpointText(const sockaddr_storage& a);

}  // namespace coreoflight::coop

#endif
