#pragma once
#include "json.h"

#include <cstdint>
#include <string>
#include <vector>

// AI loop support (Sprint 4): compare two screenshots pixel by pixel (BGRA, 4 bytes/pixel) so an AI can verify
// that a visual change is intentional / bounded, and so CI can catch accidental rendering regressions.
struct ImageDiffResult {
  int widthA = 0;
  int heightA = 0;
  int widthB = 0;
  int heightB = 0;
  bool sameSize = false;
  double meanAbsDiff = 0.0;   // average |a - b| over all channels (0..255)
  double rmse = 0.0;          // root mean square error over all channels (0..255)
  double similarity = 1.0;    // 1 - meanAbsDiff / 255 (1.0 = identical)
  int diffPixels = 0;         // pixels whose max channel delta > pixelThreshold
  double changedRatio = 0.0;  // diffPixels / totalPixels
  int bboxX0 = -1;            // bounding box of changed pixels (inclusive); -1 when none
  int bboxY0 = -1;
  int bboxX1 = -1;
  int bboxY1 = -1;
};

// pixelThreshold: per-pixel max channel delta (0..255) above which a pixel counts as "changed".
ImageDiffResult compareImagesBgra(const uint8_t* a, int widthA, int heightA, const uint8_t* b, int widthB, int heightB,
                                  int pixelThreshold = 16);

// Builds an amplified absolute-difference image (same dimensions; returns false when sizes differ).
bool buildDiffImageBgra(const uint8_t* a, const uint8_t* b, int width, int height, int amplify,
                        std::vector<uint8_t>& outBgra);

// JSON report including the inputs and a pass/fail verdict (meanAbsDiff <= meanThreshold).
Json imageDiffToJson(const std::string& pathA, const std::string& pathB, const ImageDiffResult& r, double meanThreshold);
