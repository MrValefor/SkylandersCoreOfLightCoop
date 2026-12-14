// The guest's side of online co-op (coop.h): the host's picture and sound in, the guest's
// controller out.

#include "coop/coop.h"
#include "coop/coop_net.h"

#ifdef _WIN32

#include "coop/coop_media.h"
#include "coop/udp_link.h"

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

#include "hub_log.h"

namespace coreoflight::coop {

namespace {

using GetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using SetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

struct XInput {
  GetStateFn get = nullptr;
  SetStateFn set = nullptr;
  XInput() {
    for (const wchar_t* dll : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
      if (HMODULE m = LoadLibraryW(dll)) {
        get = reinterpret_cast<GetStateFn>(GetProcAddress(m, "XInputGetState"));
        set = reinterpret_cast<SetStateFn>(GetProcAddress(m, "XInputSetState"));
        if (get) break;
      }
    }
  }
};
const XInput& Pads() {
  static const XInput x;
  return x;
}

struct Guest {
  std::string address, key;
  uint16_t port = kDefaultPort;
  std::atomic<bool> stop{false};
  std::thread net_thread, pad_thread, audio_thread;

  std::mutex mutex;  // guards conn, status, picture, sound
  std::shared_ptr<Connection> conn;
  std::shared_ptr<UdpPort> udp;  // the guest's UDP socket while a UDP connection is tried or used
  std::vector<std::shared_ptr<Connection>> attempts;  // closed by StopGuest while joining
  Status status;
  std::vector<uint8_t> picture;
  uint64_t picture_number = 0;
  std::deque<uint8_t> sound;  // 16-bit stereo bytes, oldest first
  std::atomic<int> pad_slot{-1};
  std::atomic<int> rumble_slot{-1};
};

std::mutex g_guest_mutex;
std::unique_ptr<Guest> g_guest;
std::atomic<int> g_pad_choice{-1};
std::atomic<bool> g_udp_only{false};

void SetStatus(Guest& g, State state, const std::string& message) {
  std::lock_guard lock(g.mutex);
  g.status.state = state;
  g.status.message = message;
}

std::shared_ptr<Connection> Conn(Guest& g) {
  std::lock_guard lock(g.mutex);
  return g.conn;
}

// "name", "name:port", "1.2.3.4:port", "[v6]:port" or a bare IPv6 address.
void SplitAddress(const std::string& text, std::string& host, uint16_t& port) {
  std::string t = text;
  while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.pop_back();
  while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.erase(t.begin());
  auto parse_port = [&](const std::string& p) {
    const int n = std::atoi(p.c_str());
    if (n > 0 && n < 65536) port = uint16_t(n);
  };
  if (!t.empty() && t[0] == '[') {
    const size_t close = t.find(']');
    host = t.substr(1, close == std::string::npos ? std::string::npos : close - 1);
    if (close != std::string::npos && close + 1 < t.size() && t[close + 1] == ':') parse_port(t.substr(close + 2));
    return;
  }
  const size_t colon = t.find(':');
  if (colon != std::string::npos && t.find(':', colon + 1) == std::string::npos) {
    host = t.substr(0, colon);
    parse_port(t.substr(colon + 1));
    return;
  }
  host = t;
}

// Tries every TCP address at once (a join code holds several: the internet one, the home
// network's); the first that answers within 8 s wins.
SOCKET ConnectAny(const std::vector<std::pair<std::string, uint16_t>>& hosts, const std::atomic<bool>& stop,
                  std::string& error) {
  std::vector<SOCKET> trying;
  bool resolved = false;
  for (const auto& [host, port] : hosts) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0 || !found) continue;
    resolved = true;
    for (addrinfo* a = found; a && trying.size() < FD_SETSIZE; a = a->ai_next) {
      SOCKET s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
      if (s == INVALID_SOCKET) continue;
      u_long nonblocking = 1;
      ioctlsocket(s, FIONBIO, &nonblocking);
      connect(s, a->ai_addr, int(a->ai_addrlen));
      trying.push_back(s);
    }
    freeaddrinfo(found);
  }
  if (!resolved) {
    error = hosts.size() == 1 ? "Can't find \"" + hosts[0].first + "\". Check the address." : "";
    return INVALID_SOCKET;
  }
  SOCKET winner = INVALID_SOCKET;
  const uint64_t until = NowMs() + 8000;
  while (winner == INVALID_SOCKET && !trying.empty() && NowMs() < until && !stop) {
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    for (SOCKET s : trying) {
      FD_SET(s, &writable);
      FD_SET(s, &failed);
    }
    timeval wait{0, 250000};
    if (select(0, nullptr, &writable, &failed, &wait) <= 0) continue;
    for (size_t i = 0; i < trying.size();) {
      SOCKET s = trying[i];
      if (FD_ISSET(s, &failed)) {
        closesocket(s);
        trying.erase(trying.begin() + i);
        continue;
      }
      if (FD_ISSET(s, &writable) && winner == INVALID_SOCKET) {
        winner = s;
        trying.erase(trying.begin() + i);
        continue;
      }
      ++i;
    }
  }
  for (SOCKET s : trying) closesocket(s);
  if (winner == INVALID_SOCKET) return INVALID_SOCKET;
  u_long blocking = 0;
  ioctlsocket(winner, FIONBIO, &blocking);
  return winner;
}

