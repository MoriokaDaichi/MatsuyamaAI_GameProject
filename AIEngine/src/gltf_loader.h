#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// CPU-side glTF / GLB loader (static triangle meshes with POSITION / NORMAL / TEXCOORD_0 and
// baseColor factor + baseColor texture). Skinning and morph targets are not applied yet.

struct GltfVertex {
  float px, py, pz;
  float nx, ny, nz;
  float u, v;
};

struct GltfTextureSource {
  std::string path;            // external image file path (when embedded == false)
  bool embedded = false;
  std::vector<uint8_t> bytes;  // PNG/JPEG bytes stored inside the GLB or a data: URI
};

struct GltfPrimitive {
  std::vector<GltfVertex> vertices;
  std::vector<uint32_t> indices;
  float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  float metallic = 0.0f;   // pbrMetallicRoughness.metallicFactor (default 0 if no material)
  float roughness = 0.5f;  // pbrMetallicRoughness.roughnessFactor
  int textureIndex = -1;  // index into GltfModel::textures (-1 = no texture)
};

struct GltfInstance {
  int primitive = 0;
  std::array<float, 16> matrix{};  // row-major, row-vector convention (DirectXMath-compatible)
};

struct GltfModel {
  std::vector<GltfPrimitive> primitives;
  std::vector<GltfTextureSource> textures;
  std::vector<GltfInstance> instances;
};

// Loads path (.gltf or .glb). Throws std::runtime_error with a readable message on failure.
GltfModel loadGltfModel(const std::string& path);
