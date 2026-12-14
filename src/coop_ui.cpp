// "Play together": online co-op's page and the guest's full-screen picture (coop_ui.h).

#include "coop_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "coop/coop.h"
#include "imgui.h"
#include "textures.h"

#ifdef _WIN32
#include <windows.h>
#include <d3d11.h>
#endif

namespace coreoflight {

namespace {
const ImVec4 kGoldText{1.0f, 0.8f, 0.25f, 1.0f};
const ImVec4 kDimText{0.7f, 0.75f, 0.85f, 1.0f};
const ImVec4 kBadText{1.0f, 0.45f, 0.4f, 1.0f};
const ImVec4 kGoodText{0.55f, 0.9f, 0.55f, 1.0f};

const char* StateWord(coop::State s) {
  switch (s) {
    case coop::State::kOff: return "Off";
    case coop::State::kWaiting: return "Waiting";
    case coop::State::kConnecting: return "Connecting";
    case coop::State::kConnected: return "Connected";
    case coop::State::kFailed: return "Stopped";
  }
  return "";
}

void Numbers(const coop::Status& s) {
  if (s.state != coop::State::kConnected) return;
  ImGui::TextColored(kDimText, "%d pictures a second, %.1f Mbit/s, ping %s", s.fps, s.kbps / 1000.0,
                     s.ping_ms >= 0 ? (std::to_string(s.ping_ms) + " ms").c_str() : "-");
}
}  // namespace

CoopScreen::~CoopScreen() {
#ifdef _WIN32
  if (view_) view_->Release();
  if (texture_) texture_->Release();
#endif
}

bool CoopScreen::streaming() {
  return coop::GuestRunning() && coop::GuestStatus().state == coop::State::kConnected;
}

void CoopScreen::Init(ImFont* regular, ImFont* bold) {
  regular_ = regular;
  bold_ = bold;
}

void CoopScreen::Open() {
  open_ = true;
  error_.clear();
  addresses_ = coop::LocalAddresses();
  if (host_key_.empty()) host_key_ = coop::MakeKey();
}

bool CoopScreen::UploadPicture() {
#ifdef _WIN32
  ID3D11Device* device = TextureDevice();
  if (!device) return false;
  if (!texture_) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = coop::kVideoWidth;
    desc.Height = coop::kVideoHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture_))) return false;
    if (FAILED(device->CreateShaderResourceView(texture_, nullptr, &view_))) return false;
  }
  if (coop::TakeFrame(seen_, rgba_)) {
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    context->UpdateSubresource(texture_, 0, nullptr, rgba_.data(), coop::kVideoWidth * 4, 0);
    context->Release();
    have_picture_ = true;
  }
  return have_picture_;
#else
  return false;
#endif
}

void CoopScreen::Draw(float width, float height) {
  const float u = std::max(0.75f, std::min(width / 1280.0f, height / 720.0f));
  const coop::Status guest = coop::GuestStatus();
  if (coop::GuestRunning() && guest.state == coop::State::kConnected) {
    DrawStream(width, height, u);
    return;
  }
  have_picture_ = false;
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize({width, height});
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.18f, 1.0f));
  ImGui::Begin("Play together", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);
  ImGui::PushFont(regular_, 18 * u);
  const bool typing = ImGui::GetIO().WantTextInput;
  if (!typing && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))) {
    open_ = false;
  }
  DrawPage(u);
  ImGui::PopFont();
  ImGui::End();
  ImGui::PopStyleColor();
}

