// UPnP port opening for online co-op (upnp.h): SSDP to find the router, its description, then SOAP.

#include "coop/upnp.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include "coop/coop_net.h"
#endif

namespace coreoflight::coop {

bool IsPrivateIpv4(const std::string& address) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (std::sscanf(address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return true;
  return a == 10 || a == 127 || a == 0 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) ||
         (a == 100 && b >= 64 && b < 128) || (a == 169 && b == 254);
}

#ifdef _WIN32

namespace {

struct Url {
  std::string host;
  uint16_t port = 80;
  std::string path = "/";
};

bool ParseUrl(const std::string& url, Url& out) {
  const std::string scheme = "http://";
  if (url.compare(0, scheme.size(), scheme) != 0) return false;
  const size_t start = scheme.size();
  const size_t slash = url.find('/', start);
  std::string hostport = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
  out.path = slash == std::string::npos ? "/" : url.substr(slash);
  const size_t colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    out.port = uint16_t(std::atoi(hostport.c_str() + colon + 1));
    hostport.resize(colon);
  }
  out.host = hostport;
  return !out.host.empty() && out.port != 0;
}

// The text between <tag> and </tag> from `from` on ("" if none); `at` past it.
std::string Between(const std::string& text, const std::string& tag, size_t from = 0, size_t* at = nullptr) {
  const std::string open = "<" + tag + ">", close = "</" + tag + ">";
  const size_t a = text.find(open, from);
  if (a == std::string::npos) return {};
  const size_t b = text.find(close, a + open.size());
  if (b == std::string::npos) return {};
  if (at) *at = b + close.size();
  return text.substr(a + open.size(), b - a - open.size());
}

// A plain HTTP/1.1 request to the router; the body of a 2xx answer, or "" (and `status`).
std::string Http(const Url& url, const std::string& method, const std::string& extra_headers,
                 const std::string& body, int& status, std::string* local_ip = nullptr) {
  status = 0;
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  if (getaddrinfo(url.host.c_str(), std::to_string(url.port).c_str(), &hints, &found) != 0 || !found) return {};
  SOCKET s = socket(found->ai_family, found->ai_socktype, found->ai_protocol);
  DWORD timeout = 3000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  const bool connected = s != INVALID_SOCKET && connect(s, found->ai_addr, int(found->ai_addrlen)) == 0;
  freeaddrinfo(found);
  if (!connected) {
    if (s != INVALID_SOCKET) closesocket(s);
    return {};
  }
  if (local_ip) {
    sockaddr_in me{};
    int len = sizeof(me);
    char text[INET_ADDRSTRLEN] = {};
    if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) inet_ntop(AF_INET, &me.sin_addr, text, sizeof(text));
    *local_ip = text;
  }
  std::string request = method + " " + url.path + " HTTP/1.1\r\nHost: " + url.host + ":" + std::to_string(url.port) +
                        "\r\nConnection: close\r\n" + extra_headers;
  if (!body.empty() || method == "POST") request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  request += "\r\n" + body;
  send(s, request.data(), int(request.size()), 0);
  std::string answer;
  char buffer[4096];
  for (int got; (got = recv(s, buffer, sizeof(buffer), 0)) > 0 && answer.size() < (1 << 20);) answer.append(buffer, size_t(got));
  closesocket(s);
  if (answer.compare(0, 5, "HTTP/") != 0) return {};
  status = std::atoi(answer.c_str() + answer.find(' ') + 1);
  const size_t head_end = answer.find("\r\n\r\n");
  if (head_end == std::string::npos) return {};
  std::string content = answer.substr(head_end + 4);
  // A chunked answer (some routers): the chunks joined.
  std::string head = answer.substr(0, head_end);
  for (auto& ch : head) ch = char(std::tolower(static_cast<unsigned char>(ch)));
  if (head.find("transfer-encoding: chunked") != std::string::npos) {
    std::string joined;
    size_t at = 0;
    while (at < content.size()) {
      const size_t line_end = content.find("\r\n", at);
      if (line_end == std::string::npos) break;
      const size_t size = std::strtoul(content.c_str() + at, nullptr, 16);
      if (size == 0) break;
      joined += content.substr(line_end + 2, size);
      at = line_end + 2 + size + 2;
    }
    content = joined;
  }
  return content;
}

std::string Soap(const PortMapping& m, const std::string& action, const std::string& args, int& status,
                 std::string* local_ip = nullptr) {
  Url url;
  if (!ParseUrl(m.control_url, url)) return {};
  const std::string body = "<?xml version=\"1.0\"?>\r\n"
                           "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                           "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
                           "<u:" + action + " xmlns:u=\"" + m.service_type + "\">" + args + "</u:" + action +
                           "></s:Body></s:Envelope>\r\n";
  const std::string headers = "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + m.service_type + "#" +
                              action + "\"\r\n";
  return Http(url, "POST", headers, body, status, local_ip);
}

