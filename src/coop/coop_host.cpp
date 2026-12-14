// The host's side of online co-op (coop.h): the guest's connection, the game's window and sound
// out, the guest's controller into the games' network pad.

#include "coop/coop.h"
#include "coop/coop_net.h"

#ifdef _WIN32

#include "coop/coop_media.h"
#include "coop/udp_link.h"
#include "coop/upnp.h"

#include <unknwn.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <mfapi.h>
#include <wrl/ftm.h>
#include <wrl/implements.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "hub_log.h"

namespace coreoflight::coop {

namespace {

// --- The games' network pad (skylanders-portal src/portal_rex/network_pad.h) ------------------

// The same layout as skylanders::NetworkPadBlock; the game reads it, this side writes it.
struct NetworkPadBlock {
  uint32_t magic;
  uint32_t version;
  uint32_t sequence;
  uint32_t connected;
  uint64_t heartbeat_ms;
  uint16_t buttons;
  uint8_t left_trigger;
  uint8_t right_trigger;
  int16_t thumb_lx;
  int16_t thumb_ly;
  int16_t thumb_rx;
  int16_t thumb_ry;
  uint16_t rumble_left;
  uint16_t rumble_right;
  uint32_t rumble_sequence;
};
static_assert(sizeof(NetworkPadBlock) == 48, "the games read this layout");
constexpr wchar_t kNetworkPadBlockName[] = L"Local\\SkylandersNetworkPad";
constexpr uint32_t kNetworkPadMagic = 0x534B4E50;  // "SKNP"
constexpr uint32_t kNetworkPadVersion = 1;

struct Pad {
  uint16_t buttons = 0;
  uint8_t lt = 0, rt = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

class PadBlock {
 public:
  bool Open() {
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(NetworkPadBlock),
                                  kNetworkPadBlockName);
    if (!mapping_) return false;
    view_ = static_cast<NetworkPadBlock*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NetworkPadBlock)));
    if (!view_) {
      CloseHandle(mapping_);
      mapping_ = nullptr;
      return false;
    }
    return true;
  }
  ~PadBlock() {
    if (view_) {
      Write(Pad{}, false);
      UnmapViewOfFile(view_);
    }
    if (mapping_) CloseHandle(mapping_);
  }
  // The sequence odd while writing (the game keeps only copies between two writes).
  void Write(const Pad& pad, bool connected) {
    if (!view_) return;
    volatile uint32_t* seq = &view_->sequence;
    uint32_t s = *seq;
    if (s & 1) ++s;  // left odd by a writer that stopped halfway
    *seq = s + 1;    // odd: writing
    MemoryBarrier();
    view_->magic = kNetworkPadMagic;
    view_->version = kNetworkPadVersion;
    view_->connected = connected ? 1 : 0;
    view_->heartbeat_ms = GetTickCount64();
    view_->buttons = pad.buttons;
    view_->left_trigger = pad.lt;
    view_->right_trigger = pad.rt;
    view_->thumb_lx = pad.lx;
    view_->thumb_ly = pad.ly;
    view_->thumb_rx = pad.rx;
    view_->thumb_ry = pad.ry;
    MemoryBarrier();
    *seq = s + 2;  // even: done
  }
  // The game's rumble for the guest, when it changed since the last call.
  bool Rumble(uint16_t& left, uint16_t& right) {
    if (!view_) return false;
    const uint32_t seq = *reinterpret_cast<volatile uint32_t*>(&view_->rumble_sequence);
    if (seq == rumble_seen_) return false;
    rumble_seen_ = seq;
    MemoryBarrier();
    left = view_->rumble_left;
    right = view_->rumble_right;
    return true;
  }

 private:
  HANDLE mapping_ = nullptr;
  NetworkPadBlock* view_ = nullptr;
  uint32_t rumble_seen_ = 0;
};

// --- Host state -------------------------------------------------------------------------------

