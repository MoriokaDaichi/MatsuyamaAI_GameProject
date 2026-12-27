#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// CPU-side glTF / GLB loader (triangle meshes with POSITION / NORMAL / TEXCOORD_0 and
// baseColor factor + baseColor texture; Sprint 32 adds JOINTS_0 / WEIGHTS_0 skin weights,
// node hierarchy, skins and LINEAR / STEP animation clips).

struct GltfVertex {
  float px, py, pz;
  float nx, ny, nz;
  float u, v;
};

// Sprint 32: per-vertex skinning influence (JOINTS_0 / WEIGHTS_0). Joint indices address the
// owning GltfSkin::joints array (not global node indices). Weights are normalized to sum to 1.
struct GltfVertexSkin {
  uint16_t joints[4] = {0, 0, 0, 0};
  float weights[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct GltfTextureSource {
  std::string path;            // external image file path (when embedded == false)
  bool embedded = false;
  std::vector<uint8_t> bytes;  // PNG/JPEG bytes stored inside the GLB or a data: URI
};

struct GltfPrimitive {
  std::vector<GltfVertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<GltfVertexSkin> skin;  // empty when the primitive has no JOINTS_0 / WEIGHTS_0
  float baseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  float metallic = 0.0f;    // 0 if no material; pbrMetallicRoughness.metallicFactor otherwise
  float roughness = 0.5f;   // pbrMetallicRoughness.roughnessFactor (0.5 when no material)
  int textureIndex = -1;        // baseColor texture source index (-1 = no texture)
  int normalTextureIndex = -1;  // normalTexture source index (-1 = none; glTF +Y up convention, flipped on upload-to-shader side)
  int ormTextureIndex = -1;     // metallicRoughness texture (G=roughness, B=metallic, R=AO when ORM-packed)
  bool ormHasAo = false;        // true when occlusionTexture uses the same image (glTF leaves R undefined otherwise)
  // Sprint 24: local-space bounding sphere computed at load time (used for frustum / shadow culling).
  float boundCenter[3] = {0.0f, 0.0f, 0.0f};
  float boundRadius = 0.0f;
};

// Sprint 32: node base TRS in row-vector form (world = local * parentWorld; rotation is xyzw).
struct GltfNode {
  std::string name;
  int parent = -1;
  float translation[3] = {0.0f, 0.0f, 0.0f};
  float rotation[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  float scale[3] = {1.0f, 1.0f, 1.0f};
};

// Sprint 32: skin = joint node indices + inverse bind matrices (row-vector, DirectXMath-compatible
// layout: the 16 column-major glTF floats copied as-is, same convention as GltfInstance::matrix).
struct GltfSkin {
  std::string name;
  std::vector<int> joints;
  std::vector<std::array<float, 16>> inverseBindMatrices;  // same size as joints; identity when missing
};

enum class GltfAnimPath : uint8_t { Translation = 0, Rotation = 1, Scale = 2 };

// Sprint 32: one animation channel. values holds 3 floats per key (translation / scale) or
// 4 floats per key (rotation xyzw). STEP channels hold the previous key; LINEAR interpolates.
struct GltfAnimChannel {
  int node = -1;
  GltfAnimPath path = GltfAnimPath::Translation;
  bool step = false;
  std::vector<float> times;
  std::vector<float> values;
};

struct GltfAnimation {
  std::string name;
  float duration = 0.0f;
  std::vector<GltfAnimChannel> channels;
};

struct GltfInstance {
  int primitive = 0;
  std::array<float, 16> matrix{};  // row-major, row-vector convention (DirectXMath-compatible)
  int node = -1;                   // GltfModel::nodes index that owns the mesh (static parts follow it when animated)
  int skin = -1;                   // skin index; >= 0 = skinned (matrix is identity, mesh node transform ignored)
};

struct GltfModel {
  std::vector<GltfPrimitive> primitives;
  std::vector<GltfTextureSource> textures;
  std::vector<GltfInstance> instances;
  std::vector<GltfNode> nodes;
  std::vector<GltfSkin> skins;
  std::vector<GltfAnimation> animations;
};

// Loads path (.gltf or .glb). Throws std::runtime_error with a readable message on failure.
GltfModel loadGltfModel(const std::string& path);
