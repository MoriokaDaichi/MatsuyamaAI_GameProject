#include "game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

void Game::load(const SceneDef& def) {
  scene = def;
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

  int orbCounter = 0;
  for (int i = 0; i < (int)scene.entities.size(); ++i) {
    const EntityDef& d = scene.entities[i];
    Entity e;
    e.def = d;
    e.pos = d.pos;
    e.vel = d.velocity;
    e.yaw = 0.0f;
    e.phase = 0.0f;
    e.active = true;
    if (d.collectible) {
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
  updateCamera();

  // Rebuild the Jolt physics world: floor + invisible walls, dynamic rigid bodies, player character.
  physics_.init(scene.arenaHalf, -20.0f);
  entityBody_.assign(entities.size(), -1);
  for (int i = 0; i < (int)entities.size(); ++i) {
    const EntityDef& d = scene.entities[i];
    if (i == playerIndex || !d.dynamic) continue;
    entityBody_[i] = physics_.addDynamicSphere(d.pos, d.radius, d.velocity, d.restitution, 0.6f);
  }
  playerCharacter_ = physics_.addCharacter(entities[playerIndex].pos, playerRadius);
}

void Game::step(const InputState& inRaw, float dt) {
  frame++;
  time += dt;

  if (playerIndex < 0 || playerIndex >= (int)entities.size()) return;
  Entity& p = entities[playerIndex];

  InputState in = inRaw;
  float inMag = std::sqrt(in.x * in.x + in.z * in.z);
  if (inMag > 1.0f) {
    in.x /= inMag;
    in.z /= inMag;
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
    while (delta > 3.14159265f) delta -= 6.2831853f;
    while (delta < -3.14159265f) delta += 6.2831853f;
    playerYaw += delta * std::min(1.0f, 12.0f * dt);
  }

  // --- Dynamic rigid bodies (Jolt): step the world and read back sphere transforms.
  physics_.step(dt);
  for (int i = 0; i < (int)entities.size(); ++i) {
    if (i == playerIndex || entityBody_[i] < 0) continue;
    Entity& e = entities[i];
    e.pos = physics_.bodyPosition(entityBody_[i]);
    e.vel = physics_.bodyLinearVelocity(entityBody_[i]);
  }

  // --- Collectibles: bob, spin, and check pickup against the player.
  for (int i = 0; i < (int)entities.size(); ++i) {
    Entity& e = entities[i];
    if (!e.def.collectible || !e.active) continue;
    if (e.def.bobAmp != 0.0f || e.def.bobFreq != 0.0f) {
      e.pos.y = e.def.pos.y + e.def.bobAmp * std::sin(time * e.def.bobFreq + e.phase);
    }
    e.yaw += e.def.spinSpeed * dt;
    if (!cleared) {
      const float ddx = e.pos.x - p.pos.x;
      const float ddz = e.pos.z - p.pos.z;
      if (ddx * ddx + ddz * ddz <= e.def.collectRadius * e.def.collectRadius) {
        e.active = false;
        collected++;
        events.push_back(CollectEvent{e.def.id, frame, time});
      }
    }
  }

  if (!cleared && totalOrbs > 0 && collected >= totalOrbs) {
    cleared = true;
    framesSinceClear = 0;
  } else if (cleared) {
    framesSinceClear++;
  }

  updateCamera();
}

int Game::nearestOrbIndex() const {
  int best = -1;
  float bestD2 = 1e30f;
  const Vec3 p = entities[playerIndex].pos;
  for (int i = 0; i < (int)entities.size(); ++i) {
    const Entity& e = entities[i];
    if (!e.def.collectible || !e.active) continue;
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

void Game::updateCamera() {
  const Vec3 p = entities[playerIndex].pos;
  const Vec3 base(p.x, playerRadius, p.z);
  camera.eye = Vec3(base.x, base.y + scene.camera.height, base.z + scene.camera.distance);
  camera.target = Vec3(base.x, base.y + scene.camera.lookY, base.z + scene.camera.lookZ);
  camera.fovDeg = scene.camera.fovDeg;
}

void Game::buildDrawList(std::vector<DrawItem>& out) const {
  out.clear();
  out.reserve(entities.size());
  for (int i = 0; i < (int)entities.size(); ++i) {
    const Entity& e = entities[i];
    if (!e.active) continue;
    DrawItem d;
    d.mesh = e.def.mesh;
    d.pos = e.pos;
    d.scale = e.def.scale;
    d.color = e.def.color;
    d.emissive = e.def.emissive;
    d.yaw = (i == playerIndex) ? playerYaw : e.yaw;
    d.grid = e.def.grid;
    d.texture = e.def.texture;
    d.model = e.def.model;
    out.push_back(d);
  }
}