struct Host {
  std::string key;
  uint16_t port = kDefaultPort;
  PortMapping mapping, udp_mapping;  // the router's open ports, closed again on stop
  std::thread router_thread, serve_thread;
  std::shared_ptr<UdpPort> udp;  // the same port number over UDP (hole punching)
  // New connections, TCP or UDP, served one after the other (one guest at a time).
  std::mutex incoming_mutex;
  std::condition_variable incoming_cv;
  std::deque<std::shared_ptr<Connection>> incoming;
  SOCKET listener = INVALID_SOCKET;
  std::atomic<bool> stop{false};
  std::thread accept_thread, video_thread, audio_thread, pad_thread;

  std::mutex mutex;  // guards guest, status, pad
  std::shared_ptr<Connection> guest;
  Status status;
  Pad pad;
  uint64_t pad_time = 0;

  std::atomic<bool> want_key_frame{true};
  std::atomic<int> frames_sent{0};
  std::atomic<bool> game_window{false}, game_sound{false};
  PadBlock block;
};

std::mutex g_host_mutex;            // guards g_host itself (start / stop)
std::unique_ptr<Host> g_host;
std::atomic<uint32_t> g_game_pid{0};

std::shared_ptr<Connection> Guest(Host& h) {
  std::lock_guard lock(h.mutex);
  return h.guest;
}

void SetStatus(Host& h, State state, const std::string& message) {
  std::lock_guard lock(h.mutex);
  h.status.state = state;
  h.status.message = message;
}

// --- The connection ---------------------------------------------------------------------------

// The handshake: Hello, Challenge, Proof, Welcome. Nothing else is read before it is done.
bool Handshake(Host& h, Connection& c, std::string& why) {
  c.SetReadTimeout(5000);
  uint8_t type = 0;
  std::vector<uint8_t> payload;
  if (!c.Read(type, payload, kMaxHandshakeMessage)) return false;  // closed without a word: a guest's spare attempt
  if (type != kHello || payload.size() < 6 || Get32(payload.data()) != kMagic) {
    why = "not a Core of Light guest";
    return false;
  }
  if (Get16(payload.data() + 4) != kProtocolVersion) {
    const std::string text = "Core of Light versions differ: update both";
    c.Send(kDenied, text.data(), text.size());
    why = "a guest with another version";
    return false;
  }
  const std::vector<uint8_t> challenge = RandomBytes(32);
  if (!c.Send(kChallenge, challenge)) return false;
  if (!c.Read(type, payload, kMaxHandshakeMessage) || type != kProof ||
      !SameBytes(payload, Proof(challenge, h.key))) {
    const std::string text = "Wrong key";
    c.Send(kDenied, text.data(), text.size());
    why = "a guest with a wrong key";
    Sleep(1000);  // guessing keys stays slow
    return false;
  }
  std::vector<uint8_t> welcome;
  Put16(welcome, kVideoWidth);
  Put16(welcome, kVideoHeight);
  Put32(welcome, kAudioRate);
  welcome.push_back(kAudioChannels);
  return c.Send(kWelcome, welcome);
}

// The guest's messages until it leaves: its pad, key frame requests, pings.
void ServeGuest(Host& h, const std::shared_ptr<Connection>& c) {
  c->SetReadTimeout(10000);  // the guest sends its pad at least every 50 ms: 10 s silence = gone
  uint8_t type = 0;
  std::vector<uint8_t> payload;
  while (!h.stop && c->Read(type, payload, 1024)) {
    if (type == kPad && payload.size() >= 12) {
      Pad pad;
      pad.buttons = Get16(&payload[0]);
      pad.lt = payload[2];
      pad.rt = payload[3];
      pad.lx = int16_t(Get16(&payload[4]));
      pad.ly = int16_t(Get16(&payload[6]));
      pad.rx = int16_t(Get16(&payload[8]));
      pad.ry = int16_t(Get16(&payload[10]));
      std::lock_guard lock(h.mutex);
      h.pad = pad;
      h.pad_time = NowMs();
      h.block.Write(pad, true);  // at once, not only at the next heartbeat
    } else if (type == kKeyFrame) {
      h.want_key_frame = true;
    } else if (type == kPing) {
      c->Send(kPong, payload);
    } else if (type == kPong && payload.size() >= 8) {
      std::lock_guard lock(h.mutex);
      h.status.ping_ms = int(NowMs() - Get64(payload.data()));
    }
  }
}

