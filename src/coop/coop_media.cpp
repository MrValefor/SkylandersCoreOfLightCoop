// H.264 through Media Foundation and the colour conversions for online co-op (coop_media.h).

#ifdef _WIN32

#include "coop/coop_media.h"
#include "coop/coop.h"

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <cstring>
// The codec property GUIDs defined here (DECLSPEC_SELECTANY, so other files may do the same).
#include <initguid.h>
#include <codecapi.h>

namespace coreoflight::coop {

namespace {

constexpr int W = kVideoWidth;
constexpr int H = kVideoHeight;
constexpr int64_t kFrameTime = 10'000'000 / kVideoFps;  // 100 ns units

template <typename T>
void SafeRelease(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

inline uint8_t Clamp(int v) { return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v); }

bool SetVideoType(IMFMediaType* type, const GUID& subtype) {
  return SUCCEEDED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) &&
         SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, subtype)) &&
         SUCCEEDED(MFSetAttributeSize(type, MF_MT_FRAME_SIZE, W, H)) &&
         SUCCEEDED(MFSetAttributeRatio(type, MF_MT_FRAME_RATE, kVideoFps, 1)) &&
         SUCCEEDED(MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) &&
         SUCCEEDED(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
}

void SetBool(ICodecAPI* codec, const GUID& what, bool on) {
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_BOOL;
  v.boolVal = on ? VARIANT_TRUE : VARIANT_FALSE;
  codec->SetValue(&what, &v);
}

HRESULT SetUint(ICodecAPI* codec, const GUID& what, uint32_t value) {
  VARIANT v;
  VariantInit(&v);
  v.vt = VT_UI4;
  v.ulVal = value;
  return codec->SetValue(&what, &v);
}

// Whether an Annex B piece holds a sequence parameter set (NAL type 7).
bool HasSps(const uint8_t* p, size_t n) {
  for (size_t i = 0; i + 3 < n; ++i) {
    if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && (p[i + 3] & 0x1F) == 7) return true;
  }
  return false;
}

// A sample with one memory buffer of `size` bytes.
IMFSample* NewSample(DWORD size) {
  IMFSample* sample = nullptr;
  IMFMediaBuffer* buffer = nullptr;
  if (FAILED(MFCreateSample(&sample))) return nullptr;
  if (FAILED(MFCreateMemoryBuffer(size, &buffer))) {
    sample->Release();
    return nullptr;
  }
  sample->AddBuffer(buffer);
  buffer->Release();
  return sample;
}

}  // namespace

void BgraToNv12(const uint8_t* bgra, int pitch, int width, int height, std::vector<uint8_t>& nv12) {
  nv12.assign(size_t(W) * H * 3 / 2, 0);
  std::fill(nv12.begin(), nv12.begin() + size_t(W) * H, uint8_t(16));       // black
  std::fill(nv12.begin() + size_t(W) * H, nv12.end(), uint8_t(128));
  if (width <= 0 || height <= 0) return;
  // The picture's place: as big as fits, even edges for the half-size colour rows.
  int dw = W, dh = int(int64_t(height) * W / width);
  if (dh > H) {
    dh = H;
    dw = int(int64_t(width) * H / height);
  }
  dw &= ~1;
  dh &= ~1;
  const int dx = ((W - dw) / 2) & ~1, dy = ((H - dh) / 2) & ~1;
  // Two rows of RGB at a time (bilinear from the source), then Y for both and UV from the 2x2.
  std::vector<int> rgb(size_t(dw) * 2 * 3);
  const int64_t step_x = (int64_t(width) << 16) / dw, step_y = (int64_t(height) << 16) / dh;
  uint8_t* y_plane = nv12.data();
  uint8_t* uv_plane = nv12.data() + size_t(W) * H;
  for (int row = 0; row < dh; row += 2) {
    for (int r = 0; r < 2; ++r) {
      int64_t sy = (row + r) * step_y + step_y / 2 - 0x8000;
      if (sy < 0) sy = 0;
      int y0 = int(sy >> 16);
      const int fy = int(sy & 0xFFFF) >> 8;
      if (y0 >= height - 1) y0 = height - 1;
      const int y1 = std::min(y0 + 1, height - 1);
      const uint8_t* line0 = bgra + size_t(y0) * pitch;
      const uint8_t* line1 = bgra + size_t(y1) * pitch;
      int* out = rgb.data() + size_t(r) * dw * 3;
      for (int col = 0; col < dw; ++col) {
        int64_t sx = col * step_x + step_x / 2 - 0x8000;
        if (sx < 0) sx = 0;
        int x0 = int(sx >> 16);
        const int fx = int(sx & 0xFFFF) >> 8;
        if (x0 >= width - 1) x0 = width - 1;
        const int x1 = std::min(x0 + 1, width - 1);
        for (int c = 0; c < 3; ++c) {  // B, G, R
          const int a = line0[x0 * 4 + c], b = line0[x1 * 4 + c];
          const int d = line1[x0 * 4 + c], e = line1[x1 * 4 + c];
          const int top = a * 256 + (b - a) * fx, bottom = d * 256 + (e - d) * fx;
          out[col * 3 + c] = (top * 256 + (bottom - top) * fy) >> 16;
        }
      }
    }
    for (int r = 0; r < 2; ++r) {
      const int* in = rgb.data() + size_t(r) * dw * 3;
      uint8_t* y = y_plane + size_t(dy + row + r) * W + dx;
      for (int col = 0; col < dw; ++col) {
        const int b = in[col * 3], g = in[col * 3 + 1], rr = in[col * 3 + 2];
        y[col] = Clamp(((66 * rr + 129 * g + 25 * b + 128) >> 8) + 16);
      }
    }
    uint8_t* uv = uv_plane + size_t((dy + row) / 2) * W + dx;
    for (int col = 0; col < dw; col += 2) {
      int b = 0, g = 0, rr = 0;
      for (int r = 0; r < 2; ++r) {
        for (int k = 0; k < 2; ++k) {
          const int* p = rgb.data() + (size_t(r) * dw + col + k) * 3;
          b += p[0];
          g += p[1];
          rr += p[2];
        }
      }
      b /= 4;
      g /= 4;
      rr /= 4;
      uv[col] = Clamp(((-38 * rr - 74 * g + 112 * b + 128) >> 8) + 128);
      uv[col + 1] = Clamp(((112 * rr - 94 * g - 18 * b + 128) >> 8) + 128);
    }
  }
}

