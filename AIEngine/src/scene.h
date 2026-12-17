#pragma once
#include "vecmath.h"
#include <string>
#include <vector>

enum class MeshKind { Sphere = 0, Cube = 1, Plane = 2, Diamond = 3 };
MeshKind meshFromString(const std::string& s);

struct CameraCfg {
  float distance = 14.5f;
  float height = 10.0f;
  float lookY = 0.6f;
  float lookZ = -0.6f;
  float fovDeg = 50.0f;
};

struct PlayerCfg {
  float radius = 0.5f;
  float moveSpeed = 7.0f;
  float accel = 42.0f;
  float decel = 34.0f;
  float jumpSpeed = 6.0f;
  float gravity = -18.0f;
};

struct RenderCfg {
  Vec3 clearColor{0.03f, 0.04f, 0.075f};
  Vec3 fogColor{0.03f, 0.04f, 0.075f};
  Vec3 ambient{0.28f, 0.32f, 0.42f};
  Vec3 sunDir{0.45f, 1.0f, 0.35f};
  float fogDensity = 0.012f;
};

struct EntityDef {
  std::string id;
  MeshKind mesh = MeshKind::Cube;
  // Optional asset overrides (Sprint 1): texture on procedural meshes, or a static glTF/GLB model.
  std::string texture;
  std::string model;
  // transform
  Vec3 pos{0.0f, 0.0f, 0.0f};
  Vec3 scale{1.0f, 1.0f, 1.0f};
  // render
  Vec3 color{0.8f, 0.8f, 0.8f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  bool grid = false;
  // body (dynamic sphere physics, Phase 0)
  bool dynamic = false;
  float radius = 0.5f;
  float restitution = 0.6f;
  float gravity = -20.0f;
  Vec3 velocity{0.0f, 0.0f, 0.0f};
  // collectible pickup
  bool collectible = false;
  float collectRadius = 1.1f;
  // motion (decorative)
  float bobAmp = 0.0f;
  float bobFreq = 0.0f;
  float spinSpeed = 0.0f;
};

struct SceneDef {
  std::string name;
  float arenaHalf = 13.0f;
  int seed = 1;
  CameraCfg camera;
  PlayerCfg player;
  RenderCfg render;
  std::vector<EntityDef> entities;
};

// Loads and validates a text scene file. Throws std::runtime_error with a readable message.
SceneDef loadScene(const std::string& path);

// Writes a scene back to the same text JSON format (used by the Studio inspector and AI tools).
void saveScene(const SceneDef& scene, const std::string& path);

// Human-readable mesh name ("sphere", "cube", "plane", "diamond").
const char* meshToString(MeshKind kind);
// Ordered list of all mesh kinds (for editor combo boxes).
const MeshKind* allMeshKinds(int& count);