SOCKET Listen(uint16_t port, std::string& error) {
  // IPv6 and IPv4 on one socket where the system can; IPv4 alone otherwise.
  SOCKET s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
  if (s != INVALID_SOCKET) {
    DWORD off = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&off), sizeof(off));
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(port);
    a.sin6_addr = in6addr_any;
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && listen(s, 2) == 0) return s;
    closesocket(s);
  }
  s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) {
    error = "No network socket.";
    return s;
  }
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = INADDR_ANY;
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 2) != 0) {
    error = "Port " + std::to_string(port) + " is taken (another program, or Core of Light hosting already).";
    closesocket(s);
    return INVALID_SOCKET;
  }
  return s;
}

void Offer(Host& h, std::shared_ptr<Connection> c) {
  std::lock_guard lock(h.incoming_mutex);
  if (h.incoming.size() >= 4) return;  // a crowd at the door: the rest try again
  h.incoming.push_back(std::move(c));
  h.incoming_cv.notify_one();
}

void TcpAcceptLoop(Host& h) {
  while (!h.stop) {
    SOCKET s = accept(h.listener, nullptr, nullptr);
    if (s == INVALID_SOCKET) {
      if (h.stop) break;
      Sleep(200);
      continue;
    }
    Offer(h, std::make_shared<TcpConnection>(s));
  }
}

void ServeLoop(Host& h) {
  while (!h.stop) {
    std::shared_ptr<Connection> c;
    {
      std::unique_lock lock(h.incoming_mutex);
      h.incoming_cv.wait_for(lock, std::chrono::milliseconds(250), [&] { return !h.incoming.empty() || h.stop.load(); });
      if (h.incoming.empty()) continue;
      c = h.incoming.front();
      h.incoming.pop_front();
    }
    std::string why;
    if (!Handshake(h, *c, why)) {
      if (!why.empty()) HubLog("co-op host: turned away " + c->peer() + ": " + why);
      c->Close();
      continue;
    }
    HubLog(std::string("co-op host: guest joined from ") + c->peer() + " over " + c->kind());
    {
      std::lock_guard lock(h.mutex);
      h.guest = c;
      h.status.state = State::kConnected;
      h.status.peer = c->peer();
      h.status.message = "Your friend is connected. They play as player 2.";
      h.status.ping_ms = -1;
    }
    h.want_key_frame = true;
    ServeGuest(h, c);
    c->Close();
    {
      std::lock_guard lock(h.mutex);
      h.guest.reset();
      h.pad = Pad{};
      h.status.peer.clear();
      if (!h.stop) {
        h.status.state = State::kWaiting;
        h.status.message = "Your friend left. Waiting for them to join again.";
      }
    }
    h.block.Write(Pad{}, false);
    HubLog("co-op host: guest left");
  }
}

// Every 50 ms: the network pad's heartbeat (the game drops a pad older than a second), the game's
// rumble to the guest, a ping every 2 s, the numbers for the screen once a second.
void PadLoop(Host& h) {
  uint64_t last_ping = 0, last_count = NowMs(), last_sent = 0;
  int frames_before = 0;
  std::shared_ptr<Connection> counted;
  while (!h.stop) {
    Sleep(50);
    auto c = Guest(h);
    {
      std::lock_guard lock(h.mutex);
      h.block.Write(h.pad, c != nullptr);
    }
    if (!c) continue;
    uint16_t left = 0, right = 0;
    if (h.block.Rumble(left, right)) {
      std::vector<uint8_t> rumble;
      Put16(rumble, left);
      Put16(rumble, right);
      c->Send(kRumble, rumble);
    }
    const uint64_t now = NowMs();
    if (now - last_ping >= 2000) {
      last_ping = now;
      std::vector<uint8_t> ping;
      Put64(ping, now);
      c->Send(kPing, ping);
    }
    if (c != counted) {
      counted = c;
      last_sent = c->sent();
      last_count = now;
      frames_before = h.frames_sent;
    }
    if (now - last_count >= 1000) {
      const uint64_t sent = c->sent();
      const int frames = h.frames_sent;
      std::lock_guard lock(h.mutex);
      h.status.kbps = int((sent - last_sent) * 8 / (now - last_count));
      h.status.fps = int((frames - frames_before) * 1000 / int(now - last_count));
      static uint64_t last_log = 0;
      if (frames > frames_before && (last_log == 0 || now - last_log >= 30000)) {
        last_log = now;
        HubLog("co-op host: " + std::to_string(h.status.fps) + " pictures a second, " +
               std::to_string(h.status.kbps) + " kbit/s");
      }
      last_sent = sent;
      frames_before = frames;
      last_count = now;
    }
  }
}

