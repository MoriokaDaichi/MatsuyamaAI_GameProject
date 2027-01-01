#include "game.h"

#include "asset_ids.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace {
constexpr float kPi = 3.14159265358979f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kLookYawSpeed = 2.2f;    // rad/s at full lookX
constexpr float kLookPitchSpeed = 1.4f;  // rad/s at full lookY

Vec3 lerpVec(const Vec3& a, const Vec3& b, float t) {
  return Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}
float lerpAngle(float a, float b, float t) {
  float d = b - a;
  while (d > kPi) d -= 2.0f * kPi;
  while (d < -kPi) d += 2.0f * kPi;
  return a + d * t;
}
}  // namespace

void Game::load(const SceneDef& def) {
  scene = def;
  // Sprint 23 (E): assign integer asset handles once per scene load (no GPU/Win32 dependency).
  for (EntityDef& e : scene.entities) {
    e.textureId = internTextureAsset(e.texture);
    e.normalTextureId = internTextureAsset(e.normalTexture);
    e.ormTextureId = internTextureAsset(e.ormTexture);
    e.modelId = internModelAsset(e.model);
    e.emitTextureId = internTextureAsset(e.emitTexture);
  }
  playerIndex = -1;
  for (int i = 0; i < (int)scene.entities.size(); ++i) {
    if (scene.entities[i].id == "player") {
      playerIndex = i;
      break;
    }
  }
  if (playerIndex < 0) throw std::runtime_error("scene: no entity with id 'player'");
  playerRadius = scene.player.radius;
  reset();
}

void Game::reset() {
  entities.clear();
  entities.reserve(scene.entities.size());
  totalOrbs = 0;
  collected = 0;
  cleared = false;
  framesSinceClear = 0;
  frame = 0;
  time = 0.0f;
  events.clear();
  triggerEvents.clear();
  contactEvents.clear();
  soundEvents.clear();
  flowFired_.assign(scene.flowEvents.size(), false);
  sceneTransitionFired_ = false;
  sceneTransitionPending_ = false;
  particles_.clear();
  emitAccum_.assign(scene.entities.size(), 0.0f);
  particleRng_ = 0x9E3779B9u ^ static_cast<uint32_t>(scene.seed);

  int orbCounter = 0;
  for (int i = 0; i < (int)scene.entities.size(); ++i) {
    const EntityDef& d = scene.entities[i];
    Entity e;
    e.def = d;
    e.pos = d.pos;
    e.vel = d.velocity;
    e.yaw = d.yawDeg * kDegToRad;
    e.phase = 0.0f;
    e.active = d.active;
    e.collected = false;
    e.triggerInside = false;
    e.animClip = d.animClip;
    e.animSwitchTime = 0.0f;
    e.animOutgoing.clear();
    e.animManualOverride = false;
    e.animMoveActive = false;
    // The player is never a collectible: if it were, it would pick itself up at frame 1 (distance 0) and vanish.
    if (d.collectible && i != playerIndex) {
      totalOrbs++;
      e.phase = (float)orbCounter * 0.77f;
      orbCounter++;
    }
    if (i == playerIndex) e.pos.y = playerRadius;
    entities.push_back(e);
  }

  playerVel = Vec3(0.0f, 0.0f, 0.0f);
  playerYaw = 0.0f;
  playerGrounded = true;
  camYawRad_ = scene.camera.yawDeg * kDegToRad;
  camPitchRad_ = clampf(scene.camera.pitchDeg * kDegToRad, -1.3f, 1.3f);
  shakeTime_ = 0.0f;

  // Rebuild the Jolt physics world: floor + invisible walls, dynamic rigid bodies, player character.
  physics_.init(scene.arenaHalf, -20.0f);
  entityBody_.assign(entities.size(), -1);
  for (int i = 0; i < (int)entities.size(); ++i) {
    const EntityDef& d = scene.entities[i];
    if (i == playerIndex) continue;
    const uint32_t userData = static_cast<uint32_t>(i);
    if (d.dynamic) {
      entityBody_[i] = physics_.addDynamicSphere(d.pos, d.radius, d.velocity, d.restitution, 0.6f, userData);
    } else if (d.solid) {
      // Static box collider for cube-mesh entities (half extents = scale * 0.5).
      entityBody_[i] = physics_.addStaticBox(d.pos, Vec3(d.scale.x * 0.5f, d.scale.y * 0.5f, d.scale.z * 0.5f), userData);
      syncSolidCollider(i);
    }
  }
  playerCharacter_ = physics_.addCharacter(entities[playerIndex].pos, playerRadius);
  updateCamera(InputState{}, 0.0f);
  snapInterpolation();
}

void Game::snapInterpolation() {
  for (Entity& e : entities) {
    e.prevPos = e.pos;
    e.prevYaw = e.yaw;
  }
  for (Particle& p : particles_) p.prevPos = p.pos;
  prevPlayerYaw = playerYaw;
  prevCamera = camera;
  prevTime = time;
}