// `wait_ms`: how long the host may take to answer at all (over UDP: until it has the reply code).
bool Handshake(Guest& g, Connection& c, std::string& error, int wait_ms = 10000) {
  c.SetReadTimeout(wait_ms);
  std::vector<uint8_t> hello;
  Put32(hello, kMagic);
  Put16(hello, kProtocolVersion);
  if (!c.Send(kHello, hello)) {
    error = "The connection broke.";
    return false;
  }
  uint8_t type = 0;
  std::vector<uint8_t> payload;
  if (!c.Read(type, payload, 1024)) {
    error = "The host didn't answer (someone else may be playing with them).";
    return false;
  }
  c.SetReadTimeout(10000);
  if (type == kDenied) {
    error = "The host said: " + std::string(payload.begin(), payload.end()) + ".";
    return false;
  }
  if (type != kChallenge || payload.size() != 32) {
    error = "That isn't a Core of Light host.";
    return false;
  }
  if (!c.Send(kProof, Proof(payload, g.key))) {
    error = "The connection broke.";
    return false;
  }
  if (!c.Read(type, payload, 1024)) {
    error = "The connection broke.";
    return false;
  }
  if (type == kDenied) {
    error = "The host said: " + std::string(payload.begin(), payload.end()) + ".";
    return false;
  }
  if (type != kWelcome || payload.size() < 9 || Get16(&payload[0]) != kVideoWidth ||
      Get16(&payload[2]) != kVideoHeight || Get32(&payload[4]) != uint32_t(kAudioRate)) {
    error = "The host's Core of Light is another version: update both.";
    return false;
  }
  return true;
}