// --- The game's window ------------------------------------------------------------------------

HWND FindGameWindow(uint32_t pid) {
  struct Search {
    uint32_t pid;
    HWND best = nullptr;
    long area = 0;
  } search{pid};
  EnumWindows(
      [](HWND w, LPARAM p) -> BOOL {
        auto* s = reinterpret_cast<Search*>(p);
        DWORD owner = 0;
        GetWindowThreadProcessId(w, &owner);
        if (owner != s->pid || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
        RECT r{};
        GetClientRect(w, &r);
        const long area = (r.right - r.left) * (r.bottom - r.top);
        if (area > s->area) {
          s->area = area;
          s->best = w;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.best;
}

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

struct Capture {
  HWND window = nullptr;
  wgc::GraphicsCaptureItem item{nullptr};
  wgc::Direct3D11CaptureFramePool pool{nullptr};
  wgc::GraphicsCaptureSession session{nullptr};
  winrt::Windows::Graphics::SizeInt32 size{};
  std::atomic<bool> closed{false};

  void Stop() {
    if (session) session.Close();
    if (pool) pool.Close();
    session = nullptr;
    pool = nullptr;
    item = nullptr;
    window = nullptr;
    closed = false;
  }
};

bool StartCapture(Capture& cap, HWND window, const wd3d::IDirect3DDevice& device) {
  cap.Stop();
  try {
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    winrt::check_hresult(interop->CreateForWindow(window, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                  winrt::put_abi(cap.item)));
    cap.size = cap.item.Size();
    cap.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        device, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cap.size);
    cap.session = cap.pool.CreateCaptureSession(cap.item);
    try {
      cap.session.IsCursorCaptureEnabled(false);
    } catch (...) {
    }
    try {
      cap.session.IsBorderRequired(false);  // Windows 11: no yellow frame round the game
    } catch (...) {
    }
    Capture* p = &cap;
    cap.item.Closed([p](auto&&, auto&&) { p->closed = true; });
    cap.session.StartCapture();
    cap.window = window;
    return true;
  } catch (const winrt::hresult_error& e) {
    HubLog("co-op host: can't capture the game's window: " + winrt::to_string(e.message()));
  } catch (...) {
    HubLog("co-op host: can't capture the game's window");
  }
  cap.Stop();
  return false;
}

void VideoLoop(Host& h) {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  MFStartup(MF_VERSION, MFSTARTUP_LITE);
  {
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()))) {
      HubLog("co-op host: no Direct3D 11 device for the capture");
      SetStatus(h, State::kFailed, "This PC can't capture the game's window (no Direct3D 11).");
      MFShutdown();
      return;
    }
    wd3d::IDirect3DDevice d3d{nullptr};
    {
      winrt::com_ptr<::IInspectable> inspectable;
      auto dxgi = device.as<IDXGIDevice>();
      if (SUCCEEDED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()))) {
        d3d = inspectable.as<wd3d::IDirect3DDevice>();
      }
    }
    Capture cap;
    Encoder encoder;
    bool encoder_ready = false;
    winrt::com_ptr<ID3D11Texture2D> staging;
    D3D11_TEXTURE2D_DESC staging_desc{};
    std::vector<uint8_t> nv12;
    uint64_t next = NowMs();
    uint64_t last_window_look = 0;

    while (!h.stop) {
      const uint32_t pid = g_game_pid;
      if (!Guest(h) || !pid || !d3d) {
        if (cap.window) cap.Stop();
        h.game_window = false;
        Sleep(100);
        continue;
      }
      // The game's window: found again when it went (a new game) or every few seconds anyway.
      const uint64_t now = NowMs();
      if (!cap.window || cap.closed || !IsWindow(cap.window) || now - last_window_look > 3000) {
        last_window_look = now;
        HWND w = FindGameWindow(pid);
        if (w && (w != cap.window || cap.closed)) {
          if (StartCapture(cap, w, d3d)) {
            HubLog("co-op host: capturing the game's window");
            h.want_key_frame = true;
          }
        } else if (!w && cap.window) {
          cap.Stop();
        }
        h.game_window = cap.window != nullptr;
      }
      if (!cap.window) {
        Sleep(100);
        continue;
      }
      if (!encoder_ready) {
        encoder_ready = encoder.Init(6'000'000);
        if (!encoder_ready) {
          HubLog("co-op host: Windows' H.264 encoder isn't there (a Windows N edition without its media features?)");
          SetStatus(h, State::kFailed,
                    "Windows' H.264 encoder is missing. On a Windows N edition, install the Media Feature Pack.");
          break;
        }
      }
      // 30 pictures a second at most.
      if (now < next) {
        Sleep(DWORD(std::min<uint64_t>(next - now, 5)));
        continue;
      }
      next = std::max(next + 1000 / kVideoFps, now);

      bool fresh = false;
      try {
        // The newest picture the game drew since the last look (older ones are skipped).
        wgc::Direct3D11CaptureFrame frame{nullptr};
        for (auto f = cap.pool.TryGetNextFrame(); f; f = cap.pool.TryGetNextFrame()) {
          if (frame) frame.Close();
          frame = f;
        }
        if (frame) {
          const auto content = frame.ContentSize();
          if (content.Width != cap.size.Width || content.Height != cap.size.Height) {
            // The window changed size: the pool follows, this picture is skipped.
            cap.size = content;
            cap.pool.Recreate(d3d, winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                              cap.size);
            frame.Close();
            continue;
          }
          auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
          winrt::com_ptr<ID3D11Texture2D> texture;
          winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
          D3D11_TEXTURE2D_DESC desc{};
          texture->GetDesc(&desc);
          if (!staging || staging_desc.Width != desc.Width || staging_desc.Height != desc.Height) {
            staging = nullptr;
            staging_desc = desc;
            staging_desc.Usage = D3D11_USAGE_STAGING;
            staging_desc.BindFlags = 0;
            staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            staging_desc.MiscFlags = 0;
            staging_desc.MipLevels = 1;
            staging_desc.ArraySize = 1;
            staging_desc.SampleDesc = {1, 0};
            device->CreateTexture2D(&staging_desc, nullptr, staging.put());
          }
          if (staging) {
            context->CopyResource(staging.get(), texture.get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
              const int w = std::min<int>(content.Width, int(desc.Width));
              const int hgt = std::min<int>(content.Height, int(desc.Height));
              BgraToNv12(static_cast<const uint8_t*>(mapped.pData), int(mapped.RowPitch), w, hgt, nv12);
              context->Unmap(staging.get(), 0);
              fresh = true;
            }
          }
          frame.Close();
        }
      } catch (...) {
        cap.Stop();
        continue;
      }
      // Nothing new drawn: nothing sent, unless the guest waits for a key frame.
      if (nv12.empty() || (!fresh && !h.want_key_frame)) continue;
      auto c = Guest(h);
      if (!c) continue;
      const bool key = h.want_key_frame.exchange(false);
      static uint32_t number = 0;
      const bool ok = encoder.Encode(nv12, key, [&](const uint8_t* data, size_t size, bool is_key) {
        std::vector<uint8_t> msg;
        msg.reserve(size + 5);
        Put32(msg, number++);
        msg.push_back(is_key ? 1 : 0);
        msg.insert(msg.end(), data, data + size);
        // Blocks while the connection is slow: then fewer pictures go, none lost.
        c->Send(kVideo, msg);
        ++h.frames_sent;
      });
      if (!ok) {
        HubLog("co-op host: the encoder failed; starting it again");
        encoder_ready = false;
        h.want_key_frame = true;
      }
    }
    cap.Stop();
  }
  MFShutdown();
}