void Nv12ToRgba(const uint8_t* nv12, int pitch, size_t uv_offset, std::vector<uint8_t>& rgba) {
  rgba.resize(size_t(W) * H * 4);
  for (int row = 0; row < H; ++row) {
    const uint8_t* y = nv12 + size_t(row) * pitch;
    const uint8_t* uv = nv12 + uv_offset + size_t(row / 2) * pitch;
    uint8_t* out = rgba.data() + size_t(row) * W * 4;
    for (int col = 0; col < W; ++col) {
      const int c = (y[col] - 16) * 298;
      const int d = uv[col & ~1] - 128, e = uv[(col & ~1) + 1] - 128;
      out[col * 4 + 0] = Clamp((c + 409 * e + 128) >> 8);
      out[col * 4 + 1] = Clamp((c - 100 * d - 208 * e + 128) >> 8);
      out[col * 4 + 2] = Clamp((c + 516 * d + 128) >> 8);
      out[col * 4 + 3] = 255;
    }
  }
}

// --- Encoder ----------------------------------------------------------------------------------

Encoder::~Encoder() { Release(); }

void Encoder::Release() {
  if (mft_) {
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  }
  SafeRelease(codec_);
  SafeRelease(mft_);
  sequence_header_.clear();
  frame_ = 0;
}

bool Encoder::Init(int bitrate) {
  Release();
  // Windows' own H.264 encoder (software, on every Windows with its media features).
  if (FAILED(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_)))) {
    return false;
  }
  IMFAttributes* attributes = nullptr;
  if (SUCCEEDED(mft_->GetAttributes(&attributes)) && attributes) {
    attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    attributes->Release();
  }
  IMFMediaType* out = nullptr;
  IMFMediaType* in = nullptr;
  bool ok = SUCCEEDED(MFCreateMediaType(&out)) && SetVideoType(out, MFVideoFormat_H264) &&
            SUCCEEDED(out->SetUINT32(MF_MT_AVG_BITRATE, UINT32(bitrate))) &&
            SUCCEEDED(out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base)) &&
            SUCCEEDED(mft_->SetOutputType(0, out, 0)) && SUCCEEDED(MFCreateMediaType(&in)) &&
            SetVideoType(in, MFVideoFormat_NV12) && SUCCEEDED(mft_->SetInputType(0, in, 0));
  SafeRelease(out);
  SafeRelease(in);
  if (!ok) {
    Release();
    return false;
  }
  if (SUCCEEDED(mft_->QueryInterface(IID_PPV_ARGS(&codec_)))) {
    SetBool(codec_, CODECAPI_AVLowLatencyMode, true);
    SetUint(codec_, CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
    SetUint(codec_, CODECAPI_AVEncCommonMeanBitRate, UINT32(bitrate));
    SetUint(codec_, CODECAPI_AVEncMPVGOPSize, kVideoFps * 2);
    SetUint(codec_, CODECAPI_AVEncCommonQualityVsSpeed, 0);  // fastest
  }
  MFT_OUTPUT_STREAM_INFO info{};
  mft_->GetOutputStreamInfo(0, &info);
  output_size_ = std::max<uint32_t>(info.cbSize, W * H);
  mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  return true;
}