// Every way to the host at once: TCP to its addresses, UDP to its UDP places (hole punching).
// Where nothing answers within a few seconds, the reply code for the host shows; the UDP tries
// keep going for two minutes, until the host has pasted it. The first to finish the handshake wins.
std::shared_ptr<Connection> Connect(Guest& g, std::string& error) {
  std::vector<std::pair<std::string, uint16_t>> tcp;
  std::vector<sockaddr_storage> udp;
  JoinTarget code;
  if (ParseJoinCode(g.address, code)) {
    g.key = code.key;
    for (const auto& e : code.endpoints) {
      if (!e.udp) {
        if (!g_udp_only) tcp.emplace_back(e.address, e.port);
        continue;
      }
      sockaddr_storage a{};
      const std::string text = e.address.find(':') != std::string::npos ? "[" + e.address + "]" : e.address;
      if (ParseEndpoint(text + ":" + std::to_string(e.port), e.port, a)) udp.push_back(a);
    }
  } else {
    std::string host;
    uint16_t port = g.port;
    SplitAddress(g.address, host, port);
    tcp.emplace_back(host, port);
  }

  std::mutex m;
  std::condition_variable cv;
  std::shared_ptr<Connection> winner;
  std::string last_error;
  int running = 0;
  std::vector<std::thread> threads;
  auto finish = [&](std::shared_ptr<Connection> c, const std::string& why) {
    std::lock_guard lock(m);
    --running;
    if (c && !winner) {
      winner = c;
    } else if (c) {
      c->Close();
    } else if (!why.empty()) {
      last_error = why;
    }
    cv.notify_all();
  };
  auto track = [&](const std::shared_ptr<Connection>& c) {
    std::lock_guard lock(g.mutex);
    g.attempts.push_back(c);
  };

  if (!tcp.empty()) {
    ++running;
    threads.emplace_back([&] {
      std::string why;
      SOCKET s = ConnectAny(tcp, g.stop, why);
      if (s == INVALID_SOCKET) return finish(nullptr, why);
      auto c = std::make_shared<TcpConnection>(s);
      track(c);
      const bool ok = Handshake(g, *c, why);
      finish(ok ? c : nullptr, ok ? "" : why);
    });
  }
  std::shared_ptr<UdpPort> port;
  if (!udp.empty()) {
    std::string why;
    port = UdpPort::Open(0, why);
    if (port) {
      for (const auto& to : udp) {
        auto link = port->Connect(to);
        track(link);
        ++running;
        threads.emplace_back([&, link] {
          std::string why2;
          const bool ok = Handshake(g, *link, why2, 120000);
          finish(ok ? link : nullptr, ok ? "" : why2);
        });
      }
    }
  }

  bool reply_shown = false;
  const uint64_t started = NowMs();
  {
    std::unique_lock lock(m);
    while (!winner && running > 0 && !g.stop) {
      cv.wait_for(lock, std::chrono::milliseconds(250));
      // A few seconds without an answer: the host's router wants to hear from this side first.
      if (!winner && port && !reply_shown && NowMs() - started > 3000) {
        reply_shown = true;
        lock.unlock();
        JoinTarget reply;
        const std::string seen = port->Stun(3000);
        if (!seen.empty()) {
          reply.endpoints.push_back({seen.substr(0, seen.rfind(':')), uint16_t(std::atoi(seen.c_str() + seen.rfind(':') + 1)), true});
        }
        bool lan = false;
        for (const auto& a : LocalAddresses()) {
          const bool v6 = a.find(':') != std::string::npos;
          if ((v6 || !lan) && reply.endpoints.size() < 4) reply.endpoints.push_back({a, port->local_port(), true});
          lan = lan || !v6;
        }
        if (!reply.endpoints.empty()) {
          const std::string text = MakeJoinCode(reply, kReplyPrefix);
          HubLog("co-op guest: no direct way in; showing the reply code");
          std::lock_guard lock2(g.mutex);
          g.status.reply_code = text;
          g.status.message = "Your friend's router wants a word first. Send them this reply code; they paste it under "
                             "Host, and you join by yourself.";
        }
        lock.lock();
      }
    }
  }
  // The losers end (their reads return), the threads with them.
  {
    std::lock_guard lock(g.mutex);
    for (auto& c : g.attempts) {
      if (c != winner) c->Close();
    }
    g.attempts.clear();
  }
  for (auto& t : threads) t.join();
  if (winner) {
    std::lock_guard lock(g.mutex);
    g.udp = std::string(winner->kind()) == "UDP" ? port : nullptr;
    g.status.reply_code.clear();
  } else if (port) {
    port->Close();
  }
  if (!winner) {
    error = !last_error.empty() ? last_error
            : reply_shown       ? "Your friend didn't let you in within two minutes (no reply code pasted, or both routers "
                                  "are too strict). Try again, or open the port on the host's router."
                                : "The host doesn't answer. Is it hosting?";
  }
  return winner;
}

