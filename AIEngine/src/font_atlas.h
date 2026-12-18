#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

// CPU glyph atlas rasterized with GDI (no extra libraries; Japanese text works through the system UI fonts).
// Pixels are RGBA8: RGB = 255 and A = coverage mask, so a single alpha-tested/sampled texture serves as both the
// glyph atlas and a solid white texel block (pixels [0,4)x[0,4)) for rectangles and bars.
struct FontGlyph {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  float u0 = 0.0f;
  float v0 = 0.0f;
  float u1 = 0.0f;
  float v1 = 0.0f;
  float advance = 0.0f;
};

class FontAtlas {
public:
  static constexpr int kSize = 1024;

  FontAtlas() = default;
  ~FontAtlas();
  FontAtlas(const FontAtlas&) = delete;
  FontAtlas& operator=(const FontAtlas&) = delete;

  // Lazily creates the GDI device context / DIB and clears the atlas. Safe to call multiple times.
  void init();
  void shutdown();

  // Rasterizes a codepoint at the given pixel height on demand. Returns nullptr if the atlas is full or the
  // codepoint is outside the BMP. The returned pointer stays valid until shutdown().
  const FontGlyph* glyph(uint32_t codepoint, int pixelSize);

  bool dirty() const { return dirty_; }
  void clearDirty() { dirty_ = false; }
  const uint8_t* rgba() const { return rgba_.data(); }
  int size() const { return kSize; }
  bool initialized() const { return initialized_; }

  // Solid white UV (the reserved block at the top-left corner of the atlas).
  float whiteU() const { return 2.0f / static_cast<float>(kSize); }
  float whiteV() const { return 2.0f / static_cast<float>(kSize); }

private:
  bool ensureFont(int pixelSize);

  bool initialized_ = false;
  void* hdc_ = nullptr;      // HDC
  void* dib_ = nullptr;      // HBITMAP
  void* oldBmp_ = nullptr;   // HGDIOBJ previously selected into the DC
  uint8_t* bits_ = nullptr;  // DIB bits (BGRA, top-down)
  void* font_ = nullptr;     // HFONT for fontPx_
  int fontPx_ = 0;
  int lineHeight_ = 0;
  int cursorX_ = 0;
  int cursorY_ = 0;
  int rowHeight_ = 0;
  bool dirty_ = false;
  std::vector<uint8_t> rgba_;
  std::unordered_map<uint64_t, FontGlyph> glyphs_;
};