bool Encoder::Encode(const std::vector<uint8_t>& nv12, bool key_frame,
                     const std::function<void(const uint8_t*, size_t, bool)>& out) {
  if (!mft_) return false;
  if (key_frame && frame_ > 0) {
    // Asked for at once; an encoder without the switch starts over (its first picture is one).
    if (!codec_ || FAILED(SetUint(codec_, CODECAPI_AVEncVideoForceKeyFrame, 1))) {
      int bitrate = 0;
      IMFMediaType* type = nullptr;
      if (SUCCEEDED(mft_->GetOutputCurrentType(0, &type))) {
        bitrate = int(MFGetAttributeUINT32(type, MF_MT_AVG_BITRATE, 6'000'000));
        type->Release();
      }
      if (!Init(bitrate ? bitrate : 6'000'000)) return false;
    }
  }
  IMFSample* sample = NewSample(DWORD(nv12.size()));
  if (!sample) return false;
  IMFMediaBuffer* buffer = nullptr;
  sample->GetBufferByIndex(0, &buffer);
  BYTE* p = nullptr;
  if (buffer && SUCCEEDED(buffer->Lock(&p, nullptr, nullptr))) {
    std::memcpy(p, nv12.data(), nv12.size());
    buffer->Unlock();
    buffer->SetCurrentLength(DWORD(nv12.size()));
  }
  SafeRelease(buffer);
  sample->SetSampleTime(frame_ * kFrameTime);
  sample->SetSampleDuration(kFrameTime);
  ++frame_;
  const HRESULT hr = mft_->ProcessInput(0, sample, 0);
  sample->Release();
  if (FAILED(hr) && hr != MF_E_NOTACCEPTING) return false;

  for (;;) {
    IMFSample* result = NewSample(output_size_);
    if (!result) return false;
    MFT_OUTPUT_DATA_BUFFER data{};
    data.pSample = result;
    DWORD status = 0;
    const HRESULT got = mft_->ProcessOutput(0, 1, &data, &status);
    if (data.pEvents) data.pEvents->Release();
    if (got == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      result->Release();
      return true;
    }
    if (got == MF_E_TRANSFORM_STREAM_CHANGE) {
      // The encoder settled its output type: take it again (and its SPS/PPS).
      IMFMediaType* type = nullptr;
      if (SUCCEEDED(mft_->GetOutputAvailableType(0, 0, &type))) {
        mft_->SetOutputType(0, type, 0);
        type->Release();
      }
      result->Release();
      continue;
    }
    if (FAILED(got)) {
      result->Release();
      return false;
    }
    if (sequence_header_.empty()) {
      IMFMediaType* type = nullptr;
      if (SUCCEEDED(mft_->GetOutputCurrentType(0, &type))) {
        UINT32 size = 0;
        if (SUCCEEDED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size > 0) {
          sequence_header_.resize(size);
          type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, sequence_header_.data(), size, nullptr);
        }
        type->Release();
      }
    }
    const bool key = MFGetAttributeUINT32(result, MFSampleExtension_CleanPoint, 0) != 0;
    IMFMediaBuffer* outbuf = nullptr;
    if (SUCCEEDED(result->ConvertToContiguousBuffer(&outbuf))) {
      BYTE* bytes = nullptr;
      DWORD length = 0;
      if (SUCCEEDED(outbuf->Lock(&bytes, nullptr, &length))) {
        if (key && !sequence_header_.empty() && !HasSps(bytes, length)) {
          std::vector<uint8_t> whole(sequence_header_);
          whole.insert(whole.end(), bytes, bytes + length);
          out(whole.data(), whole.size(), true);
        } else {
          out(bytes, length, key);
        }
        outbuf->Unlock();
      }
      outbuf->Release();
    }
    result->Release();
  }
}

// --- Decoder ----------------------------------------------------------------------------------

Decoder::~Decoder() { Release(); }

void Decoder::Release() {
  if (mft_) mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  SafeRelease(mft_);
  frame_ = 0;
}

