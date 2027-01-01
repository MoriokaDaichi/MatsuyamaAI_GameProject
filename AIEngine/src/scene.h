#pragma once
#include "audio.h"
#include "hud.h"
#include "vecmath.h"
#include <string>
#include <vector>

enum class MeshKind { Sphere = 0, Cube = 1, Plane = 2, Diamond = 3 };
MeshKind meshFromString(const std::string& s);

struct CameraCfg {
  // follow      : fixed offset follow (Sprint 0/1 default; eye = player + (0, height, distance))
  // thirdPerson : yaw/pitch orbit rig behind the player, rotate with look input (Q/E, right stick),
  //               optional Jolt ray-cast wall avoidance (wallAvoid)
  // firstPerson : eye at player + eyeHeight, looks along yaw/pitch (player mesh hidden)
  // orbit       : cinematic camera slowly orbiting the arena center
  std::string mode = "follow";
  float distance = 14.5f;
  float height = 10.0f;
  float lookY = 0.6f;
  float lookZ = -0.6f;
  float fovDeg = 50.0f;
  float yawDeg = 0.0f;         // thirdPerson / firstPerson yaw (0 = looking toward -Z)
  float pitchDeg = 18.0f;      // thirdPerson / firstPerson pitch (+ = camera higher / looking down)
  float eyeHeight = 1.0f;      // firstPerson eye offset above the player center
  bool wallAvoid = true;       // thirdPerson camera collision against the physics world
  float orbitSpeedDeg = 9.0f;  // orbit mode angular speed (deg/s)
};

inline bool cameraUsesLook(const std::string& mode) { return mode == "thirdPerson" || mode == "firstPerson"; }

struct PlayerCfg {
  float radius = 0.5f;
  float moveSpeed = 7.0f;
  float accel = 42.0f;
  float decel = 34.0f;
  float jumpSpeed = 6.0f;
  float gravity = -18.0f;
};

// Scene light for PBR shading (Sprint 7): local point or spot light.
// color is authored like the scene colors (sRGB-ish); intensity/range are in world units.
struct LightDef {
  std::string type = "point";  // "point" | "spot"
  Vec3 pos{0.0f, 3.0f, 0.0f};
  Vec3 color{1.0f, 1.0f, 1.0f};
  float intensity = 2.0f;
  float range = 10.0f;
  Vec3 dir{0.0f, -1.0f, 0.0f};  // spot: direction the light points
  float innerConeDeg = 25.0f;
  float outerConeDeg = 40.0f;
};

// Sprint 35: local point/spot lights live in a StructuredBuffer and are culled per screen tile.
// Up to kMaxSceneLights are supported (128+ requirement); kMaxLightsPerTile bounds each tile's list.
static constexpr int kMaxSceneLights = 256;

struct RenderCfg {
  Vec3 clearColor{0.03f, 0.04f, 0.075f};
  Vec3 fogColor{0.03f, 0.04f, 0.075f};
  Vec3 ambient{0.28f, 0.32f, 0.42f};
  Vec3 sunDir{0.45f, 1.0f, 0.35f};
  Vec3 sunColor{1.0f, 0.93f, 0.80f};  // linear-ish sun color multiplier (default preserves the original look)
  float sunIntensity = 3.0f;          // sun radiance multiplier (0..20)
  float fogDensity = 0.012f;
  // Color grading (Sprint 13), applied after ACES tone mapping and before gamma.
  float exposure = 1.0f;    // linear exposure multiplier (0.1..4)
  float saturation = 1.0f;  // 0 = grayscale, 1 = unchanged (0..2)
  float contrast = 1.0f;    // 1 = unchanged (0.5..2), pivot 0.5
  // Post-processing (Sprint 9): final FXAA + lightweight bloom pass.
  bool fxaa = true;
  float bloom = 0.25f;           // Sprint 26: HDR linear bloom chain strength (0..3, 0 disables)
  float bloomThreshold = 0.85f;  // linear HDR luminance threshold before exposure/tone map (0..1.5)
  int anisotropy = 8;            // Sprint 25: max anisotropy 1..16 (1 = trilinear, default 8)
  // Screen-space ambient occlusion (Sprint 29): attenuation of ambient / IBL light only (never direct or emissive).
  float ao = 0.6f;               // 0..1 strength (0 disables); conservative default on
  float aoRadius = 0.8f;         // 0.05..4 world-space sampling radius
  // Procedural HDR environment map IBL (Sprint 29): opt-in, generated from sky/sun settings.
  bool environmentMap = false;   // scenes without it keep the legacy procedural ambient IBL
  float environmentIntensity = 1.0f;  // 0..4 multiplier for environment diffuse/specular
  // Automatic eye adaptation (Sprint 41): GPU log-average luminance of the HDR scene target drives exposure.
  // Off by default: manual render.exposure is used and rendering is byte-identical to Sprint 39/40.
  bool autoExposure = false;
  float autoExposureSpeed = 1.5f;  // adaptation speed in 1/s (0..10); 0 = frozen at the starting exposure
  float autoExposureMin = 0.5f;    // adapted exposure clamp lower bound (0.05..4)
  float autoExposureMax = 2.0f;    // adapted exposure clamp upper bound (0.1..8)
  float autoExposureKey = 0.18f;   // target middle gray: target exposure = key / log-average luminance (0.01..2)
  std::vector<LightDef> lights;  // up to kMaxSceneLights point/spot lights (Sprint 35: StructuredBuffer + tiled culling)
};