// The routers answering an SSDP search on the local network: their description URLs.
std::vector<std::string> Discover() {
  std::vector<std::string> locations;
  SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return locations;
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(1900);
  inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
  for (const char* st : {"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
                         "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
                         "urn:schemas-upnp-org:service:WANIPConnection:1"}) {
    const std::string search = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
                                           "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
    sendto(s, search.data(), int(search.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
  }
  const uint64_t until = NowMs() + 2500;
  char buffer[2048];
  while (NowMs() < until) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(s, &readable);
    const uint64_t left = until - NowMs();
    timeval wait{long(left / 1000), long((left % 1000) * 1000)};
    if (select(0, &readable, nullptr, nullptr, &wait) <= 0) break;
    const int got = recv(s, buffer, sizeof(buffer) - 1, 0);
    if (got <= 0) continue;
    buffer[got] = 0;
    std::string reply(buffer);
    std::string lower = reply;
    for (auto& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    const size_t at = lower.find("\nlocation:");
    if (at == std::string::npos) continue;
    size_t start = at + 10;
    while (start < reply.size() && reply[start] == ' ') ++start;
    const size_t end = reply.find("\r\n", start);
    const std::string location = reply.substr(start, end == std::string::npos ? std::string::npos : end - start);
    bool known = false;
    for (const auto& l : locations) known = known || l == location;
    if (!known) locations.push_back(location);
    if (locations.size() >= 4) break;
  }
  closesocket(s);
  return locations;
}

// The router's connection service (control URL and type) from its description.
bool FindService(const std::string& location, PortMapping& m) {
  Url url;
  if (!ParseUrl(location, url)) return false;
  int status = 0;
  const std::string xml = Http(url, "GET", "", "", status);
  if (status / 100 != 2 || xml.empty()) return false;
  std::string base = Between(xml, "URLBase");
  if (base.empty()) base = "http://" + url.host + ":" + std::to_string(url.port);
  while (!base.empty() && base.back() == '/') base.pop_back();
  for (const char* type : {"urn:schemas-upnp-org:service:WANIPConnection:2", "urn:schemas-upnp-org:service:WANIPConnection:1",
                           "urn:schemas-upnp-org:service:WANPPPConnection:1"}) {
    size_t from = 0;
    for (;;) {
      size_t after = 0;
      const std::string service = Between(xml, "service", from, &after);
      if (after == 0) break;
      from = after;
      if (Between(service, "serviceType") != type) continue;
      std::string control = Between(service, "controlURL");
      if (control.empty()) continue;
      m.control_url = control.rfind("http://", 0) == 0 ? control : base + (control[0] == '/' ? "" : "/") + control;
      m.service_type = type;
      return true;
    }
  }
  return false;
}

}  // namespace

PortMapping OpenPort(uint16_t port, const char* protocol) {
  PortMapping m;
  m.port = port;
  m.protocol = protocol;
  if (!StartSockets()) {
    m.message = "No network.";
    return m;
  }
  const auto routers = Discover();
  bool found = false;
  for (const auto& location : routers) found = found || FindService(location, m);
  if (!found) {
    m.message = routers.empty() ? "The router didn't answer (UPnP is off on it, or it has none)."
                                : "The router has no UPnP port opening.";
    return m;
  }
  int status = 0;
  std::string local_ip;
  const std::string ip_reply = Soap(m, "GetExternalIPAddress", "", status, &local_ip);
  m.external_ip = Between(ip_reply, "NewExternalIPAddress");
  if (local_ip.empty()) {
    m.message = "The router didn't answer.";
    return m;
  }
  auto add = [&](int lease) {
    const std::string args = "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(port) +
                             "</NewExternalPort><NewProtocol>" + m.protocol + "</NewProtocol><NewInternalPort>" +
                             std::to_string(port) + "</NewInternalPort><NewInternalClient>" + local_ip +
                             "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>"
                             "Core of Light co-op</NewPortMappingDescription><NewLeaseDuration>" +
                             std::to_string(lease) + "</NewLeaseDuration>";
    Soap(m, "AddPortMapping", args, status);
    return status / 100 == 2;
  };
  // A lease of 6 h (closed by itself should Core of Light not get to it); routers that only
  // take a lasting one get that.
  m.ok = add(6 * 3600) || add(0);
  if (!m.ok) {
    m.message = "The router refused to open port " + std::to_string(port) + " (another PC may have it).";
  } else if (m.external_ip.empty() || IsPrivateIpv4(m.external_ip)) {
    m.message = "Port opened, but the router is behind another one (carrier NAT): friends on the internet can't "
                "reach it this way.";
  } else {
    m.message = "Port " + std::to_string(port) + " opened on the router.";
  }
  return m;
}

void ClosePort(const PortMapping& m) {
  if (!m.ok || m.control_url.empty()) return;
  int status = 0;
  Soap(m, "DeletePortMapping",
       "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(m.port) +
           "</NewExternalPort><NewProtocol>" + m.protocol + "</NewProtocol>",
       status);
}

#else  // !_WIN32

PortMapping OpenPort(uint16_t port, const char*) {
  PortMapping m;
  m.port = port;
  m.message = "Windows only for now.";
  return m;
}
void ClosePort(const PortMapping&) {}

#endif

}  // namespace coreoflight::coop