bool Decoder::PickOutputType() {
  for (DWORD i = 0;; ++i) {
    IMFMediaType* type = nullptr;
    if (FAILED(mft_->GetOutputAvailableType(0, i, &type))) return false;
    GUID subtype{};
    type->GetGUID(MF_MT_SUBTYPE, &subtype);
    if (subtype == MFVideoFormat_NV12 && SUCCEEDED(mft_->SetOutputType(0, type, 0))) {
      UINT32 w = W, h = H;
      MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h);
      UINT32 stride = MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, w);
      pitch_ = int(stride ? stride : w);
      height_ = int(h);
      type->Release();
      MFT_OUTPUT_STREAM_INFO info{};
      mft_->GetOutputStreamInfo(0, &info);
      output_size_ = std::max<uint32_t>(info.cbSize, uint32_t(pitch_) * height_ * 3 / 2);
      return true;
    }
    type->Release();
  }
}

bool Decoder::Init() {
  Release();
  if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft_)))) {
    return false;
  }
  // A picture out for each one in. Without it Windows' decoder holds back a whole buffer of
  // pictures first (seconds at these rates: the first test, 2026-12-14, was 6 s behind).
  // MF_LOW_LATENCY on the transform's attributes is the switch it reads; the codec property as well.
  IMFAttributes* attributes = nullptr;
  if (SUCCEEDED(mft_->GetAttributes(&attributes)) && attributes) {
    attributes->SetUINT32(MF_LOW_LATENCY, TRUE);
    attributes->Release();
  }
  ICodecAPI* codec = nullptr;
  if (SUCCEEDED(mft_->QueryInterface(IID_PPV_ARGS(&codec)))) {
    SetBool(codec, CODECAPI_AVLowLatencyMode, true);
    codec->Release();
  }
  IMFMediaType* in = nullptr;
  const bool ok = SUCCEEDED(MFCreateMediaType(&in)) && SetVideoType(in, MFVideoFormat_H264) &&
                  SUCCEEDED(mft_->SetInputType(0, in, 0));
  SafeRelease(in);
  if (!ok || !PickOutputType()) {
    Release();
    return false;
  }
  mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
  mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  return true;
}

bool Decoder::Decode(const uint8_t* data, size_t size, const std::function<void(const std::vector<uint8_t>&)>& picture) {
  if (!mft_) return false;
  IMFSample* sample = NewSample(DWORD(size));
  if (!sample) return false;
  IMFMediaBuffer* buffer = nullptr;
  sample->GetBufferByIndex(0, &buffer);
  BYTE* p = nullptr;
  if (buffer && SUCCEEDED(buffer->Lock(&p, nullptr, nullptr))) {
    std::memcpy(p, data, size);
    buffer->Unlock();
    buffer->SetCurrentLength(DWORD(size));
  }
  SafeRelease(buffer);
  sample->SetSampleTime(frame_ * kFrameTime);
  sample->SetSampleDuration(kFrameTime);
  ++frame_;
  HRESULT hr = mft_->ProcessInput(0, sample, 0);
  sample->Release();
  if (FAILED(hr)) return false;

  for (;;) {
    IMFSample* result = NewSample(output_size_);
    if (!result) return false;
    MFT_OUTPUT_DATA_BUFFER out{};
    out.pSample = result;
    DWORD status = 0;
    hr = mft_->ProcessOutput(0, 1, &out, &status);
    if (out.pEvents) out.pEvents->Release();
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
      result->Release();
      return true;
    }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      result->Release();
      if (!PickOutputType()) return false;
      continue;
    }
    if (FAILED(hr)) {
      result->Release();
      return false;
    }
    IMFMediaBuffer* outbuf = nullptr;
    if (SUCCEEDED(result->GetBufferByIndex(0, &outbuf))) {
      IMF2DBuffer* two_d = nullptr;
      BYTE* bytes = nullptr;
      LONG pitch = 0;
      if (SUCCEEDED(outbuf->QueryInterface(IID_PPV_ARGS(&two_d))) && SUCCEEDED(two_d->Lock2D(&bytes, &pitch))) {
        if (pitch > 0) {
          Nv12ToRgba(bytes, int(pitch), size_t(pitch) * height_, rgba_);
          picture(rgba_);
        }
        two_d->Unlock2D();
      } else {
        DWORD length = 0;
        if (SUCCEEDED(outbuf->Lock(&bytes, nullptr, &length))) {
          if (length >= size_t(pitch_) * height_ * 3 / 2) {
            Nv12ToRgba(bytes, pitch_, size_t(pitch_) * height_, rgba_);
            picture(rgba_);
          }
          outbuf->Unlock();
        }
      }
      if (two_d) two_d->Release();
      outbuf->Release();
    }
    result->Release();
  }
}

}  // namespace coreoflight::coop

#endif  // _WIN32