void NetLoop(Guest& g) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  MFStartup(MF_VERSION, MFSTARTUP_LITE);
  {
    std::string error;
    std::shared_ptr<Connection> c = Connect(g, error);
    if (g.stop) {
      if (c) c->Close();
      c.reset();
    } else if (!c) {
      HubLog("co-op guest: couldn't join: " + error);
      SetStatus(g, State::kFailed, error);
    } else {
      HubLog(std::string("co-op guest: joined ") + c->peer() + " over " + c->kind());
      {
        std::lock_guard lock(g.mutex);
        g.conn = c;
        g.status.state = State::kConnected;
        g.status.peer = c->peer();
        g.status.message = "Connected. Waiting for the host's game.";
      }
      c->SetReadTimeout(10000);  // the host pings every 2 s
      Decoder decoder;
      const bool decoder_ok = decoder.Init();
      if (!decoder_ok) {
        HubLog("co-op guest: Windows' H.264 decoder isn't there");
        SetStatus(g, State::kConnected,
                  "Windows' H.264 decoder is missing: no picture. On a Windows N edition, install the Media Feature Pack.");
      }
      bool waiting_for_key = true;
      uint64_t asked_key = 0;  // when a key frame was last asked for (a request lost on the way is made again)
      uint32_t expected = 0;
      uint64_t count_start = NowMs(), bytes = 0;
      int pictures = 0;
      uint8_t type = 0;
      std::vector<uint8_t> payload;
      while (!g.stop && c->Read(type, payload, kMaxMessage)) {
        bytes += payload.size() + 5;
        if (type == kVideo && payload.size() > 5 && decoder_ok) {
          const uint32_t number = Get32(&payload[0]);
          const bool key = payload[4] != 0;
          // A picture missing in between (lost over UDP): nothing decodes right until the next key frame.
          if (number != expected && !waiting_for_key) {
            waiting_for_key = true;
            asked_key = NowMs();
            c->Send(kKeyFrame, nullptr, 0);
          }
          expected = number + 1;
          if (waiting_for_key && !key) {
            if (NowMs() - asked_key > 1000) {
              asked_key = NowMs();
              c->Send(kKeyFrame, nullptr, 0);
            }
            continue;
          }
          waiting_for_key = false;
          const bool ok = decoder.Decode(&payload[5], payload.size() - 5, [&](const std::vector<uint8_t>& rgba) {
            std::lock_guard lock(g.mutex);
            g.picture = rgba;
            ++g.picture_number;
            ++pictures;
            if (g.status.message.rfind("Connected. Waiting", 0) == 0) g.status.message = "Playing.";
          });
          if (!ok) {
            waiting_for_key = true;
            asked_key = NowMs();
            c->Send(kKeyFrame, nullptr, 0);
            decoder.Init();
          }
        } else if (type == kAudio) {
          std::lock_guard lock(g.mutex);
          g.sound.insert(g.sound.end(), payload.begin(), payload.end());
          // More than a quarter second behind: the oldest goes, the sound stays close to the picture.
          const size_t max = size_t(kAudioRate) * 2 * kAudioChannels / 4;
          if (g.sound.size() > max) g.sound.erase(g.sound.begin(), g.sound.begin() + (g.sound.size() - max / 3));
        } else if (type == kRumble && payload.size() >= 4) {
          const int slot = g.rumble_slot;
          if (slot >= 0 && Pads().set) {
            XINPUT_VIBRATION v{Get16(&payload[0]), Get16(&payload[2])};
            Pads().set(DWORD(slot), &v);
          }
        } else if (type == kPing) {
          c->Send(kPong, payload);
        } else if (type == kPong && payload.size() >= 8) {
          std::lock_guard lock(g.mutex);
          g.status.ping_ms = int(NowMs() - Get64(payload.data()));
        }
        const uint64_t now = NowMs();
        if (now - count_start >= 1000) {
          // In the log: the first second with pictures, then every 30 s (how a test sees it work).
          static uint64_t last_log = 0;
          if (pictures > 0 && (last_log == 0 || now - last_log >= 30000)) {
            last_log = now;
            HubLog("co-op guest: " + std::to_string(pictures) + " pictures a second, " +
                   std::to_string(bytes * 8 / (now - count_start)) + " kbit/s");
          }
          std::lock_guard lock(g.mutex);
          g.status.fps = int(pictures * 1000 / int(now - count_start));
          g.status.kbps = int(bytes * 8 / (now - count_start));
          pictures = 0;
          bytes = 0;
          count_start = now;
        }
      }
      c->Close();
      if (const int slot = g.rumble_slot; slot >= 0 && Pads().set) {
        XINPUT_VIBRATION off{0, 0};
        Pads().set(DWORD(slot), &off);
      }
      std::lock_guard lock(g.mutex);
      g.conn.reset();
      if (g.udp) g.udp->Close();
      g.udp.reset();
      if (!g.stop) {
        g.status.state = State::kFailed;
        g.status.message = "The connection to the host ended.";
        HubLog("co-op guest: the connection ended");
      }
    }
  }
  MFShutdown();
  CoUninitialize();
}