// --- The game's sound -------------------------------------------------------------------------

class ActivateHandler
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
 public:
  ActivateHandler() { done_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
  ~ActivateHandler() override { CloseHandle(done_); }
  STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation*) override {
    SetEvent(done_);
    return S_OK;
  }
  HANDLE done_;
};

// Only the game's sound (and its child processes'), not Discord or music: Windows 10 2004 and
// newer. The whole PC's sound where that isn't there.
IAudioClient* GameSoundClient(uint32_t pid, bool& whole_pc) {
  whole_pc = false;
  AUDIOCLIENT_ACTIVATION_PARAMS params{};
  params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
  params.ProcessLoopbackParams.TargetProcessId = pid;
  params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
  PROPVARIANT activate{};
  activate.vt = VT_BLOB;
  activate.blob.cbSize = sizeof(params);
  activate.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
  auto handler = Microsoft::WRL::Make<ActivateHandler>();
  IActivateAudioInterfaceAsyncOperation* op = nullptr;
  IAudioClient* client = nullptr;
  if (SUCCEEDED(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &activate,
                                            handler.Get(), &op))) {
    if (WaitForSingleObject(handler->done_, 5000) == WAIT_OBJECT_0) {
      HRESULT hr = E_FAIL;
      IUnknown* unknown = nullptr;
      if (SUCCEEDED(op->GetActivateResult(&hr, &unknown)) && SUCCEEDED(hr) && unknown) {
        unknown->QueryInterface(IID_PPV_ARGS(&client));
      }
      if (unknown) unknown->Release();
    }
    op->Release();
  }
  if (client) return client;
  // The whole PC's sound: the default speakers' loopback.
  IMMDeviceEnumerator* devices = nullptr;
  IMMDevice* speakers = nullptr;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
      SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &speakers))) {
    speakers->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
    whole_pc = client != nullptr;
  }
  if (speakers) speakers->Release();
  if (devices) devices->Release();
  return client;
}

