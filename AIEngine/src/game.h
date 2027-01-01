#pragma once
#include "json.h"
#include "physics.h"
#include "scene.h"

#include <cstdint>
#include <string>
#include <vector>

static constexpr float kFixedDt = 1.0f / 60.0f;
static constexpr int kFixedHz = 60;

struct InputState {
  float x = 0.0f;      // +1 = move right (D); camera-relative in thirdPerson / firstPerson camera modes
  float z = 0.0f;      // +1 = move back (S); world +Z when the camera yaw is 0
  bool jump = false;   // Space / gamepad A
  float lookX = 0.0f;  // camera yaw input (-1 left .. +1 right): Q/E keys, right stick X
  float lookY = 0.0f;  // camera pitch input (+1 up .. -1 down): right stick Y
};

struct CameraState {
  Vec3 eye{0.0f, 10.0f, 16.0f};
  Vec3 target{0.0f, 0.5f, 0.0f};
  float fovDeg = 50.0f;
};

// One outgoing clip of a crossfade as consumed by the renderer.
struct AnimPoseLayer {
  std::string clip;
  float clock = 0.0f;  // clip time in seconds before loop wrap / clamp
  float blend = 1.0f;  // weight over the layers below it (unused for the oldest layer)
};

// Renderer-facing draw request. The simulation never touches GPU types.
struct DrawItem {
  MeshKind mesh = MeshKind::Cube;
  Vec3 pos{0.0f, 0.0f, 0.0f};
  Vec3 scale{1.0f, 1.0f, 1.0f};
  Vec3 color{1.0f, 1.0f, 1.0f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  float emissiveIntensity = 1.0f;  // Sprint 26: HDR linear emissive multiplier
  float metallic = 0.0f;  // 0 = dielectric, 1 = metal
  float roughness = 0.5f; // 0 = mirror, 1 = rough
  float opacity = 1.0f;   // 1 = opaque; < 1 = alpha-blended (procedural meshes only)
  float yaw = 0.0f;
  bool grid = false;
  bool sprite = false;  // additive camera-facing billboard particle (Sprint 16; uses emissive + color)
  float softDistance = 0.0f;  // Sprint 39: soft particle depth fade distance in meters (sprite items; 0 = disabled)
  // Sprint 23 (E): integer handles (resolved by SceneGpu; no strings per draw).
  // For sprite items textureId is the particle sprite texture from the emitter (-1 = default round glow; Sprint 38).
  int textureId = -1;
  int normalTextureId = -1;
  int ormTextureId = -1;
  int modelId = -1;
  // Sprint 32: skinned glTF clip playback. animClock is start + simulation time * speed (seconds);
  // SceneGpu wraps / clamps it against the clip duration. Derived from Game::time for determinism.
  // Sprint 33: while flow "anim" crossfades are active, animOutgoing lists the clips being faded out (oldest
  // first). The pose starts at animOutgoing[0]; every later clip, and finally animClip with weight animBlend,
  // is blended over the result so far. A switch during a fade therefore continues from the visible pose.
  bool anim = false;
  std::string animClip;
  float animClock = 0.0f;
  bool animLoop = true;
  std::vector<AnimPoseLayer> animOutgoing;
  float animBlend = 1.0f;
};

struct CollectEvent {
  std::string orbId;
  int frame = 0;
  float time = 0.0f;
};

// Sphere trigger volume event (player enters / leaves an entity with a "trigger" block).
struct TriggerEvent {
  std::string entityId;
  std::string phase;  // "enter" | "exit"
  int frame = 0;
  float time = 0.0f;
};

// Rigid body contact event reported by Jolt (entityBody_ indices; -1 = world floor / walls).
struct ContactEvent {
  int entityA = -1;
  int entityB = -1;
  std::string entityAId;  // "world" for floor / invisible arena walls
  std::string entityBId;
  std::string phase;      // "begin" | "end"
  int frame = 0;
  float time = 0.0f;
};

// Deterministic decorative particle (Sprint 11). Simulation-only state; not part of the save state or stateHash.
struct Particle {
  Vec3 pos;
  Vec3 prevPos;
  Vec3 vel;
  Vec3 color{1.0f, 1.0f, 1.0f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  float emissiveIntensity = 1.0f;  // inherited from the emitter entity (Sprint 26)
  float age = 0.0f;
  float life = 1.0f;
  float size = 0.1f;
  float phase = 0.0f;
  float gravity = 0.0f;
  float drag = 0.0f;
  float fadeIn = kEmitFadeInDefault;  // Sprint 38: fade-in duration in seconds (0 = immediate)
  float softDistance = 0.0f;          // Sprint 39: soft depth fade distance in meters (0 = disabled)
  int textureId = -1;                 // Sprint 38: emitter sprite texture asset handle (-1 = default round glow)
};

// Runtime crossfade record: `clip` is being replaced by the next entry (or by Entity::animClip for the last one).
struct AnimFade {
  std::string clip;
  float switchTime = 0.0f;  // Game::time when this clip started (its clock keeps advancing while it fades out)
  float fadeStart = 0.0f;   // Game::time when the crossfade away from this clip began
  float fadeDur = 0.0f;     // crossfade duration in seconds (def.animFade captured at switch time)
};

struct Entity {
  EntityDef def;
  Vec3 pos;
  Vec3 prevPos;
  Vec3 vel;
  float yaw = 0.0f;
  float prevYaw = 0.0f;
  float phase = 0.0f;
  bool active = true;
  bool collected = false;     // collectible was picked up (distinct from "not active yet" initially-inactive pickups)
  bool triggerInside = false;
  // Sprint 33: runtime animation clip override and crossfade state (reset() restores these from def).
  std::string animClip;            // current clip name (def.animClip until a flow "anim" action overrides it)
  float animSwitchTime = 0.0f;     // Game::time when the current clip started (0 = scene start)
  std::vector<AnimFade> animOutgoing;  // clips being faded out, oldest first (empty when no fade is active)
  // Sprint 40: automatic move clip selection. animManualOverride latches once a flow action "anim" switches this
  // entity (manual clip wins over auto selection until reset/load); animMoveActive is the hysteresis state.
  bool animManualOverride = false;
  bool animMoveActive = false;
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
  float prevPlayerYaw = 0.0f;
  bool playerGrounded = true;