void Game::step(const InputState& inRaw, float dt) {
  frame++;
  prevTime = time;
  time += dt;
  // Sprint 33: retire finished crossfades only once the interpolated render time (prevTime..time) has
  // passed their fade end. Removing them on simulated `time` alone snaps the last interpolated step.
  // Once a clip is fully replaced, everything below it is invisible too.
  for (Entity& e : entities) {
    for (size_t k = e.animOutgoing.size(); k-- > 0;) {
      if (prevTime < e.animOutgoing[k].fadeStart + e.animOutgoing[k].fadeDur) continue;
      e.animOutgoing.erase(e.animOutgoing.begin(), e.animOutgoing.begin() + static_cast<std::ptrdiff_t>(k) + 1);
      break;
    }
  }
  // Save previous-step render state before any simulation mutation (Sprint 22 interpolation; not hashed/saved).
  for (Entity& e : entities) {
    e.prevPos = e.pos;
    e.prevYaw = e.yaw;
  }
  for (Particle& p : particles_) p.prevPos = p.pos;
  prevPlayerYaw = playerYaw;
  prevCamera = camera;

  if (playerIndex < 0 || playerIndex >= (int)entities.size()) return;
  Entity& p = entities[playerIndex];

  InputState in = inRaw;
  // --- Camera rig look input (thirdPerson / firstPerson modes rotate the rig with lookX / lookY).
  const bool lookMode = cameraUsesLook(scene.camera.mode);
  if (lookMode) {
    camYawRad_ += in.lookX * kLookYawSpeed * dt;
    camPitchRad_ -= in.lookY * kLookPitchSpeed * dt;
    if (scene.camera.mode == "firstPerson") {
      camPitchRad_ = clampf(camPitchRad_, -1.2f, 1.2f);
    } else {
      camPitchRad_ = clampf(camPitchRad_, -0.25f, 1.25f);
    }
  }
  float inMag = std::sqrt(in.x * in.x + in.z * in.z);
  if (inMag > 1.0f) {
    in.x /= inMag;
    in.z /= inMag;
  }
  // Camera-relative movement for orbiting / first-person rigs: input (x = right, z = back) rotated by camera yaw.
  // At yaw 0 deg this is identical to world axes (x = +X, z = +Z), so the default camera and bots are unchanged.
  if (lookMode) {
    const float cy = std::cos(camYawRad_);
    const float sy = std::sin(camYawRad_);
    const float wx = cy * in.x - sy * in.z;
    const float wz = sy * in.x + cy * in.z;
    in.x = wx;
    in.z = wz;
  }

  // --- Player horizontal movement: accelerate toward desired velocity, then clamp to arena.
  {
    const float speed = scene.player.moveSpeed;
    const float dx = in.x * speed;
    const float dz = in.z * speed;
    const float dl = std::sqrt(dx * dx + dz * dz);
    const float rate = (dl > 0.01f) ? scene.player.accel : scene.player.decel;
    const float ex = dx - playerVel.x;
    const float ez = dz - playerVel.z;
    const float el = std::sqrt(ex * ex + ez * ez);
    const float maxStep = rate * dt;
    if (el <= maxStep || el < 1e-6f) {
      playerVel.x = dx;
      playerVel.z = dz;
    } else {
      playerVel.x += ex / el * maxStep;
      playerVel.z += ez / el * maxStep;
    }
  }

  // --- Character controller (Jolt CharacterVirtual): jump/gravity, move against floor and arena walls.
  if (in.jump && playerGrounded) {
    playerVel.y = scene.player.jumpSpeed;
    playerGrounded = false;
    soundEvents.push_back(SoundEvent{"jump", p.pos, 1.0f});
  }
  if (!playerGrounded) {
    playerVel.y += scene.player.gravity * dt;
  } else {
    playerVel.y = 0.0f;
  }
  physics_.characterSetLinearVelocity(playerCharacter_, playerVel);
  physics_.characterStep(playerCharacter_, dt, scene.player.gravity);
  {
    const Vec3 cp = physics_.characterPosition(playerCharacter_);
    const float limit = std::max(0.0f, scene.arenaHalf - playerRadius);
    p.pos.x = clampf(cp.x, -limit, limit);
    p.pos.z = clampf(cp.z, -limit, limit);
    p.pos.y = std::max(cp.y, playerRadius);
    playerGrounded = physics_.characterSupported(playerCharacter_);
    if (playerGrounded && playerVel.y < 0.0f) playerVel.y = 0.0f;
    // Drop velocity components when the safety clamp stops the character at an arena boundary.
    if (cp.x < -limit || cp.x > limit) playerVel.x = 0.0f;
    if (cp.z < -limit || cp.z > limit) playerVel.z = 0.0f;
  }

  // --- Facing direction (visual only).
  const float hSpeed = std::sqrt(playerVel.x * playerVel.x + playerVel.z * playerVel.z);
  if (hSpeed > 0.5f) {
    const float target = std::atan2(playerVel.x, playerVel.z);
    float delta = target - playerYaw;
    while (delta > kPi) delta -= 2.0f * kPi;
    while (delta < -kPi) delta += 2.0f * kPi;
    playerYaw += delta * std::min(1.0f, 12.0f * dt);
  }

  // --- Dynamic rigid bodies (Jolt): step the world and read back sphere transforms.
  physics_.step(dt);
  for (int i = 0; i < (int)entities.size(); ++i) {
    if (i == playerIndex || entityBody_[i] < 0 || !entities[i].def.dynamic) continue;
    Entity& e = entities[i];
    e.pos = physics_.bodyPosition(entityBody_[i]);
    e.vel = physics_.bodyLinearVelocity(entityBody_[i]);
  }

  // --- Sprint 40: automatic move clip selection from deterministic horizontal speed (after physics read-back,
  // before flow events so a flow action "anim" fired in the same step takes precedence).
  updateMoveAnim();

  // --- Rigid body contact events (Jolt ContactListener, drained every step).
  {
    auto idFor = [&](uint32_t u) -> const std::string& {
      if (u >= entities.size()) {
        static const std::string kWorld = "world";
        return kWorld;
      }
      return entities[static_cast<size_t>(u)].def.id;
    };
    for (const PhysicsContactEvent& pc : physics_.takeContactEvents()) {
      ContactEvent ce;
      ce.entityA = pc.userA < entities.size() ? static_cast<int>(pc.userA) : -1;
      ce.entityB = pc.userB < entities.size() ? static_cast<int>(pc.userB) : -1;
      ce.entityAId = idFor(pc.userA);
      ce.entityBId = idFor(pc.userB);
      ce.phase = pc.began ? "begin" : "end";
      ce.frame = frame;
      ce.time = time;
      contactEvents.push_back(ce);
    }
  }

  // --- Collectibles: bob, spin, and check pickup against the player.
  for (int i = 0; i < (int)entities.size(); ++i) {
    Entity& e = entities[i];
    if (i == playerIndex || !e.def.collectible || !e.active) continue;
    if (e.def.bobAmp != 0.0f || e.def.bobFreq != 0.0f) {
      e.pos.y = e.def.pos.y + e.def.bobAmp * std::sin(time * e.def.bobFreq + e.phase);
    }
    e.yaw += e.def.spinSpeed * dt;
    if (!cleared) {
      const float ddx = e.pos.x - p.pos.x;
      const float ddz = e.pos.z - p.pos.z;
      if (ddx * ddx + ddz * ddz <= e.def.collectRadius * e.def.collectRadius) {
        e.active = false;
        e.collected = true;
        syncSolidCollider(i);
        collected++;
        events.push_back(CollectEvent{e.def.id, frame, time});
        soundEvents.push_back(SoundEvent{"collect", e.pos, 1.0f});
        shakeTime_ = kShakeDuration;
      }
    }
  }

  // --- Trigger volumes: emit enter / exit events when the player crosses the sphere boundary.
  const size_t triggersBefore = triggerEvents.size();
  for (int i = 0; i < (int)entities.size(); ++i) {
    Entity& e = entities[i];
    if (!e.def.trigger || i == playerIndex || !e.active) continue;
    const float dx = p.pos.x - e.pos.x;
    const float dy = p.pos.y - e.pos.y;
    const float dz = p.pos.z - e.pos.z;
    const bool inside = (dx * dx + dy * dy + dz * dz) <= e.def.triggerRadius * e.def.triggerRadius;
    if (inside != e.triggerInside) {
      e.triggerInside = inside;
      triggerEvents.push_back(TriggerEvent{e.def.id, inside ? "enter" : "exit", frame, time});
      if (inside) soundEvents.push_back(SoundEvent{"trigger", e.pos, 0.8f});
    }
  }

  if (!cleared && totalOrbs > 0 && collected >= totalOrbs) {
    cleared = true;
    framesSinceClear = 0;
    soundEvents.push_back(SoundEvent{"clear", p.pos, 1.0f});
  } else if (cleared) {
    framesSinceClear++;
  }

  // --- Post-clear scene transition (flow.nextScene): deterministic delay measured in fixed steps since clear.
  if (cleared && !scene.nextScene.empty() && !sceneTransitionFired_) {
    const int delayFrames = static_cast<int>(
        std::lround(static_cast<double>(scene.nextDelay) * static_cast<double>(kFixedHz)));
    if (framesSinceClear >= std::max(0, delayFrames)) {
      sceneTransitionFired_ = true;
      sceneTransitionPending_ = true;
    }
  }

  // --- Declarative flow events (timers, collected thresholds, triggers, clear): activate/deactivate/spawn entities.
  updateFlowEvents(triggersBefore);

  updateParticles(dt);
  updateCamera(in, dt);
}