void AudioLoop(Host& h) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  while (!h.stop) {
    const uint32_t pid = g_game_pid;
    if (!pid || !Guest(h)) {
      h.game_sound = false;
      Sleep(250);
      continue;
    }
    bool whole_pc = false;
    IAudioClient* client = GameSoundClient(pid, whole_pc);
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = kAudioChannels;
    format.nSamplesPerSec = kAudioRate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = format.nChannels * format.wBitsPerSample / 8;
    format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
    IAudioCaptureClient* capture = nullptr;
    const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    // Event callbacks don't come for the whole PC's loopback on older Windows: there, polled.
    const DWORD used_flags = whole_pc ? (flags & ~DWORD(AUDCLNT_STREAMFLAGS_EVENTCALLBACK)) : flags;
    if (!client || FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, used_flags, 2'000'000, 0, &format, nullptr)) ||
        (!whole_pc && FAILED(client->SetEventHandle(ready))) ||
        FAILED(client->GetService(IID_PPV_ARGS(&capture))) || FAILED(client->Start())) {
      if (capture) capture->Release();
      if (client) client->Release();
      HubLog("co-op host: can't capture the game's sound");
      h.game_sound = false;
      for (int i = 0; i < 40 && !h.stop && g_game_pid == pid; ++i) Sleep(250);  // tried again in 10 s
      continue;
    }
    HubLog(whole_pc ? "co-op host: sending the whole PC's sound (this Windows can't take one program's)"
                    : "co-op host: sending the game's sound");
    h.game_sound = true;
    std::vector<uint8_t> chunk;
    while (!h.stop && g_game_pid == pid) {
      if (whole_pc) {
        Sleep(10);
      } else {
        WaitForSingleObject(ready, 100);
      }
      auto c = Guest(h);
      if (!c) break;
      UINT32 packet = 0;
      while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD buffer_flags = 0;
        if (FAILED(capture->GetBuffer(&data, &frames, &buffer_flags, nullptr, nullptr))) break;
        const size_t bytes = size_t(frames) * format.nBlockAlign;
        if (buffer_flags & AUDCLNT_BUFFERFLAGS_SILENT) {
          chunk.insert(chunk.end(), bytes, 0);
        } else {
          chunk.insert(chunk.end(), data, data + bytes);
        }
        capture->ReleaseBuffer(frames);
      }
      // About 10 ms a message.
      if (chunk.size() >= size_t(kAudioRate / 100) * format.nBlockAlign) {
        c->Send(kAudio, chunk);
        chunk.clear();
      }
    }
    client->Stop();
    capture->Release();
    client->Release();
    h.game_sound = false;
  }
  CloseHandle(ready);
  CoUninitialize();
}