// Sprint 41: accepted ranges for auto-exposure settings (shared by loadScene, validate and Studio sliders).
static constexpr float kAutoExposureSpeedMax = 10.0f;
static constexpr float kAutoExposureMinLo = 0.05f;
static constexpr float kAutoExposureMinHi = 4.0f;
static constexpr float kAutoExposureMaxLo = 0.1f;
static constexpr float kAutoExposureMaxHi = 8.0f;
static constexpr float kAutoExposureKeyLo = 0.01f;
static constexpr float kAutoExposureKeyHi = 2.0f;

// Sprint 38: billboard particle fade-in (seconds) default / maximum accepted for emitter.fadeIn.
static constexpr float kEmitFadeInDefault = 0.08f;
static constexpr float kEmitFadeInMax = 2.0f;
// Sprint 39: soft particle depth fade (meters) default / maximum accepted for emitter.softDistance (0 = disabled).
static constexpr float kEmitSoftDistanceDefault = 0.35f;
static constexpr float kEmitSoftDistanceMax = 5.0f;

struct EntityDef {
  std::string id;
  MeshKind mesh = MeshKind::Cube;
  // Optional asset overrides (Sprint 1): texture on procedural meshes, or a static glTF/GLB model.
  std::string texture;
  std::string model;
  // Optional PBR maps on procedural meshes (Sprint 8): tangent-space normal map (RGB) and
  // ORM map (R = ambient occlusion, G = roughness, B = metallic). PNG paths.
  std::string normalTexture;
  std::string ormTexture;
  // Sprint 23 (E): integer asset handles assigned at Game::load(); not saved to JSON.
  int textureId = -1;
  int normalTextureId = -1;
  int ormTextureId = -1;
  int modelId = -1;
  // transform
  Vec3 pos{0.0f, 0.0f, 0.0f};
  Vec3 scale{1.0f, 1.0f, 1.0f};
  float yawDeg = 0.0f;  // initial rotation around Y in degrees (Sprint 20; spinSpeed adds on top)
  // render (PBR-lite material: metallic 0..1, roughness 0..1; see Sprint 7)
  Vec3 color{0.8f, 0.8f, 0.8f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  float emissiveIntensity = 1.0f;  // Sprint 26: linear emissive multiplier 0..20 (>1 feeds HDR bloom)
  float metallic = 0.0f;
  float roughness = 0.5f;
  float opacity = 1.0f;  // < 1 enables alpha-blended transparent pass (procedural meshes only, Sprint 17)
  bool grid = false;
  bool solid = false;  // static box collider (cube mesh: half extents = scale * 0.5)
  // body (dynamic sphere physics, Phase 0)
  bool dynamic = false;
  float radius = 0.5f;
  float restitution = 0.6f;
  float gravity = -20.0f;
  Vec3 velocity{0.0f, 0.0f, 0.0f};
  // collectible pickup
  bool collectible = false;
  float collectRadius = 1.1f;
  // spherical trigger volume: emits enter / exit events when the player enters the radius
  bool trigger = false;
  float triggerRadius = 1.5f;
  // false = starts hidden/inactive (can be shown later with a flow "activate"/"spawn" event; saved as "active": false)
  bool active = true;
  // deterministic decorative particle emitter (Sprint 11): emits additive billboard "motes" around the entity.
  // Uses color/emissive above for particle appearance; inactive entities emit nothing.
  bool emitter = false;
  float emitRate = 8.0f;    // particles per second
  float emitLife = 1.6f;    // particle lifetime (seconds)
  float emitSpeed = 0.7f;   // radial launch speed (m/s)
  float emitSize = 0.11f;   // particle scale
  float emitRise = 0.4f;    // upward drift added to launch velocity (m/s)
  float emitRadius = 0.3f;  // spawn sphere radius around entity pos
  float emitGravity = 0.0f; // vertical acceleration (m/s^2, negative = fall)
  float emitDrag = 0.0f;    // velocity damping per second (0 = none)
  // Sprint 38: optional particle sprite texture (PNG, empty = default round glow) and fade-in seconds.
  float emitFadeIn = kEmitFadeInDefault;
  // Sprint 39: soft particle depth fade distance (meters, 0 = disabled). Particles fade out as they approach
  // opaque geometry within this distance of the camera view depth, hiding hard depth-test intersections.
  float emitSoftDistance = kEmitSoftDistanceDefault;
  std::string emitTexture;
  int emitTextureId = -1;   // integer asset handle assigned at Game::load(); not saved to JSON

  // motion (decorative)
  float bobAmp = 0.0f;
  float bobFreq = 0.0f;
  float spinSpeed = 0.0f;

  // Sprint 32: skinned glTF animation clip playback. Time is derived from the simulation clock
  // (animStart + Game::time * animSpeed), so pause / reset / save-load stay deterministic.
  bool anim = false;          // true when the entity has an "anim" object
  std::string animClip;       // clip (animation) name from the glTF file
  bool animLoop = true;       // wrap clip time at the clip duration (false = clamp to the last key)
  float animSpeed = 1.0f;     // clip time scale (negative plays backwards)
  float animStart = 0.0f;     // clip time offset in seconds at Game::time == 0
  float animFade = 0.0f;      // Sprint 33: crossfade seconds when flow action "anim" switches the clip (0 = instant)
  // Sprint 40: optional move clip played automatically while the entity moves (empty = disabled, base clip only).
  std::string animMoveClip;
  float animMoveThreshold = 0.5f;  // horizontal speed (units/s) above which the move clip is selected
};

// Sprint 33: maximum crossfade duration (seconds) accepted for entity anim.fade.
static constexpr float kAnimFadeMax = 10.0f;
// Maximum number of outgoing clips kept while crossfades overlap (the oldest one is dropped beyond this).
static constexpr int kAnimOutgoingMax = 8;
// Sprint 40: move clip speed threshold (units/s) accepted for entity anim.moveThreshold and its hysteresis factor.
// Auto selection enters the move clip strictly above moveThreshold and returns to the base clip at or below
// kAnimMoveExitFactor * moveThreshold, so speeds hovering around the threshold do not flicker every frame.
static constexpr float kAnimMoveThresholdDefault = 0.5f;
static constexpr float kAnimMoveThresholdMin = 0.0f;
static constexpr float kAnimMoveThresholdMax = 50.0f;
static constexpr float kAnimMoveExitFactor = 0.8f;

// Declarative game-flow event (Sprint 6): when a deterministic condition fires, run an action on an entity.
//   when:   "time:<seconds>" | "frame:<n>" | "collected:<n>" | "cleared"
//           | "trigger:<entityId>:enter" | "trigger:<entityId>:exit"
//   action: "activate" | "deactivate" (non-player only) | "spawn" (activate an initially inactive entity,
//           optionally moving it to "at" and resetting its dynamic body / velocity)
//           | "anim" (Sprint 33: switch an animated entity's runtime clip to "clip", crossfading over
//           the target's anim.fade seconds; the new clip starts at its anim.start offset at switch time)
struct FlowEventDef {
  std::string when;
  std::string action;
  std::string target;  // entity id (for "sound": playback position)
  std::string sound;   // SFX name from scene.audio.sfx (required when action == "sound", Sprint 30)
  std::string clip;    // Sprint 33: animation clip name for action "anim" (empty for other actions)
  bool hasPos = false;
  Vec3 pos{0.0f, 0.0f, 0.0f};
};

// Post-clear scene transition (flow.nextScene / flow.nextDelay): delay bounds in seconds and default.
static constexpr float kNextSceneDelayDefault = 1.0f;
static constexpr float kNextSceneDelayMin = 0.0f;
static constexpr float kNextSceneDelayMax = 60.0f;

struct SceneDef {
  std::string name;
  float arenaHalf = 13.0f;
  int seed = 1;
  bool titleScreen = false;  // interactive play starts on a title screen (HUD widgets with visible="title")
  // Post-clear transition: nextScene is a scene JSON path (absolute, or relative to the current scene's
  // directory first and then to the project root); empty = no transition. nextDelay = seconds after clear.
  std::string nextScene;
  float nextDelay = kNextSceneDelayDefault;
  std::vector<FlowEventDef> flowEvents;
  CameraCfg camera;
  PlayerCfg player;
  RenderCfg render;
  HudCfg hud;
  AudioCfg audio;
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