bool Game::takeSceneTransitionRequest() {
  if (!sceneTransitionPending_) return false;
  sceneTransitionPending_ = false;
  return true;
}

float Game::nextRand01() {
  uint32_t x = particleRng_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  particleRng_ = x;
  return static_cast<float>(x & 0xFFFFFFu) / 16777216.0f;
}

void Game::updateParticles(float dt) {
  if (emitAccum_.size() < entities.size()) emitAccum_.resize(entities.size(), 0.0f);
  // Age and integrate existing particles first (dead ones are dropped).
  for (Particle& p : particles_) {
    p.age += dt;
    if (p.drag > 0.0f) {
      const float damp = std::max(0.0f, 1.0f - p.drag * dt);
      p.vel.x *= damp;
      p.vel.y *= damp;
      p.vel.z *= damp;
    }
    p.vel.y += p.gravity * dt;
    p.pos.x += p.vel.x * dt;
    p.pos.y += p.vel.y * dt;
    p.pos.z += p.vel.z * dt;
  }
  particles_.erase(std::remove_if(particles_.begin(), particles_.end(),
                                  [](const Particle& p) { return p.age >= p.life; }),
                   particles_.end());

  // Emit new particles from active emitter entities.
  for (size_t i = 0; i < entities.size(); ++i) {
    const Entity& e = entities[i];
    if (!e.def.emitter || !e.active) continue;
    float& acc = emitAccum_[i];
    acc += e.def.emitRate * dt;
    while (acc >= 1.0f && particles_.size() < 512) {
      acc -= 1.0f;
      const float theta = nextRand01() * 6.2831853f;
      const float z = nextRand01() * 2.0f - 1.0f;
      const float rxy = std::sqrt(std::max(0.0f, 1.0f - z * z));
      const Vec3 dir{rxy * std::cos(theta), z, rxy * std::sin(theta)};
      const float spawnR = e.def.emitRadius * nextRand01();
      Particle p;
      p.pos = Vec3{e.pos.x + dir.x * spawnR, e.pos.y + dir.y * spawnR, e.pos.z + dir.z * spawnR};
      p.prevPos = p.pos;
      const float sp = e.def.emitSpeed * (0.5f + 0.8f * nextRand01());
      p.vel = Vec3{dir.x * sp, dir.y * sp + e.def.emitRise, dir.z * sp};
      p.life = e.def.emitLife * (0.75f + 0.5f * nextRand01());
      p.size = e.def.emitSize * (0.7f + 0.6f * nextRand01());
      p.phase = nextRand01() * 6.2831853f;
      p.color = e.def.color;
      p.emissive = e.def.emissive;
      p.emissiveIntensity = e.def.emissiveIntensity;
      p.gravity = e.def.emitGravity;
      p.drag = e.def.emitDrag;
      p.fadeIn = e.def.emitFadeIn;
      p.softDistance = e.def.emitSoftDistance;
      p.textureId = e.def.emitTextureId;
      particles_.push_back(p);
    }
    if (acc > 4.0f) acc = 4.0f;  // avoid burst after inactive periods / very low frame rates
  }
  // Inactive emitters drop any accumulated fractional emission.
  for (size_t i = 0; i < entities.size(); ++i) {
    if (!entities[i].def.emitter || !entities[i].active) emitAccum_[i] = 0.0f;
  }
}

int Game::findEntityIndex(const std::string& id) const {
  for (int i = 0; i < static_cast<int>(entities.size()); ++i) {
    if (entities[static_cast<size_t>(i)].def.id == id) return i;
  }
  return -1;
}

void Game::syncSolidCollider(int index) {
  const Entity& e = entities[static_cast<size_t>(index)];
  if (index == playerIndex || !e.def.solid || e.def.dynamic) return;
  physics_.bodySetEnabled(entityBody_[static_cast<size_t>(index)], e.active);
}