// The router asked to open the port (UPnP), else a STUN server asked for this PC's address as the
// internet sees it (Fin's choice, 2026-12-14: only as the fallback), then the join code: the
// internet address, IPv6 (no router in the way, only firewalls: UDP, which they let back in), the
// home network's for a friend in the same house.
void RouterLoop(Host& h) {
  PortMapping m = OpenPort(h.port, "TCP");
  PortMapping mu;
  if (m.ok) mu = OpenPort(h.port, "UDP");
  HubLog("co-op host: router: " + m.message + (m.external_ip.empty() ? "" : " (internet address known)"));
  JoinTarget target;
  target.key = h.key;
  const bool public_ok = m.ok && !m.external_ip.empty() && !IsPrivateIpv4(m.external_ip);
  std::string router = m.message;
  if (public_ok) {
    target.endpoints.push_back({m.external_ip, h.port, false});
    if (mu.ok) target.endpoints.push_back({m.external_ip, h.port, true});
  } else if (h.udp) {
    const std::string seen = h.udp->Stun(3000);
    sockaddr_storage a{};
    if (!seen.empty() && ParseEndpoint(seen, h.port, a)) {
      const std::string ip = seen.substr(0, seen.rfind(':'));
      const uint16_t port = uint16_t(std::atoi(seen.c_str() + seen.rfind(':') + 1));
      target.endpoints.push_back({ip, port, true});
      HubLog("co-op host: STUN: this PC's internet address found");
      router = "No UPnP on the router. Your friend may need to send you a reply code.";
    } else {
      HubLog("co-op host: STUN: no answer");
      router = "No UPnP on the router and no answer from the STUN server: only a friend on your network or on IPv6 "
               "can join.";
    }
  }
  int v6 = 0, v4 = 0;
  for (const auto& a : LocalAddresses()) {
    if (a.find(':') != std::string::npos) {
      if (v6++ < 2) target.endpoints.push_back({a, h.port, true});
    } else if (v4++ < 2) {
      target.endpoints.push_back({a, h.port, false});
      // The home network's first address over UDP too: the same house through a router that
      // won't take its own internet address back in (a test on one PC, 2026-12-14).
      if (v4 == 1) target.endpoints.push_back({a, h.port, true});
    }
  }
  const std::string code = MakeJoinCode(target);
  std::lock_guard lock(h.mutex);
  h.mapping = m;
  h.udp_mapping = mu;
  h.status.router = public_ok ? m.message : router;
  h.status.join_code = code;
}

}  // namespace

