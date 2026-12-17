#pragma once
#include "physics.h"
#include "scene.h"

#include <string>
#include <vector>

static constexpr float kFixedDt = 1.0f / 60.0f;
static constexpr int kFixedHz = 60;

struct InputState {
  float x = 0.0f;  // +1 = move +X (right / D)
  float z = 0.0f;  // +1 = move +Z (toward camera / S)
  bool jump = false;
};

struct CameraState {
  Vec3 eye{0.0f, 10.0f, 16.0f};
  Vec3 target{0.0f, 0.5f, 0.0f};
  float fovDeg = 50.0f;
};

// Renderer-facing draw request. The simulation never touches GPU types.
struct DrawItem {
  MeshKind mesh = MeshKind::Cube;
  Vec3 pos{0.0f, 0.0f, 0.0f};
  Vec3 scale{1.0f, 1.0f, 1.0f};
  Vec3 color{1.0f, 1.0f, 1.0f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  float yaw = 0.0f;
  bool grid = false;
  std::string texture;  // optional PNG texture for procedural meshes
  std::string model;    // optional static glTF/GLB model path (replaces the procedural mesh)
};

struct CollectEvent {
  std::string orbId;
  int frame = 0;
  float time = 0.0f;
};

struct Entity {
  EntityDef def;
  Vec3 pos;
  Vec3 vel;
  float yaw = 0.0f;
  float phase = 0.0f;
  bool active = true;
};

// Deterministic fixed-step game simulation. Shared by play, watch and sim modes.
struct Game {
  SceneDef scene;
  std::vector<Entity> entities;
  int playerIndex = -1;
  float playerRadius = 0.5f;

  // Jolt physics world owned by this Game instance (move-only). The player is a CharacterVirtual;
  // dynamic spheres are rigid bodies mapped through entityBody_.
  PhysicsWorld physics_;
  int playerCharacter_ = -1;
  std::vector<int> entityBody_;

  Vec3 playerVel{0.0f, 0.0f, 0.0f};
  float playerYaw = 0.0f;
  bool playerGrounded = true;

  int frame = 0;
  float time = 0.0f;
  int totalOrbs = 0;
  int collected = 0;
  bool cleared = false;
  int framesSinceClear = 0;

  CameraState camera;
  std::vector<CollectEvent> events;

  void load(const SceneDef& def);
  void reset();
  void step(const InputState& in, float dt);

  Vec3 playerPos() const { return entities[playerIndex].pos; }
  int nearestOrbIndex() const;   // -1 if none active
  float nearestOrbDist() const;  // horizontal distance, 1e9 when none active

  void buildDrawList(std::vector<DrawItem>& out) const;

private:
  void updateCamera();
};
