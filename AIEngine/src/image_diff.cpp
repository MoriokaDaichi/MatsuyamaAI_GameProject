#include "image_diff.h"

#include <algorithm>
#include <cmath>

ImageDiffResult compareImagesBgra(const uint8_t* a, int widthA, int heightA, const uint8_t* b, int widthB, int heightB,
                                  int pixelThreshold) {
  ImageDiffResult r;
  r.widthA = widthA;
  r.heightA = heightA;
  r.widthB = widthB;
  r.heightB = heightB;
  r.sameSize = (widthA == widthB && heightA == heightB && widthA > 0 && heightA > 0);
  if (!a || !b || !r.sameSize) {
    r.similarity = 0.0;
    return r;
  }
  const long long pixels = static_cast<long long>(widthA) * static_cast<long long>(heightA);
  double sumAbs = 0.0;
  double sumSq = 0.0;
  int x0 = widthA;
  int y0 = heightA;
  int x1 = -1;
  int y1 = -1;
  int changed = 0;
  for (int y = 0; y < heightA; ++y) {
    const uint8_t* pa = a + static_cast<size_t>(y) * static_cast<size_t>(widthA) * 4;
    const uint8_t* pb = b + static_cast<size_t>(y) * static_cast<size_t>(widthB) * 4;
    for (int x = 0; x < widthA; ++x) {
      int maxDelta = 0;
      for (int c = 0; c < 3; ++c) {  // B, G, R (ignore alpha; screenshots are opaque)
        const int d = static_cast<int>(pa[x * 4 + c]) - static_cast<int>(pb[x * 4 + c]);
        const int ad = d < 0 ? -d : d;
        sumAbs += static_cast<double>(ad);
        sumSq += static_cast<double>(d) * static_cast<double>(d);
        if (ad > maxDelta) maxDelta = ad;
      }
      if (maxDelta > pixelThreshold) {
        changed++;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
      }
    }
  }
  const double channels = static_cast<double>(pixels) * 3.0;
  r.meanAbsDiff = sumAbs / channels;
  r.rmse = std::sqrt(sumSq / channels);
  r.similarity = 1.0 - r.meanAbsDiff / 255.0;
  r.diffPixels = changed;
  r.changedRatio = static_cast<double>(changed) / static_cast<double>(pixels);
  if (changed > 0) {
    r.bboxX0 = x0;
    r.bboxY0 = y0;
    r.bboxX1 = x1;
    r.bboxY1 = y1;
  }
  return r;
}

bool buildDiffImageBgra(const uint8_t* a, const uint8_t* b, int width, int height, int amplify,
                        std::vector<uint8_t>& outBgra) {
  if (!a || !b || width <= 0 || height <= 0) return false;
  outBgra.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  for (size_t i = 0; i < static_cast<size_t>(width) * static_cast<size_t>(height); ++i) {
    for (int c = 0; c < 3; ++c) {
      const int d = static_cast<int>(a[i * 4 + c]) - static_cast<int>(b[i * 4 + c]);
      const int ad = (d < 0 ? -d : d) * amplify;
      outBgra[i * 4 + c] = static_cast<uint8_t>(std::min(255, ad));
    }
    outBgra[i * 4 + 3] = 255;
  }
  return true;
}

Json imageDiffToJson(const std::string& pathA, const std::string& pathB, const ImageDiffResult& r, double meanThreshold) {
  Json j = Json::makeObject();
  j.set("a", Json::makeString(pathA));
  j.set("b", Json::makeString(pathB));
  j.set("sameSize", Json::makeBool(r.sameSize));
  j.set("widthA", Json::makeNumber(r.widthA));
  j.set("heightA", Json::makeNumber(r.heightA));
  j.set("widthB", Json::makeNumber(r.widthB));
  j.set("heightB", Json::makeNumber(r.heightB));
  j.set("meanAbsDiff", Json::makeNumber(r.meanAbsDiff));
  j.set("rmse", Json::makeNumber(r.rmse));
  j.set("similarity", Json::makeNumber(r.similarity));
  j.set("diffPixels", Json::makeNumber(r.diffPixels));
  j.set("changedRatio", Json::makeNumber(r.changedRatio));
  Json bbox = Json::makeArray();
  bbox.push(Json::makeNumber(r.bboxX0));
  bbox.push(Json::makeNumber(r.bboxY0));
  bbox.push(Json::makeNumber(r.bboxX1));
  bbox.push(Json::makeNumber(r.bboxY1));
  j.set("changedBBox", bbox);
  j.set("threshold", Json::makeNumber(meanThreshold));
  const bool pass = r.sameSize && r.meanAbsDiff <= meanThreshold;
  j.set("passed", Json::makeBool(pass));
  return j;
}