void Game::updateFlowEvents(size_t triggersBefore) {
  for (size_t i = 0; i < scene.flowEvents.size(); ++i) {
    const FlowEventDef& ev = scene.flowEvents[i];
    const std::string& w = ev.when;
    bool fire = false;
    if (w == "cleared") {
      if (!flowFired_[i] && cleared) {
        fire = true;
        flowFired_[i] = true;
      }
    } else if (w.rfind("time:", 0) == 0) {
      const double t = std::strtod(w.c_str() + 5, nullptr);
      if (!flowFired_[i] && static_cast<double>(time) >= t) {
        fire = true;
        flowFired_[i] = true;
      }
    } else if (w.rfind("frame:", 0) == 0) {
      const int f = std::atoi(w.c_str() + 6);
      if (!flowFired_[i] && frame >= f) {
        fire = true;
        flowFired_[i] = true;
      }
    } else if (w.rfind("collected:", 0) == 0) {
      const int n = std::atoi(w.c_str() + 10);
      if (!flowFired_[i] && collected >= n) {
        fire = true;
        flowFired_[i] = true;
      }
    } else if (w.rfind("trigger:", 0) == 0) {
      const size_t colon = w.rfind(':');
      if (colon == std::string::npos || colon <= 8) continue;
      const std::string id = w.substr(8, colon - 8);
      const std::string phase = w.substr(colon + 1);
      for (size_t k = triggersBefore; k < triggerEvents.size(); ++k) {
        if (triggerEvents[k].entityId == id && triggerEvents[k].phase == phase) {
          fire = true;
          break;
        }
      }
    }
    if (!fire) continue;
    const int idx = findEntityIndex(ev.target);
    if (idx < 0) continue;
    Entity& e = entities[static_cast<size_t>(idx)];
    if (ev.action == "sound") {
      // Flow-driven SFX: deterministic SoundEvent anchored at the target entity position (Sprint 30).
      if (!ev.sound.empty()) soundEvents.push_back(SoundEvent{ev.sound, e.pos, 1.0f});
    } else if (ev.action == "activate" || ev.action == "spawn") {
      // A collected pickup never comes back: picking it up twice would count twice toward the clear condition.
      if (e.active || e.collected) continue;
      e.active = true;
      e.triggerInside = false;
      if (ev.hasPos) {
        e.pos = ev.pos;
        e.prevPos = e.pos;
        e.prevYaw = e.yaw;
        if (idx == playerIndex) {
          playerVel = Vec3(0.0f, 0.0f, 0.0f);
          physics_.characterSetPosition(playerCharacter_, e.pos);
        } else {
          const int body = entityBody_[static_cast<size_t>(idx)];
          if (body >= 0) {
            if (e.def.dynamic) {
              e.vel = e.def.velocity;
              physics_.bodySetPosition(body, e.pos, e.vel);
            } else if (e.def.solid) {
              physics_.bodySetTransform(body, e.pos);
            }
          }
        }
      }
      syncSolidCollider(idx);
    } else if (ev.action == "deactivate") {
      if (idx == playerIndex) continue;  // the player cannot be hidden/deactivated
      e.active = false;
      e.triggerInside = false;
      syncSolidCollider(idx);
    } else if (ev.action == "anim") {
      // Sprint 33: switch the target's runtime clip. Same clip = no-op so repeated triggers do not restart it.
      // Sprint 40: a flow override wins over automatic move selection and latches until reset()/load.
      if (!e.def.anim || ev.clip.empty()) continue;
      e.animManualOverride = true;
      e.animMoveActive = false;
      switchAnimClip(e, ev.clip);
    }
  }
}

void Game::switchAnimClip(Entity& e, const std::string& clip) {
  if (!e.def.anim || clip.empty() || e.animClip == clip) return;
  if (e.def.animFade > 0.0f) {
    // Keep clips that are still fading: the new fade must start from the pose that is visible right now.
    e.animOutgoing.push_back(AnimFade{e.animClip, e.animSwitchTime, time, e.def.animFade});
    if (e.animOutgoing.size() > static_cast<size_t>(kAnimOutgoingMax)) e.animOutgoing.erase(e.animOutgoing.begin());
  } else {
    e.animOutgoing.clear();
  }
  e.animClip = clip;
  e.animSwitchTime = time;  // the new clip starts at its anim.start offset at the switch time
}

void Game::updateMoveAnim() {
  for (size_t i = 0; i < entities.size(); ++i) {
    Entity& e = entities[i];
    if (!e.def.anim || e.def.animMoveClip.empty() || e.animManualOverride) continue;
    // Horizontal speed in units/s: player velocity, dynamic sphere velocity, static entities stay at 0 (base clip).
    float hSpeed = 0.0f;
    if (i == static_cast<size_t>(playerIndex)) {
      hSpeed = std::sqrt(playerVel.x * playerVel.x + playerVel.z * playerVel.z);
    } else if (e.def.dynamic) {
      hSpeed = std::sqrt(e.vel.x * e.vel.x + e.vel.z * e.vel.z);
    }
    // Hysteresis: enter the move clip strictly above moveThreshold, fall back to the base clip at or below
    // kAnimMoveExitFactor * moveThreshold. At threshold 0 this is "any speed > 0 moves, speed 0 is idle".
    const float threshold = e.def.animMoveThreshold;
    const float exitSpeed = threshold * kAnimMoveExitFactor;
    const bool wantMove = e.animMoveActive ? (hSpeed > exitSpeed) : (hSpeed > threshold);
    if (wantMove == e.animMoveActive) continue;
    e.animMoveActive = wantMove;
    switchAnimClip(e, wantMove ? e.def.animMoveClip : e.def.animClip);
  }
}

