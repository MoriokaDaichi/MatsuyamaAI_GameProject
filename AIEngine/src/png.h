#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Writes a B8G8R8A8 (BGRA, 4 bytes/pixel) image as PNG using Windows Imaging Component.
// Call CoInitializeEx once before using this.
bool writePngBgra(const std::wstring& path, const uint8_t* bgra, int width, int height, int rowPitch,
                  std::string& err);

// Decodes a PNG (or any WIC-supported image) into B8G8R8A8 pixels (row pitch = width * 4).
// path is UTF-8. Used by `image-diff` and scene/asset validation.
bool readPngBgra(const std::string& pathUtf8, std::vector<uint8_t>& outPixels, int& outW, int& outH, std::string& err);