// The guest's controller to the host: on every change, and every 50 ms anyway.
void PadLoop(Guest& g) {
  XINPUT_GAMEPAD last{};
  uint64_t last_send = 0, last_ping = 0;
  while (!g.stop) {
    Sleep(8);
    auto c = Conn(g);
    if (!c) continue;
    XINPUT_STATE state{};
    int slot = g_pad_choice;
    bool have = false;
    if (Pads().get) {
      if (slot >= 0) {
        have = Pads().get(DWORD(slot), &state) == ERROR_SUCCESS;
      } else {
        for (int i = 0; i < XUSER_MAX_COUNT && !have; ++i) {
          if (Pads().get(DWORD(i), &state) == ERROR_SUCCESS) {
            have = true;
            slot = i;
          }
        }
      }
    }
    g.rumble_slot = have ? slot : -1;
    const XINPUT_GAMEPAD pad = have ? state.Gamepad : XINPUT_GAMEPAD{};
    const uint64_t now = NowMs();
    if (std::memcmp(&pad, &last, sizeof(pad)) != 0 || now - last_send >= 50) {
      std::vector<uint8_t> msg;
      Put16(msg, pad.wButtons);
      msg.push_back(pad.bLeftTrigger);
      msg.push_back(pad.bRightTrigger);
      Put16(msg, uint16_t(pad.sThumbLX));
      Put16(msg, uint16_t(pad.sThumbLY));
      Put16(msg, uint16_t(pad.sThumbRX));
      Put16(msg, uint16_t(pad.sThumbRY));
      c->Send(kPad, msg);
      last = pad;
      last_send = now;
    }
    if (now - last_ping >= 2000) {
      last_ping = now;
      std::vector<uint8_t> ping;
      Put64(ping, now);
      c->Send(kPing, ping);
    }
  }
}

// The host's sound on the guest's speakers, a little behind so short gaps in the connection don't
// break it up.
void AudioLoop(Guest& g) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  constexpr size_t kFrameBytes = 2 * kAudioChannels;
  const size_t start_bytes = size_t(kAudioRate) * kFrameBytes * 60 / 1000;  // 60 ms before playing
  while (!g.stop) {
    IMMDeviceEnumerator* devices = nullptr;
    IMMDevice* speakers = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = kAudioChannels;
    format.nSamplesPerSec = kAudioRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = WORD(kFrameBytes);
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    UINT32 buffer_frames = 0;
    const bool ok =
        SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
        SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers)) &&
        SUCCEEDED(speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client))) &&
        SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                     AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                         AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                     400'000, 0, &format, nullptr)) &&
        SUCCEEDED(client->SetEventHandle(ready)) && SUCCEEDED(client->GetBufferSize(&buffer_frames)) &&
        SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))) && SUCCEEDED(client->Start());
    bool playing = false;
    while (ok && !g.stop) {
      WaitForSingleObject(ready, 100);
      UINT32 padding = 0;
      if (FAILED(client->GetCurrentPadding(&padding))) break;  // speakers gone: set up again
      const UINT32 room = buffer_frames - padding;
      if (room == 0) continue;
      BYTE* out = nullptr;
      if (FAILED(render->GetBuffer(room, &out))) break;
      size_t filled = 0;
      {
        std::lock_guard lock(g.mutex);
        if (!playing && g.sound.size() >= start_bytes) playing = true;
        if (playing) {
          const size_t take = std::min(g.sound.size() / kFrameBytes, size_t(room)) * kFrameBytes;
          std::copy(g.sound.begin(), g.sound.begin() + take, out);
          g.sound.erase(g.sound.begin(), g.sound.begin() + take);
          filled = take;
          if (filled < size_t(room) * kFrameBytes) playing = false;  // ran dry: wait for 60 ms again
        }
      }
      std::memset(out + filled, 0, size_t(room) * kFrameBytes - filled);
      render->ReleaseBuffer(room, 0);
    }
    if (client) client->Stop();
    if (render) render->Release();
    if (client) client->Release();
    if (speakers) speakers->Release();
    if (devices) devices->Release();
    if (!ok) HubLog("co-op guest: no speakers to play the sound on");
    for (int i = 0; i < 10 && !g.stop; ++i) Sleep(100);
  }
  CloseHandle(ready);
  CoUninitialize();
}

}  // namespace