Json Game::saveStateJson() const {
  auto vec3Json = [](const Vec3& v) {
    Json a = Json::makeArray();
    a.push(Json::makeNumber(v.x));
    a.push(Json::makeNumber(v.y));
    a.push(Json::makeNumber(v.z));
    return a;
  };
  Json j = Json::makeObject();
  j.set("version", Json::makeNumber(1));
  j.set("frame", Json::makeNumber(frame));
  j.set("time", Json::makeNumber(time));
  j.set("cleared", Json::makeBool(cleared));
  j.set("framesSinceClear", Json::makeNumber(framesSinceClear));
  j.set("collectedCount", Json::makeNumber(collected));

  const Entity& p = entities[playerIndex];
  Json pj = Json::makeObject();
  pj.set("pos", vec3Json(p.pos));
  pj.set("vel", vec3Json(playerVel));
  pj.set("yaw", Json::makeNumber(playerYaw));
  pj.set("grounded", Json::makeBool(playerGrounded));
  pj.set("camYaw", Json::makeNumber(camYawRad_));
  pj.set("camPitch", Json::makeNumber(camPitchRad_));
  j.set("player", pj);

  Json orbs = Json::makeArray();
  Json trigs = Json::makeArray();
  Json bodies = Json::makeArray();
  Json moved = Json::makeArray();
  Json activeOverrides = Json::makeArray();
  for (int i = 0; i < (int)entities.size(); ++i) {
    if (i == playerIndex) continue;
    const Entity& e = entities[i];
    if (e.def.collectible && e.collected) orbs.push(Json::makeString(e.def.id));
    if (e.def.trigger && e.triggerInside) trigs.push(Json::makeString(e.def.id));
    if (e.active != e.def.active) {
      Json ao = Json::makeObject();
      ao.set("id", Json::makeString(e.def.id));
      ao.set("active", Json::makeBool(e.active));
      activeOverrides.push(ao);
    }
    if (e.def.dynamic) {
      Json b = Json::makeObject();
      b.set("id", Json::makeString(e.def.id));
      b.set("pos", vec3Json(e.pos));
      b.set("vel", vec3Json(e.vel));
      bodies.push(b);
    } else if (e.pos.x != e.def.pos.x || e.pos.y != e.def.pos.y || e.pos.z != e.def.pos.z) {
      // Static / collectible entities moved at runtime by flow "spawn ... at" (bob orbs also differ in y).
      Json m = Json::makeObject();
      m.set("id", Json::makeString(e.def.id));
      m.set("pos", vec3Json(e.pos));
      moved.push(m);
    }
  }
  Json fired = Json::makeArray();
  for (size_t k = 0; k < flowFired_.size(); ++k) {
    if (flowFired_[k]) fired.push(Json::makeNumber(static_cast<double>(k)));
  }
  // Sprint 33: runtime animation clip overrides and in-progress crossfades (only entities differing from reset).
  Json animOverrides = Json::makeArray();
  for (int i = 0; i < (int)entities.size(); ++i) {
    const Entity& e = entities[i];
    if (!e.def.anim) continue;
    const bool differs = e.animClip != e.def.animClip || e.animSwitchTime != 0.0f || !e.animOutgoing.empty() ||
                         e.animManualOverride || e.animMoveActive;
    if (!differs) continue;
    Json a = Json::makeObject();
    a.set("id", Json::makeString(e.def.id));
    a.set("clip", Json::makeString(e.animClip));
    a.set("switch", Json::makeNumber(e.animSwitchTime));
    // Sprint 40: flow override latch and hysteresis state (written only when set; older saves omit them).
    if (e.animManualOverride) a.set("manual", Json::makeBool(true));
    if (e.animMoveActive) a.set("move", Json::makeBool(true));
    auto writeFade = [](Json& out, const AnimFade& f) {
      out.set("prevClip", Json::makeString(f.clip));
      out.set("prevSwitch", Json::makeNumber(f.switchTime));
      out.set("fadeStart", Json::makeNumber(f.fadeStart));
      out.set("fadeDur", Json::makeNumber(f.fadeDur));
    };
    if (!e.animOutgoing.empty()) writeFade(a, e.animOutgoing.back());
    if (e.animOutgoing.size() > 1) {
      Json older = Json::makeArray();  // clips below prevClip, oldest first
      for (size_t k = 0; k + 1 < e.animOutgoing.size(); ++k) {
        Json f = Json::makeObject();
        writeFade(f, e.animOutgoing[k]);
        older.push(f);
      }
      a.set("olderFades", older);
    }
    animOverrides.push(a);
  }
  j.set("collectedOrbs", orbs);
  j.set("activeOverrides", activeOverrides);
  j.set("activeTriggers", trigs);
  j.set("bodies", bodies);
  j.set("movedEntities", moved);
  j.set("flowFired", fired);
  j.set("animOverrides", animOverrides);
  return j;
}

