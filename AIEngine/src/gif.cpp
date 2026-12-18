#include "gif.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_map>

namespace {

void appendU16(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void appendBytes(std::vector<uint8_t>& out, const char* s, size_t n) {
  for (size_t i = 0; i < n; ++i) out.push_back(static_cast<uint8_t>(s[i]));
}

// LZW-compresses palette indices into GIF sub-blocks (including the terminating 0x00 block).
void encodeLzw(const std::vector<uint8_t>& indices, int minCodeSize, std::vector<uint8_t>& out) {
  const int clearCode = 1 << minCodeSize;
  const int endCode = clearCode + 1;
  int codeSize = minCodeSize + 1;
  int nextCode = endCode + 1;

  std::unordered_map<uint32_t, int> dict;
  dict.reserve(6000);
  std::vector<uint8_t> bytes;
  bytes.reserve(indices.size());
  uint32_t bitBuf = 0;
  int bitCount = 0;
  auto emit = [&](int code, int bits) {
    bitBuf |= (static_cast<uint32_t>(code) << bitCount);
    bitCount += bits;
    while (bitCount >= 8) {
      bytes.push_back(static_cast<uint8_t>(bitBuf & 0xFF));
      bitBuf >>= 8;
      bitCount -= 8;
    }
  };

  emit(clearCode, codeSize);
  int prefix = indices.empty() ? -1 : static_cast<int>(indices[0]);
  for (size_t i = 1; i < indices.size(); ++i) {
    const int k = static_cast<int>(indices[i]);
    const uint32_t key = (static_cast<uint32_t>(prefix) << 8) | static_cast<uint32_t>(k);
    const auto it = dict.find(key);
    if (it != dict.end()) {
      prefix = it->second;
      continue;
    }
    emit(prefix, codeSize);
    if (nextCode < 4096) {
      dict[key] = nextCode++;
      if (nextCode > (1 << codeSize) && codeSize < 12) codeSize++;
    } else {
      emit(clearCode, codeSize);
      dict.clear();
      nextCode = endCode + 1;
      codeSize = minCodeSize + 1;
    }
    prefix = k;
  }
  if (prefix >= 0) emit(prefix, codeSize);
  emit(endCode, codeSize);
  if (bitCount > 0) bytes.push_back(static_cast<uint8_t>(bitBuf & 0xFF));

  size_t pos = 0;
  while (pos < bytes.size()) {
    const size_t n = std::min<size_t>(255, bytes.size() - pos);
    out.push_back(static_cast<uint8_t>(n));
    out.insert(out.end(), bytes.begin() + static_cast<ptrdiff_t>(pos), bytes.begin() + static_cast<ptrdiff_t>(pos + n));
    pos += n;
  }
  out.push_back(0);  // block terminator
}

}  // namespace

bool downscaleBgra(const uint8_t* src, int srcW, int srcH, int srcPitch, int dstW, int dstH,
                   std::vector<uint8_t>& outBgra) {
  if (!src || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return false;
  outBgra.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4);
  for (int dy = 0; dy < dstH; ++dy) {
    const int sy0 = dy * srcH / dstH;
    const int sy1 = std::max(sy0 + 1, (dy + 1) * srcH / dstH);
    for (int dx = 0; dx < dstW; ++dx) {
      const int sx0 = dx * srcW / dstW;
      const int sx1 = std::max(sx0 + 1, (dx + 1) * srcW / dstW);
      int sb = 0, sg = 0, sr = 0, n = 0;
      for (int sy = sy0; sy < sy1 && sy < srcH; ++sy) {
        const uint8_t* row = src + static_cast<size_t>(sy) * static_cast<size_t>(srcPitch);
        for (int sx = sx0; sx < sx1 && sx < srcW; ++sx) {
          sb += row[sx * 4 + 0];
          sg += row[sx * 4 + 1];
          sr += row[sx * 4 + 2];
          n++;
        }
      }
      uint8_t* dst = &outBgra[(static_cast<size_t>(dy) * dstW + dx) * 4];
      if (n > 0) {
        dst[0] = static_cast<uint8_t>(sb / n);
        dst[1] = static_cast<uint8_t>(sg / n);
        dst[2] = static_cast<uint8_t>(sr / n);
      }
      dst[3] = 255;
    }
  }
  return true;
}

bool GifRecorder::begin(const std::string& path, int width, int height, int fps, int maxFrames) {
  path_ = path;
  width_ = width;
  height_ = height;
  fps_ = std::clamp(fps, 1, 60);
  maxFrames_ = std::max(1, maxFrames);
  frames_.clear();
  err_.clear();
  capped_ = false;
  active_ = false;
  if (path.empty() || width <= 0 || height <= 0 || width > 1280 || height > 1280) {
    err_ = "invalid GIF parameters";
    return false;
  }
  const std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  std::ofstream test(p, std::ios::binary | std::ios::trunc);
  if (!test) {
    err_ = "cannot create GIF file: " + path;
    return false;
  }
  test.close();
  active_ = true;
  return true;
}

bool GifRecorder::addFrameBgra(const uint8_t* bgra, int width, int height) {
  if (!active_ || !bgra || width != width_ || height != height_) return false;
  if (static_cast<int>(frames_.size()) >= maxFrames_) {
    capped_ = true;
    return false;
  }
  std::vector<uint8_t> indices(static_cast<size_t>(width_) * static_cast<size_t>(height_));
  for (size_t i = 0; i < indices.size(); ++i) {
    const uint8_t b = bgra[i * 4 + 0];
    const uint8_t g = bgra[i * 4 + 1];
    const uint8_t r = bgra[i * 4 + 2];
    indices[i] = static_cast<uint8_t>(((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6));
  }
  frames_.push_back(std::move(indices));
  return true;
}

bool GifRecorder::finish() {
  if (!active_) return false;
  active_ = false;
  if (frames_.empty()) {
    err_ = "no frames captured";
    std::error_code ec;
    std::filesystem::remove(path_, ec);
    return false;
  }
  std::vector<uint8_t> out;
  out.reserve(1024 + frames_.size() * static_cast<size_t>(width_) * static_cast<size_t>(height_) / 2);
  appendBytes(out, "GIF89a", 6);
  appendU16(out, static_cast<uint16_t>(width_));
  appendU16(out, static_cast<uint16_t>(height_));
  out.push_back(0xF7);  // global color table present, 256 entries, 8-bit color resolution
  out.push_back(0);     // background color index
  out.push_back(0);     // pixel aspect ratio
  // Global color table: RGB332 palette.
  for (int i = 0; i < 256; ++i) {
    out.push_back(static_cast<uint8_t>(((i >> 5) & 7) * 255 / 7));
    out.push_back(static_cast<uint8_t>(((i >> 2) & 7) * 255 / 7));
    out.push_back(static_cast<uint8_t>((i & 3) * 255 / 3));
  }
  // NETSCAPE2.0 application extension: loop forever.
  out.push_back(0x21);
  out.push_back(0xFF);
  out.push_back(0x0B);
  appendBytes(out, "NETSCAPE2.0", 11);
  out.push_back(0x03);
  out.push_back(0x01);
  appendU16(out, 0);
  out.push_back(0x00);

  const int delayCs = std::max(2, static_cast<int>(std::lround(100.0 / static_cast<double>(fps_))));
  for (const std::vector<uint8_t>& idx : frames_) {
    // Graphic control extension.
    out.push_back(0x21);
    out.push_back(0xF9);
    out.push_back(0x04);
    out.push_back(0x00);  // no transparency, disposal = unspecified
    appendU16(out, static_cast<uint16_t>(delayCs));
    out.push_back(0x00);
    out.push_back(0x00);
    // Image descriptor.
    out.push_back(0x2C);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, static_cast<uint16_t>(width_));
    appendU16(out, static_cast<uint16_t>(height_));
    out.push_back(0x00);  // no local color table, not interlaced
    out.push_back(8);     // LZW minimum code size
    encodeLzw(idx, 8, out);
  }
  out.push_back(0x3B);  // trailer

  std::ofstream f(std::filesystem::path(path_), std::ios::binary | std::ios::trunc);
  if (!f) {
    err_ = "cannot open GIF file for writing: " + path_;
    return false;
  }
  f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
  f.flush();
  if (!f) {
    err_ = "failed while writing GIF file: " + path_;
    return false;
  }
  return true;
}