  // Camera rig state (Sprint 2): yaw/pitch in radians for thirdPerson / firstPerson / orbit modes,
  // and a short deterministic landing/collect shake timer.
  float camYawRad_ = 0.0f;
  float camPitchRad_ = 0.0f;
  float shakeTime_ = 0.0f;
  static constexpr float kShakeDuration = 0.25f;

  int frame = 0;
  float time = 0.0f;
  float prevTime = 0.0f;  // previous fixed-step time for render interpolation (not saved/hashed, Sprint 34)
  int totalOrbs = 0;
  int collected = 0;
  bool cleared = false;
  int framesSinceClear = 0;
  // Post-clear scene transition request (flow.nextScene, deterministic): becomes pending once
  // framesSinceClear reaches round(nextDelay * 60). The host consumes it with takeSceneTransitionRequest().
  bool takeSceneTransitionRequest();
  // Non-consuming check for hosts that defer the transition (e.g. Studio with unsaved edits).
  bool sceneTransitionPending() const { return sceneTransitionPending_; }

  CameraState camera;
  CameraState prevCamera;  // previous fixed step state for play-mode render interpolation (not saved/hashed)
  std::vector<CollectEvent> events;
  std::vector<TriggerEvent> triggerEvents;
  std::vector<ContactEvent> contactEvents;
  std::vector<SoundEvent> soundEvents;  // deterministic audio cues (played by runtime/Studio, exported in reports)
  std::vector<bool> flowFired_;          // one-shot state for "time:/frame:/collected:/cleared" flow events
  bool sceneTransitionFired_ = false;    // delay threshold reached since reset/clear (one-shot latch)
  bool sceneTransitionPending_ = false;  // request waiting to be consumed by the host
  std::vector<Particle> particles_;      // deterministic decorative particles from "emitter" entities
  std::vector<float> emitAccum_;         // per-entity fractional emission accumulator
  uint32_t particleRng_ = 0x9E3779B9u;

  void load(const SceneDef& def);
  void reset();
  void step(const InputState& in, float dt);

  Vec3 playerPos() const { return entities[playerIndex].pos; }
  float cameraYaw() const { return camYawRad_; }
  float cameraPitch() const { return camPitchRad_; }
  HudContext hudContext() const;

  // Save / restore the full deterministic simulation state (player, collected orbs, trigger state, dynamic bodies,
  // flow state, Sprint 33 runtime animation overrides / active crossfades).
  Json saveStateJson() const;
  bool loadStateJson(const Json& j, std::string* errOut = nullptr);
  int nearestOrbIndex() const;   // -1 if none active
  float nearestOrbDist() const;  // horizontal distance, 1e9 when none active

  CameraState interpolatedCamera(float alpha) const;
  void buildDrawList(std::vector<DrawItem>& out, float alpha = 1.0f) const;

private:
  void snapInterpolation();  // prev = current for reset / load / teleports (prevents render streaks)
  void updateCamera(const InputState& in, float dt);
  int findEntityIndex(const std::string& id) const;
  // Keeps the static collider of a solid entity in the physics world only while the entity is active.
  void syncSolidCollider(int index);
  // Evaluates declarative scene.flowEvents after triggers/collectibles/clear state for this step.
  void updateFlowEvents(size_t triggersBefore);
  // Sprint 40: starts a crossfade from the current runtime clip to `clip` (no-op for empty/same clip).
  void switchAnimClip(Entity& e, const std::string& clip);
  // Sprint 40: selects base vs move clip from horizontal speed with hysteresis (manual overrides excluded).
  void updateMoveAnim();
  // Deterministic decorative particle update (Sprint 11).
  void updateParticles(float dt);
  float nextRand01();
};