bool Game::loadStateJson(const Json& j, std::string* errOut) {
  auto fail = [&](const std::string& msg) {
    if (errOut) *errOut = msg;
    return false;
  };
  if (!j.isObject()) return fail("state must be an object");
  if (!j.has("player") || !j.at("player").isObject()) return fail("state.player is missing");
  const Json& pj = j.at("player");
  auto readV3 = [](const Json& obj, const char* key, Vec3& out) -> bool {
    if (!obj.has(key)) return false;
    const Json& a = obj.at(key);
    if (!a.isArray() || a.size() != 3 || !a[0].isNumber() || !a[1].isNumber() || !a[2].isNumber()) return false;
    out = Vec3(a[0].f(0.0f), a[1].f(0.0f), a[2].f(0.0f));
    return true;
  };
  Vec3 ppos;
  Vec3 pvel;
  if (!readV3(pj, "pos", ppos) || !readV3(pj, "vel", pvel)) return fail("state.player.pos / vel are invalid");

  struct BodySave {
    std::string id;
    Vec3 pos;
    Vec3 vel;
  };
  std::vector<BodySave> bodies;
  if (j.has("bodies")) {
    if (!j.at("bodies").isArray()) return fail("state.bodies must be an array");
    for (const Json& b : j.at("bodies").arrayValue) {
      if (!b.isObject()) return fail("state.bodies entries must be objects");
      BodySave bs;
      bs.id = b.has("id") ? b.at("id").string("") : "";
      if (bs.id.empty() || !readV3(b, "pos", bs.pos) || !readV3(b, "vel", bs.vel)) return fail("state.bodies entry invalid");
      bodies.push_back(bs);
    }
  }
  struct MoveSave {
    std::string id;
    Vec3 pos;
  };
  std::vector<MoveSave> movedEntities;
  if (j.has("movedEntities")) {
    if (!j.at("movedEntities").isArray()) return fail("state.movedEntities must be an array");
    for (const Json& mj : j.at("movedEntities").arrayValue) {
      if (!mj.isObject()) return fail("state.movedEntities entries must be objects");
      MoveSave ms;
      ms.id = mj.has("id") ? mj.at("id").string("") : "";
      if (ms.id.empty() || !readV3(mj, "pos", ms.pos)) return fail("state.movedEntities entry invalid");
      movedEntities.push_back(ms);
    }
  }
  std::vector<std::string> inactiveOrbs;
  if (j.has("collectedOrbs")) {
    if (!j.at("collectedOrbs").isArray()) return fail("state.collectedOrbs must be an array");
    for (const Json& idj : j.at("collectedOrbs").arrayValue) {
      if (idj.isString()) inactiveOrbs.push_back(idj.string(""));
    }
  }
  std::vector<std::string> activeTriggers;
  if (j.has("activeTriggers")) {
    if (!j.at("activeTriggers").isArray()) return fail("state.activeTriggers must be an array");
    for (const Json& idj : j.at("activeTriggers").arrayValue) {
      if (idj.isString()) activeTriggers.push_back(idj.string(""));
    }
  }
  std::vector<std::pair<std::string, bool>> activeOverrides;
  if (j.has("activeOverrides")) {
    if (!j.at("activeOverrides").isArray()) return fail("state.activeOverrides must be an array");
    for (const Json& ao : j.at("activeOverrides").arrayValue) {
      if (!ao.isObject() || !ao.has("id") || !ao.at("id").isString() || !ao.has("active") || !ao.at("active").isBool())
        return fail("state.activeOverrides entry invalid");
      activeOverrides.emplace_back(ao.at("id").string(""), ao.at("active").boolean(false));
    }
  }
  // Sprint 33: optional runtime animation overrides / crossfade state (older saves omit this array).
  struct AnimSave {
    std::string id;
    std::string clip;
    float switchTime = 0.0f;
    std::vector<AnimFade> outgoing;
    bool manual = false;  // Sprint 40: flow action "anim" latched (disables automatic move clip selection)
    bool moveActive = false;  // Sprint 40: automatic selection hysteresis state
  };
  auto readAnimFlag = [](const Json& o, const char* key, bool& out) -> bool {
    if (!o.has(key)) return true;
    if (!o.at(key).isBool()) return false;
    out = o.at(key).boolean(false);
    return true;
  };
  auto readAnimNum = [](const Json& o, const char* key, float& out) -> bool {
    if (!o.has(key)) return true;
    if (!o.at(key).isNumber()) return false;
    out = o.at(key).f(0.0f);
    return std::isfinite(out);
  };
  auto readFade = [&](const Json& o, std::vector<AnimFade>& out) -> bool {
    AnimFade f;
    if (!o.has("prevClip") || !o.at("prevClip").isString()) return false;
    f.clip = o.at("prevClip").string("");
    if (!readAnimNum(o, "prevSwitch", f.switchTime) || !readAnimNum(o, "fadeStart", f.fadeStart) ||
        !readAnimNum(o, "fadeDur", f.fadeDur) || f.fadeDur < 0.0f)
      return false;
    if (!f.clip.empty() && f.fadeDur > 0.0f) out.push_back(f);
    return true;
  };
  std::vector<AnimSave> animOverrides;
  if (j.has("animOverrides")) {
    if (!j.at("animOverrides").isArray()) return fail("state.animOverrides must be an array");
    for (const Json& ao : j.at("animOverrides").arrayValue) {
      if (!ao.isObject() || !ao.has("id") || !ao.at("id").isString() || !ao.has("clip") || !ao.at("clip").isString())
        return fail("state.animOverrides entry invalid");
      AnimSave as;
      as.id = ao.at("id").string("");
      as.clip = ao.at("clip").string("");
      if (as.id.empty() || as.clip.empty() || !readAnimNum(ao, "switch", as.switchTime) ||
          !readAnimFlag(ao, "manual", as.manual) || !readAnimFlag(ao, "move", as.moveActive))
        return fail("state.animOverrides entry invalid");
      if (ao.has("olderFades")) {
        const Json& older = ao.at("olderFades");
        if (!older.isArray() || older.arrayValue.size() >= static_cast<size_t>(kAnimOutgoingMax))
          return fail("state.animOverrides entry invalid");
        for (const Json& f : older.arrayValue) {
          if (!f.isObject() || !readFade(f, as.outgoing)) return fail("state.animOverrides entry invalid");
        }
      }
      if (ao.has("prevClip") && !readFade(ao, as.outgoing)) return fail("state.animOverrides entry invalid");
      animOverrides.push_back(as);
    }
  }

  // Everything validated: rebuild the world and apply the saved state.
  reset();
  frame = std::max(0, j.has("frame") ? j.at("frame").i(0) : 0);
  time = std::max(0.0f, j.has("time") ? j.at("time").f(0.0f) : 0.0f);
  Entity& p = entities[playerIndex];
  p.pos = ppos;
  p.vel = pvel;
  playerVel = pvel;
  playerYaw = pj.has("yaw") ? pj.at("yaw").f(0.0f) : 0.0f;
  playerGrounded = pj.has("grounded") ? pj.at("grounded").boolean(false) : true;
  camYawRad_ = pj.has("camYaw") ? pj.at("camYaw").f(0.0f) : scene.camera.yawDeg * kDegToRad;
  camPitchRad_ = pj.has("camPitch") ? pj.at("camPitch").f(0.0f) : clampf(scene.camera.pitchDeg * kDegToRad, -1.3f, 1.3f);
  physics_.characterSetPosition(playerCharacter_, p.pos);

  // Active state overrides (flow-spawned initially-inactive entities, deactivated objects, collected orbs).
  for (const auto& ov : activeOverrides) {
    for (int i = 0; i < (int)entities.size(); ++i) {
      if (i == playerIndex || entities[i].def.id != ov.first) continue;
      entities[i].active = ov.second;
      break;
    }
  }
  // Collected collectibles (explicit flag: an initially-inactive pickup that was never spawned is not collected).
  collected = 0;
  for (const std::string& id : inactiveOrbs) {
    for (int i = 0; i < (int)entities.size(); ++i) {
      Entity& e = entities[i];
      if (i == playerIndex || !e.def.collectible || e.def.id != id) continue;
      if (!e.collected) {
        e.collected = true;
        collected++;
      }
      e.active = false;
      break;
    }
  }
  for (int i = 0; i < static_cast<int>(entities.size()); ++i) syncSolidCollider(i);
  for (int i = 0; i < (int)entities.size(); ++i) {
    Entity& e = entities[i];
    if (i == playerIndex || !e.def.trigger) continue;
    for (const std::string& id : activeTriggers) {
      if (e.def.id == id) {
        e.triggerInside = true;
        break;
      }
    }
  }
  for (const BodySave& bs : bodies) {
    for (int i = 0; i < (int)entities.size(); ++i) {
      if (i == playerIndex || !entities[i].def.dynamic || entities[i].def.id != bs.id) continue;
      entities[i].pos = bs.pos;
      entities[i].vel = bs.vel;
      if (entityBody_[i] >= 0) physics_.bodySetPosition(entityBody_[i], bs.pos, bs.vel);
    }
  }
  for (const MoveSave& ms : movedEntities) {
    for (int i = 0; i < (int)entities.size(); ++i) {
      if (i == playerIndex || entities[i].def.dynamic || entities[i].def.id != ms.id) continue;
      entities[i].pos = ms.pos;
      if (entities[i].def.solid && entityBody_[i] >= 0) physics_.bodySetTransform(entityBody_[i], ms.pos);
      break;
    }
  }
  cleared = j.has("cleared") ? j.at("cleared").boolean(false) : (totalOrbs > 0 && collected >= totalOrbs);
  framesSinceClear = cleared ? std::max(0, j.has("framesSinceClear") ? j.at("framesSinceClear").i(0) : 0) : 0;
  shakeTime_ = 0.0f;
  events.clear();
  triggerEvents.clear();
  contactEvents.clear();
  soundEvents.clear();
  if (j.has("flowFired") && j.at("flowFired").isArray()) {
    for (const Json& idx : j.at("flowFired").arrayValue) {
      const int k = idx.i(-1);
      if (k >= 0 && k < static_cast<int>(flowFired_.size())) flowFired_[static_cast<size_t>(k)] = true;
    }
  }
  for (const AnimSave& as : animOverrides) {
    for (Entity& e : entities) {
      if (e.def.id != as.id || !e.def.anim) continue;
      e.animClip = as.clip;
      e.animSwitchTime = as.switchTime;
      e.animOutgoing = as.outgoing;
      e.animManualOverride = as.manual;
      e.animMoveActive = as.moveActive;
      break;
    }
  }
  updateCamera(InputState{}, 0.0f);
  snapInterpolation();
  return true;
}

