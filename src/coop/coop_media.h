#pragma once

// Picture and sound for online co-op (coop.h): the H.264 encoder and decoder (Windows' own Media
// Foundation ones) and the colour conversions around them. Internal to src/coop; Windows only.

#ifdef _WIN32

#include <cstdint>
#include <functional>
#include <vector>

struct IMFTransform;
struct ICodecAPI;

namespace coreoflight::coop {

// BGRA (`pitch` bytes a row) scaled to fit kVideoWidth x kVideoHeight, black bars around, as NV12
// (BT.601, limited range).
void BgraToNv12(const uint8_t* bgra, int pitch, int width, int height, std::vector<uint8_t>& nv12);
// NV12 (`pitch` bytes a row of Y, the UV rows `uv_offset` bytes in) to kVideoWidth x kVideoHeight RGBA.
void Nv12ToRgba(const uint8_t* nv12, int pitch, size_t uv_offset, std::vector<uint8_t>& rgba);

// One H.264 stream out of NV12 pictures: low latency, constant bit rate, a key frame every 2 s
// and on request. COM and Media Foundation must be started on the calling thread.
class Encoder {
 public:
  ~Encoder();
  bool Init(int bitrate);
  // `out` gets each piece the encoder gives (Annex B), with whether it is a key frame.
  bool Encode(const std::vector<uint8_t>& nv12, bool key_frame,
              const std::function<void(const uint8_t*, size_t, bool)>& out);

 private:
  void Release();
  IMFTransform* mft_ = nullptr;
  ICodecAPI* codec_ = nullptr;
  std::vector<uint8_t> sequence_header_;  // SPS + PPS, put before a key frame that lacks them
  int64_t frame_ = 0;
  uint32_t output_size_ = 0;
};

// The other end: H.264 pieces in, RGBA pictures out.
class Decoder {
 public:
  ~Decoder();
  bool Init();
  // false: the decoder couldn't take it (ask for a key frame).
  bool Decode(const uint8_t* data, size_t size, const std::function<void(const std::vector<uint8_t>&)>& picture);

 private:
  bool PickOutputType();
  void Release();
  IMFTransform* mft_ = nullptr;
  int64_t frame_ = 0;
  uint32_t output_size_ = 0;
  int pitch_ = 0;
  int height_ = 0;  // the decoded picture's height, for where the UV rows begin
  std::vector<uint8_t> rgba_;
};

}  // namespace coreoflight::coop

#endif
