#pragma once
#include <string>

// Sprint 23 (E): integer asset handles shared by the headless simulation and the GPU layer.
// No GPU / Win32 dependencies. Handles are assigned when a scene is loaded (Game::load).
int internTextureAsset(const std::string& path);  // empty -> -1
int internModelAsset(const std::string& path);    // empty -> -1
const std::string& textureAssetPath(int id);      // empty string for invalid id
const std::string& modelAssetPath(int id);        // empty string for invalid id
int textureAssetCount();
int modelAssetCount();