HudContext Game::hudContext() const {
  HudContext c;
  c.collected = collected;
  c.total = totalOrbs;
  c.remaining = std::max(0, totalOrbs - collected);
  c.frame = frame;
  c.time = time;
  c.cleared = cleared;
  return c;
}

int Game::nearestOrbIndex() const {
  int best = -1;
  float bestD2 = 1e30f;
  const Vec3 p = entities[playerIndex].pos;
  for (int i = 0; i < (int)entities.size(); ++i) {
    const Entity& e = entities[i];
    if (i == playerIndex || !e.def.collectible || !e.active) continue;
    const float dx = e.pos.x - p.x;
    const float dz = e.pos.z - p.z;
    const float d2 = dx * dx + dz * dz;
    if (d2 < bestD2) {
      bestD2 = d2;
      best = i;
    }
  }
  return best;
}

float Game::nearestOrbDist() const {
  const int idx = nearestOrbIndex();
  if (idx < 0) return 1e9f;
  const Vec3 p = entities[playerIndex].pos;
  const Entity& e = entities[idx];
  const float dx = e.pos.x - p.x;
  const float dz = e.pos.z - p.z;
  return std::sqrt(dx * dx + dz * dz);
}

void Game::updateCamera(const InputState& in, float dt) {
  (void)in;
  const CameraCfg& c = scene.camera;
  const Vec3 p = entities[playerIndex].pos;
  if (c.mode == "thirdPerson") {
    const float cy = std::cos(camYawRad_);
    const float sy = std::sin(camYawRad_);
    const float cp = std::cos(camPitchRad_);
    const float sp = std::sin(camPitchRad_);
    // Forward direction of the rig: yaw 0 looks toward -Z. Positive pitch looks down.
    const Vec3 fwd(sy * cp, -sp, -cy * cp);
    const Vec3 target(p.x, p.y + c.lookY, p.z);
    float dist = std::max(1.0f, c.distance);
    Vec3 eye = target - fwd * dist;
    if (c.wallAvoid) {
      // Cast from the look-at target toward the desired eye position; pull the camera in front of static walls.
      const Vec3 towardEye = fwd * -1.0f;
      Vec3 hit;
      if (physics_.raycast(target, towardEye, dist + 0.3f, &hit, true)) {
        const float hitDist = vlen(hit - target);
        dist = clampf(hitDist - 0.3f, 0.6f, dist);
        eye = target - fwd * dist;
      }
      if (eye.y < 0.3f) eye.y = 0.3f;
    }
    camera.eye = eye;
    camera.target = target;
  } else if (c.mode == "firstPerson") {
    const float cy = std::cos(camYawRad_);
    const float sy = std::sin(camYawRad_);
    const float cp = std::cos(camPitchRad_);
    const float sp = std::sin(camPitchRad_);
    const Vec3 fwd(sy * cp, -sp, -cy * cp);
    camera.eye = Vec3(p.x, p.y + c.eyeHeight, p.z);
    camera.target = camera.eye + fwd;
  } else if (c.mode == "orbit") {
    const float radius = std::max(6.0f, c.distance);
    const float ang = camYawRad_ + time * c.orbitSpeedDeg * kDegToRad;
    camera.eye = Vec3(std::sin(ang) * radius, c.height, std::cos(ang) * radius);
    camera.target = Vec3(0.0f, c.lookY, 0.0f);
  } else {
    // Legacy fixed-offset follow camera (Sprint 0/1 default, preserved exactly for existing scenes/bots).
    const Vec3 base(p.x, playerRadius, p.z);
    camera.eye = Vec3(base.x, base.y + c.height, base.z + c.distance);
    camera.target = Vec3(base.x, base.y + c.lookY, base.z + c.lookZ);
  }
  camera.fovDeg = c.fovDeg;

  // Deterministic collect / landing shake: short decaying sinusoid applied to eye and target.
  if (shakeTime_ > 0.0f) {
    shakeTime_ = std::max(0.0f, shakeTime_ - dt);
    const float k = shakeTime_ / kShakeDuration;
    const float amp = 0.11f * k * k;
    const float ox = std::sin(time * 61.0f) * amp;
    const float oy = std::sin(time * 73.0f + 1.3f) * amp;
    const float oz = std::sin(time * 47.0f + 2.1f) * amp;
    camera.eye.x += ox;
    camera.eye.y += oy;
    camera.eye.z += oz;
    camera.target.x += ox * 0.5f;
    camera.target.y += oy * 0.5f;
    camera.target.z += oz * 0.5f;
  }
}

