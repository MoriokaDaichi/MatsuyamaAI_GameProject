#pragma once
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

// Animated GIF recorder for the AI loop (Sprint 4): `watch --gif <file>` / `play --gif <file>`.
// Frames are supplied as downscaled BGRA (320x180 by default), quantized to a fixed RGB332 palette and encoded
// with a small built-in GIF89a / LZW writer (no external libraries). Loops forever (NETSCAPE2.0 extension).
class GifRecorder {
public:
  GifRecorder() = default;
  ~GifRecorder() = default;
  GifRecorder(const GifRecorder&) = delete;
  GifRecorder& operator=(const GifRecorder&) = delete;

  // Starts a recording. fps range 1..60. maxFrames caps memory use (frames beyond the cap are dropped).
  bool begin(const std::string& path, int width, int height, int fps, int maxFrames = 900);
  // Appends one frame; must match the width/height passed to begin(). bgra = 4 bytes/pixel.
  bool addFrameBgra(const uint8_t* bgra, int width, int height);
  // Writes the GIF file. Returns false (and sets lastError) when there are no frames or the file cannot be written.
  bool finish();

  bool active() const { return active_; }
  int frameCount() const { return static_cast<int>(frames_.size()); }
  int width() const { return width_; }
  int height() const { return height_; }
  int fps() const { return fps_; }
  bool capped() const { return capped_; }
  const std::string& lastError() const { return err_; }

private:
  std::string path_;
  int width_ = 0;
  int height_ = 0;
  int fps_ = 20;
  int maxFrames_ = 900;
  bool active_ = false;
  bool capped_ = false;
  std::string err_;
  std::vector<std::vector<uint8_t>> frames_;  // palette indices per frame
};

// Box-filter downscale of a BGRA image (rowPitch in bytes) into dstW x dstH BGRA.
bool downscaleBgra(const uint8_t* src, int srcW, int srcH, int srcPitch, int dstW, int dstH,
                   std::vector<uint8_t>& outBgra);
