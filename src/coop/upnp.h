#pragma once

// Opening the host's port on the home router by itself (UPnP Internet Gateway Device, the
// WANIPConnection / WANPPPConnection services), for online co-op (coop.h). No server: only the
// router on the local network is asked. Internal to src/coop; Windows only.

#include <cstdint>
#include <string>

namespace coreoflight::coop {

struct PortMapping {
  bool ok = false;
  std::string external_ip;  // the router's internet address ("" if it didn't say)
  std::string message;      // what happened, in plain words
  // For Remove: where and what.
  std::string control_url, service_type;
  uint16_t port = 0;
  std::string protocol = "TCP";
};

// Finds the router (up to ~3 s), learns its internet address and opens TCP `port` to this PC.
PortMapping OpenPort(uint16_t port, const char* protocol = "TCP");
// Closes it again (when hosting stops).
void ClosePort(const PortMapping& mapping);

// Whether an IPv4 address is one the internet can't reach (private, carrier NAT, link-local).
bool IsPrivateIpv4(const std::string& address);

}  // namespace coreoflight::coop