bool StartHost(uint16_t port, const std::string& key, std::string& error) {
  std::lock_guard lock(g_host_mutex);
  if (g_host) return true;
  if (!StartSockets()) {
    error = "Windows' network sockets didn't start.";
    return false;
  }
  auto h = std::make_unique<Host>();
  h->key = key;
  h->port = port;
  h->listener = Listen(port, error);
  if (h->listener == INVALID_SOCKET) return false;
  // The same port over UDP: a guest whose way in is hole punching comes this way. Its first
  // message, a Hello from an address without a connection, makes one (one guest at a time).
  std::string udp_error;
  h->udp = UdpPort::Open(port, udp_error);
  if (!h->udp) HubLog("co-op host: no UDP: " + udp_error);
  if (h->udp) {
    Host* hp = h.get();
    std::weak_ptr<UdpPort> weak = h->udp;
    h->udp->SetStrangerHandler([hp, weak](const sockaddr_storage& from) {
      if (Guest(*hp)) return;
      if (auto port = weak.lock()) Offer(*hp, port->Connect(from));
    });
  }
  if (!h->block.Open()) {
    closesocket(h->listener);
    error = "The network pad couldn't be set up (is another Core of Light hosting?).";
    return false;
  }
  h->block.Write(Pad{}, false);
  h->status.state = State::kWaiting;
  h->status.message = "Waiting for your friend to join.";
  Host* p = h.get();
  h->accept_thread = std::thread([p] { TcpAcceptLoop(*p); });
  h->pad_thread = std::thread([p] { PadLoop(*p); });
  h->video_thread = std::thread([p] { VideoLoop(*p); });
  h->audio_thread = std::thread([p] { AudioLoop(*p); });
  h->serve_thread = std::thread([p] { ServeLoop(*p); });
  h->router_thread = std::thread([p] { RouterLoop(*p); });
  g_host = std::move(h);
  HubLog("co-op host: hosting on port " + std::to_string(port));
  return true;
}

void StopHost() {
  std::lock_guard lock(g_host_mutex);
  if (!g_host) return;
  Host& h = *g_host;
  h.stop = true;
  closesocket(h.listener);  // a blocked accept returns
  if (auto c = Guest(h)) c->Close();
  {
    std::lock_guard lock2(h.incoming_mutex);
    for (auto& c : h.incoming) c->Close();
    h.incoming.clear();
  }
  for (std::thread* t : {&h.accept_thread, &h.serve_thread, &h.pad_thread, &h.video_thread, &h.audio_thread,
                         &h.router_thread}) {
    if (t->joinable()) t->join();
  }
  if (h.udp) h.udp->Close();
  ClosePort(h.mapping);
  ClosePort(h.udp_mapping);
  g_host.reset();
  HubLog("co-op host: stopped");
}

bool HostRunning() {
  std::lock_guard lock(g_host_mutex);
  return g_host != nullptr;
}

Status HostStatus() {
  std::lock_guard lock(g_host_mutex);
  if (!g_host) return {};
  std::lock_guard lock2(g_host->mutex);
  Status s = g_host->status;
  s.game_window = g_host->game_window;
  s.game_sound = g_host->game_sound;
  return s;
}

void SetGameProcess(uint32_t pid) { g_game_pid = pid; }

bool HostTakeReply(const std::string& code, std::string& error) {
  JoinTarget reply;
  if (!ParseJoinCode(code, reply, kReplyPrefix)) {
    error = code.find(kJoinPrefix) != std::string::npos ? "That is your own join code: paste your friend's reply code (SKR-...)."
                                                          : "That reply code is cut short or mistyped. Copy it again.";
    return false;
  }
  std::lock_guard lock(g_host_mutex);
  if (!g_host || !g_host->udp) {
    error = "Not hosting.";
    return false;
  }
  std::vector<sockaddr_storage> to;
  for (const auto& e : reply.endpoints) {
    sockaddr_storage a{};
    const std::string text = e.address.find(':') != std::string::npos ? "[" + e.address + "]" : e.address;
    if (e.udp && ParseEndpoint(text + ":" + std::to_string(e.port), e.port, a)) to.push_back(a);
  }
  if (to.empty()) {
    error = "That reply code has no address in it.";
    return false;
  }
  g_host->udp->Punch(to, 30000);
  HubLog("co-op host: reply code taken, opening the way to the guest");
  return true;
}

}  // namespace coreoflight::coop

#else  // !_WIN32

namespace coreoflight::coop {
bool StartHost(uint16_t, const std::string&, std::string& error) {
  error = "Online co-op runs on Windows only for now.";
  return false;
}
void StopHost() {}
bool HostRunning() { return false; }
Status HostStatus() { return {}; }
void SetGameProcess(uint32_t) {}
bool HostTakeReply(const std::string&, std::string& error) {
  error = "Online co-op runs on Windows only for now.";
  return false;
}
}  // namespace coreoflight::coop

#endif
