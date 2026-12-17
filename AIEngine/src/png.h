#pragma once
#include <cstdint>
#include <string>

// Writes a B8G8R8A8 (BGRA, 4 bytes/pixel) image as PNG using Windows Imaging Component.
// Call CoInitializeEx once before using this.
bool writePngBgra(const std::wstring& path, const uint8_t* bgra, int width, int height, int rowPitch,
                  std::string& err);
