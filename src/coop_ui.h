#pragma once

// "Play together" (L2 / N on the main screen): online co-op's page (coop/coop.h). Host: start
// hosting, show the key and this PC's addresses. Join: type the host's address and key; while
// joined the page becomes the host's game, full screen, and the guest's controller plays.

#include <cstdint>
#include <string>
#include <vector>

struct ImFont;
#ifdef _WIN32
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;
#endif

namespace coreoflight {

class CoopScreen {
 public:
  void Init(ImFont* regular, ImFont* bold);
  void Open();
  bool is_open() const { return open_; }
  // Joined to a host: the page is the host's game.
  static bool streaming();
  void Draw(float width, float height);
  ~CoopScreen();

 private:
  void DrawPage(float u);
  void DrawStream(float width, float height, float u);
  bool UploadPicture();

  ImFont* regular_ = nullptr;
  ImFont* bold_ = nullptr;
  bool open_ = false;
  std::string host_key_;
  std::vector<std::string> addresses_;
  char port_[8] = "47920";
  char address_[256] = "";  // a join code, or an address typed by hand
  char key_[24] = "";
  std::string error_;
  char reply_[256] = "";     // host: the guest's reply code
  std::string reply_note_;
  double overlay_until_ = 0;  // the stream's top line shows until then (and while Tab is held)

  uint64_t seen_ = 0;
  std::vector<uint8_t> rgba_;
#ifdef _WIN32
  ID3D11Texture2D* texture_ = nullptr;
  ID3D11ShaderResourceView* view_ = nullptr;
#endif
  bool have_picture_ = false;
};

}  // namespace coreoflight