CameraState Game::interpolatedCamera(float alpha) const {
  const float t = clampf(alpha, 0.0f, 1.0f);
  CameraState c;
  c.eye = lerpVec(prevCamera.eye, camera.eye, t);
  c.target = lerpVec(prevCamera.target, camera.target, t);
  c.fovDeg = prevCamera.fovDeg + (camera.fovDeg - prevCamera.fovDeg) * t;
  return c;
}

void Game::buildDrawList(std::vector<DrawItem>& out, float alpha) const {
  out.clear();
  out.reserve(entities.size() + particles_.size());
  const float t = clampf(alpha, 0.0f, 1.0f);
  // Sprint 34: animation clocks/blends use the same previous/current step interpolation as positions.
  // Keep the exact current time when alpha == 1 so non-interpolated callers (watch/Studio/bench) are unchanged.
  const float renderTime = t >= 1.0f ? time : prevTime + (time - prevTime) * t;
  for (int i = 0; i < (int)entities.size(); ++i) {
    const Entity& e = entities[i];
    if (!e.active) continue;
    if (i == playerIndex && scene.camera.mode == "firstPerson") continue;  // hide own mesh in first person
    DrawItem d;
    d.mesh = e.def.mesh;
    d.pos = lerpVec(e.prevPos, e.pos, t);
    d.scale = e.def.scale;
    d.color = e.def.color;
    d.emissive = e.def.emissive;
    d.emissiveIntensity = e.def.emissiveIntensity;
    d.metallic = e.def.metallic;
    d.roughness = e.def.roughness;
    d.opacity = e.def.modelId < 0 ? e.def.opacity : 1.0f;  // glTF/GLB models stay opaque for now
    d.yaw = (i == playerIndex) ? lerpAngle(prevPlayerYaw, playerYaw, t) : lerpAngle(e.prevYaw, e.yaw, t);
    d.grid = e.def.grid;
    d.textureId = e.def.textureId;
    d.normalTextureId = e.def.normalTextureId;
    d.ormTextureId = e.def.ormTextureId;
    d.modelId = e.def.modelId;
    if (e.def.anim) {
      d.anim = true;
      d.animClip = e.animClip;  // Sprint 33: runtime clip (flow action "anim" overrides the scene def)
      // Clamp elapsed time at 0: right after a clip switch renderTime can precede the switch time by up to one
      // step; without the clamp a looping clip would wrap to the end (old motion) for that frame.
      d.animClock = e.def.animStart + std::max(0.0f, renderTime - e.animSwitchTime) * e.def.animSpeed;
      d.animLoop = e.def.animLoop;
      // Layer k + 1 (the last one is the current clip) is weighted by the progress of the fade away from layer k.
      float blend = 1.0f;
      for (const AnimFade& f : e.animOutgoing) {
        AnimPoseLayer layer;
        layer.clip = f.clip;
        layer.clock = e.def.animStart + std::max(0.0f, renderTime - f.switchTime) * e.def.animSpeed;
        layer.blend = blend;
        d.animOutgoing.push_back(layer);
        blend = clampf((renderTime - f.fadeStart) / f.fadeDur, 0.0f, 1.0f);
      }
      d.animBlend = blend;
    }
    out.push_back(d);
  }
  // Additive billboard particles (Sprint 16): camera-facing quads rendered by ParticlePSMain in a blended pass.
  for (const Particle& p : particles_) {
    DrawItem d;
    d.mesh = MeshKind::Plane;
    d.sprite = true;
    d.pos = lerpVec(p.prevPos, p.pos, t);
    const float lifeT = clampf(p.life > 0.0f ? p.age / p.life : 1.0f, 0.0f, 1.0f);
    // Sprint 38: fade-in over fadeIn seconds, then smooth quadratic fade-out in the additive pass.
    // factor = smoothstep(0, fadeInFraction, lifeT) * (1 - lifeT)^2, where fadeInFraction = clamp(fadeIn / life, 0, 1).
    const float fadeInFraction = p.life > 0.0f ? clampf(p.fadeIn / p.life, 0.0f, 1.0f) : 0.0f;
    float fadeInK = 1.0f;  // fadeIn == 0: no fade-in (smoothstep with equal edges is not used)
    if (fadeInFraction > 0.0f) {
      const float x = clampf(lifeT / fadeInFraction, 0.0f, 1.0f);
      fadeInK = x * x * (3.0f - 2.0f * x);
    }
    const float fade = fadeInK * (1.0f - lifeT) * (1.0f - lifeT);
    const float s = p.size * (0.55f + 0.45f * (1.0f - lifeT)) * 2.6f;
    d.scale = Vec3(s, s, s);
    d.color = Vec3{p.color.x * fade, p.color.y * fade, p.color.z * fade};
    d.emissive = Vec3{p.emissive.x * fade, p.emissive.y * fade, p.emissive.z * fade};
    d.emissiveIntensity = p.emissiveIntensity;
    d.softDistance = p.softDistance;  // Sprint 39: soft depth fade distance (0 = hard depth-tested sprite)
    d.textureId = p.textureId;  // Sprint 38: emitter sprite texture (bound at t0 in the particle pass; -1 = white fallback)
    out.push_back(d);
  }
}