void CoopScreen::DrawPage(float u) {
  ImGui::PushFont(bold_, 26 * u);
  ImGui::TextColored(kGoldText, "PLAY TOGETHER");
  ImGui::PopFont();
  ImGui::TextColored(kDimText,
                     "Online co-op over the internet: one of you hosts the game, the other joins and plays as player 2.");
  ImGui::Separator();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float bottom = ImGui::GetFrameHeightWithSpacing() * 1.4f;

  // --- Host ---
  ImGui::BeginChild("host", {avail.x * 0.5f - 4 * u, avail.y - bottom}, ImGuiChildFlags_Borders);
  ImGui::PushFont(bold_, 21 * u);
  ImGui::TextUnformatted("Host (you have the game)");
  ImGui::PopFont();
  const bool hosting = coop::HostRunning();
  const coop::Status host = coop::HostStatus();
  if (!hosting) {
    reply_note_.clear();
    ImGui::TextWrapped("Start hosting, then start a game as usual. Your friend sees and hears it and plays with "
                       "their own controller as player 2.");
    ImGui::SetNextItemWidth(110 * u);
    ImGui::InputText("Port", port_, sizeof(port_), ImGuiInputTextFlags_CharsDecimal);
    if (ImGui::Button("Start hosting")) {
      const int port = std::atoi(port_);
      std::string error;
      coop::StopGuest();
      if (port <= 0 || port > 65535) {
        error_ = "The port must be a number from 1 to 65535.";
      } else if (!coop::StartHost(uint16_t(port), host_key_, error)) {
        error_ = error;
      } else {
        error_.clear();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("New key")) host_key_ = coop::MakeKey();
  } else {
    ImGui::TextColored(host.state == coop::State::kFailed ? kBadText : kGoodText, "%s: %s", StateWord(host.state),
                       host.message.c_str());
    if (!host.peer.empty()) ImGui::TextColored(kDimText, "Friend: %s", host.peer.c_str());
    if (host.state == coop::State::kConnected) {
      ImGui::TextColored(host.game_window ? kGoodText : kDimText, "%s",
                         host.game_window ? "Sending the game's picture." : "No game running: start one.");
      ImGui::TextColored(host.game_sound ? kGoodText : kDimText, "%s",
                         host.game_sound ? "Sending the game's sound." : "No game sound yet.");
      Numbers(host);
    }
    if (ImGui::Button("Stop hosting")) coop::StopHost();
    ImGui::TextColored(kDimText, "Hosting goes on while you play. Come back here to stop it.");
  }
  if (hosting) {
    ImGui::Spacing();
    if (host.join_code.empty()) {
      ImGui::TextColored(kDimText, "Asking your router to open the port...");
    } else {
      ImGui::TextColored(host.router.rfind("Port ", 0) == 0 ? kGoodText : kBadText, "Router: %s", host.router.c_str());
      ImGui::TextUnformatted("Send your friend this join code:");
      ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
      ImGui::PushFont(bold_, 19 * u);
      ImGui::TextColored(kGoldText, "%s", host.join_code.c_str());
      ImGui::PopFont();
      ImGui::PopTextWrapPos();
      if (ImGui::Button("Copy join code")) ImGui::SetClipboardText(host.join_code.c_str());
      if (host.router.rfind("Port ", 0) != 0 && host.state != coop::State::kConnected) {
        ImGui::Spacing();
        ImGui::TextWrapped("If your friend's Core of Light shows a reply code (SKR-...), paste it here:");
        ImGui::SetNextItemWidth(-90 * u);
        ImGui::InputTextWithHint("##reply", "SKR-...", reply_, sizeof(reply_));
        ImGui::SameLine();
        if (ImGui::Button("Let in")) {
          std::string error;
          if (!reply_[0]) {
            if (const char* clip = ImGui::GetClipboardText()) std::snprintf(reply_, sizeof(reply_), "%s", clip);
          }
          if (coop::HostTakeReply(reply_, error)) {
            error_.clear();
            reply_note_ = "Opening the way to your friend for half a minute...";
          } else {
            error_ = error;
          }
        }
        if (!reply_note_.empty()) ImGui::TextColored(kDimText, "%s", reply_note_.c_str());
      }
    }
    ImGui::TextColored(kDimText, "Windows may ask once whether Core of Light may use the network: allow it.");
  }
  ImGui::EndChild();

  ImGui::SameLine();

  // --- Join ---
  ImGui::BeginChild("join", {0, avail.y - bottom}, ImGuiChildFlags_Borders);
  ImGui::PushFont(bold_, 21 * u);
  ImGui::TextUnformatted("Join (your friend has the game)");
  ImGui::PopFont();
  ImGui::TextWrapped("You don't need the game or a disc. Paste the join code your friend's Core of Light shows.");
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##code", "SKY-...", address_, sizeof(address_));
  if (ImGui::SmallButton("Paste")) {
    if (const char* clip = ImGui::GetClipboardText()) std::snprintf(address_, sizeof(address_), "%s", clip);
  }
  // An address and key by hand (a port forwarded to a known address) still works.
  const bool by_hand = address_[0] != 0 && std::string(address_).find("SKY-") == std::string::npos &&
                       std::string(address_).find("sky-") == std::string::npos;
  if (by_hand) {
    ImGui::SetNextItemWidth(160 * u);
    ImGui::InputText("Key", key_, sizeof(key_), ImGuiInputTextFlags_CharsUppercase);
  }
  const coop::Status guest = coop::GuestStatus();
  const bool connecting = coop::GuestRunning() && guest.state == coop::State::kConnecting;
  if (connecting) {
    ImGui::TextWrapped("%s", guest.message.c_str());
    if (!guest.reply_code.empty()) {
      ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
      ImGui::PushFont(bold_, 19 * u);
      ImGui::TextColored(kGoldText, "%s", guest.reply_code.c_str());
      ImGui::PopFont();
      ImGui::PopTextWrapPos();
      if (ImGui::Button("Copy reply code")) ImGui::SetClipboardText(guest.reply_code.c_str());
      ImGui::SameLine();
    }
    if (ImGui::Button("Cancel")) coop::StopGuest();
  } else {
    if (ImGui::Button("Join")) {
      std::string error;
      coop::StopHost();
      if (!coop::StartGuest(address_, uint16_t(std::atoi(port_) > 0 ? std::atoi(port_) : coop::kDefaultPort), key_,
                            error)) {
        error_ = error;
      } else {
        error_.clear();
        overlay_until_ = ImGui::GetTime() + 8.0;
      }
    }
    if (coop::GuestRunning() && guest.state == coop::State::kFailed) {
      ImGui::TextColored(kBadText, "%s", guest.message.c_str());
    }
  }
  ImGui::Spacing();
  ImGui::TextWrapped("While you play: your first controller plays as player 2. The game ignores it until a level "
                     "has started. Esc leaves.");
  ImGui::EndChild();

  if (!error_.empty()) {
    ImGui::TextColored(kBadText, "%s", error_.c_str());
  } else {
    ImGui::TextColored(kDimText, "Esc / B goes back.");
  }
}

void CoopScreen::DrawStream(float width, float height, float u) {
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize({width, height});
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 1));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
  ImGui::Begin("Play together stream", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav);
  ImGui::PushFont(regular_, 17 * u);
  const coop::Status s = coop::GuestStatus();
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    coop::StopGuest();
    error_.clear();
  }
  const ImGuiIO& io = ImGui::GetIO();
  if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) overlay_until_ = std::max(overlay_until_, ImGui::GetTime() + 3.0);
  if (UploadPicture()) {
#ifdef _WIN32
    const float scale = std::min(width / coop::kVideoWidth, height / coop::kVideoHeight);
    const ImVec2 size{coop::kVideoWidth * scale, coop::kVideoHeight * scale};
    ImGui::SetCursorPos({(width - size.x) / 2, (height - size.y) / 2});
    ImGui::Image(ImTextureID(uintptr_t(view_)), size);
#endif
  } else {
    ImGui::SetCursorPos({width * 0.5f - 220 * u, height * 0.5f});
    ImGui::TextColored(kDimText, "%s", s.message.c_str());
  }
  if (ImGui::GetTime() < overlay_until_ || ImGui::IsKeyDown(ImGuiKey_Tab)) {
    ImGui::SetCursorPos({12 * u, 8 * u});
    ImGui::TextColored(kGoldText, "Playing with %s. Esc leaves.", s.peer.c_str());
    ImGui::SetCursorPosX(12 * u);
    Numbers(s);
  }
  ImGui::PopFont();
  ImGui::End();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
}

}  // namespace coreoflight