bool StartGuest(const std::string& address, uint16_t port, const std::string& key, std::string& error) {
  StopGuest();
  JoinTarget code;
  const bool is_code = ParseJoinCode(address, code);
  if (!is_code && address.find("SKY-") != std::string::npos) {
    error = "That join code is cut short or mistyped. Copy it again.";
    return false;
  }
  if (address.empty() || (!is_code && key.empty())) {
    error = "Paste the join code (or type the host's address and key).";
    return false;
  }
  if (!StartSockets()) {
    error = "Windows' network sockets didn't start.";
    return false;
  }
  std::lock_guard lock(g_guest_mutex);
  auto g = std::make_unique<Guest>();
  g->address = address;
  g->port = port;
  for (char ch : key) {
    if (ch != ' ' && ch != '-') g->key += char(std::toupper(static_cast<unsigned char>(ch)));
  }
  g->status.state = State::kConnecting;
  g->status.message = "Connecting...";
  Guest* p = g.get();
  g->net_thread = std::thread([p] { NetLoop(*p); });
  g->pad_thread = std::thread([p] { PadLoop(*p); });
  g->audio_thread = std::thread([p] { AudioLoop(*p); });
  g_guest = std::move(g);
  return true;
}

void StopGuest() {
  std::lock_guard lock(g_guest_mutex);
  if (!g_guest) return;
  Guest& g = *g_guest;
  g.stop = true;
  {
    std::lock_guard lock2(g.mutex);
    if (g.conn) g.conn->Close();
    for (auto& c : g.attempts) c->Close();
  }
  for (std::thread* t : {&g.net_thread, &g.pad_thread, &g.audio_thread}) {
    if (t->joinable()) t->join();
  }
  g_guest.reset();
}

bool GuestRunning() {
  std::lock_guard lock(g_guest_mutex);
  return g_guest != nullptr;
}

Status GuestStatus() {
  std::lock_guard lock(g_guest_mutex);
  if (!g_guest) return {};
  std::lock_guard lock2(g_guest->mutex);
  return g_guest->status;
}

bool TakeFrame(uint64_t& seen, std::vector<uint8_t>& rgba) {
  std::lock_guard lock(g_guest_mutex);
  if (!g_guest) return false;
  std::lock_guard lock2(g_guest->mutex);
  if (g_guest->picture_number == seen || g_guest->picture.empty()) return false;
  seen = g_guest->picture_number;
  rgba = g_guest->picture;
  return true;
}

void SetGuestPad(int slot) { g_pad_choice = slot; }
void SetGuestUdpOnly(bool on) { g_udp_only = on; }

}  // namespace coreoflight::coop

#else  // !_WIN32

namespace coreoflight::coop {
bool StartGuest(const std::string&, uint16_t, const std::string&, std::string& error) {
  error = "Online co-op runs on Windows only for now.";
  return false;
}
void StopGuest() {}
bool GuestRunning() { return false; }
Status GuestStatus() { return {}; }
bool TakeFrame(uint64_t&, std::vector<uint8_t>&) { return false; }
void SetGuestPad(int) {}
void SetGuestUdpOnly(bool) {}
}  // namespace coreoflight::coop

#endif
