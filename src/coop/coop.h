#pragma once

// Online co-op, first version (docs/online-coop.md, "First version"): two PCs, one connection.
//
// The host runs the game as usual. Core of Light on the host captures the game's window and its
// sound, encodes the picture as H.264 with Windows' own encoder and sends both to the guest. The
// guest's controller comes back and goes into the games' network pad (skylanders-portal
// network_pad.h, the shared block "Local\SkylandersNetworkPad"), so the game sees a second local
// player. The guest needs only Core of Light: no game, no disc.
//
// One TCP connection, host listening; a key the host shows proves the guest may join (nothing but
// the handshake is read before that). The stream itself is not encrypted in this version.
//
// Windows only for now; elsewhere Start* return an error. Every function is safe to call from the
// UI thread; the work runs on threads of its own, so a host keeps streaming while the launcher
// hides behind the game.

#include <cstdint>
#include <string>
#include <vector>

namespace coreoflight::coop {

constexpr uint16_t kDefaultPort = 47920;
// The stream's picture size: the game's window, scaled to fit, black bars where the shape differs.
constexpr int kVideoWidth = 1280;
constexpr int kVideoHeight = 720;
constexpr int kVideoFps = 30;
// The sound: 16-bit stereo at 48 kHz, sent as it is (1.5 Mbit/s).
constexpr int kAudioRate = 48000;
constexpr int kAudioChannels = 2;

enum class State { kOff, kWaiting, kConnecting, kConnected, kFailed };

struct Status {
  State state = State::kOff;
  std::string message;    // plain words for the screen: what is going on, or what went wrong
  std::string peer;       // the other side's address while connected
  bool game_window = false;  // host: the game's window is being captured
  bool game_sound = false;   // host: the game's sound is being captured
  int fps = 0;               // pictures a second, sent (host) or shown (guest)
  int kbps = 0;              // what goes over the connection, picture and sound
  int ping_ms = -1;
  // Host: the router (UPnP) and the code to send.
  std::string router;     // what the router said, plain words ("" while still asking)
  std::string join_code;  // "" until the router was asked
};

// A new key: 8 letters and digits that can't be mixed up (no 0/O, 1/I/L).
std::string MakeKey();
// This PC's addresses a friend could reach it on (LAN, IPv6, Tailscale / ZeroTier), best first.
std::vector<std::string> LocalAddresses();

// A join code: "SKY-" and letters holding the key, the port and the addresses a friend may reach the
// host on (its internet address from the router, IPv6, the home network's). One paste joins.
struct JoinTarget {
  std::vector<std::string> addresses;
  uint16_t port = kDefaultPort;
  std::string key;
};
std::string MakeJoinCode(const JoinTarget& target);
bool ParseJoinCode(const std::string& code, JoinTarget& out);

// --- Host -----------------------------------------------------------------------------------
bool StartHost(uint16_t port, const std::string& key, std::string& error);
void StopHost();
bool HostRunning();
Status HostStatus();
// The running game's process (main.cpp, when one starts; 0 when it ends): its window and its
// sound are what the host sends.
void SetGameProcess(uint32_t pid);

// --- Guest ----------------------------------------------------------------------------------
// `address` may be a join code (then `key` is ignored), a name, an IPv4 or an IPv6 address, with
// ":port" for another port than `port`.
bool StartGuest(const std::string& address, uint16_t port, const std::string& key, std::string& error);
void StopGuest();
bool GuestRunning();
Status GuestStatus();
// The newest picture if it is newer than `seen` (then `seen` becomes its number): kVideoWidth x
// kVideoHeight RGBA rows into `rgba`.
bool TakeFrame(uint64_t& seen, std::vector<uint8_t>& rgba);
// Which of the guest's controllers plays (an XInput slot, 0-3; -1 = the first connected one).
void SetGuestPad(int slot);

}  // namespace coreoflight::coop
