#pragma once
#include "vecmath.h"
#include <cstdint>
#include <memory>
#include <vector>

// Contact begin/end events reported by Jolt's ContactListener (only rigid bodies; CharacterVirtual is
// kinematic and does not generate contact events - use sphere triggers for player interactions).
// userA/userB are the userData values passed when the bodies were created (kWorldUserData for world geometry).
struct PhysicsContactEvent {
  uint32_t userA = 0;
  uint32_t userB = 0;
  bool began = false;
};

inline constexpr uint32_t kWorldUserData = 0xFFFFFFFFu;

// Jolt Physics wrapper (Sprint 2): static boxes, dynamic spheres/boxes, a kinematic character
// (JPH::CharacterVirtual), ray casts and contact events. Single-threaded job system for deterministic simulation.
class PhysicsWorld {
public:
  PhysicsWorld();
  ~PhysicsWorld();
  PhysicsWorld(const PhysicsWorld&) = delete;
  PhysicsWorld& operator=(const PhysicsWorld&) = delete;
  PhysicsWorld(PhysicsWorld&&) noexcept;
  PhysicsWorld& operator=(PhysicsWorld&&) noexcept;

  // Creates the Jolt world with a floor and invisible boundary walls around the arena.
  void init(float arenaHalf, float worldGravityY);
  void shutdown();
  bool initialized() const;

  // Static / dynamic rigid bodies. Returned handles index internal body storage (-1 on failure).
  // userData is carried through to PhysicsContactEvent (default: kWorldUserData).
  int addStaticBox(const Vec3& center, const Vec3& halfExtents, uint32_t userData = kWorldUserData);
  int addDynamicSphere(const Vec3& pos, float radius, const Vec3& velocity, float restitution, float friction = 0.6f,
                       uint32_t userData = kWorldUserData);
  int addDynamicBox(const Vec3& pos, const Vec3& halfExtents, const Vec3& velocity, float restitution,
                    float friction = 0.6f, uint32_t userData = kWorldUserData);

  // Advances rigid body simulation by dt (fixed step). Contact events collected during the step can be
  // drained with takeContactEvents().
  void step(float dt);

  // Returns (and clears) the contact events recorded since the last call.
  std::vector<PhysicsContactEvent> takeContactEvents();

  Vec3 bodyPosition(int handle) const;
  Vec3 bodyLinearVelocity(int handle) const;
  // Restores a rigid body transform / velocity (used when loading a save game).
  void bodySetPosition(int handle, const Vec3& pos, const Vec3& velocity);
  // Teleports a body without changing its velocity (static solid colliders moved by flow "spawn ... at").
  void bodySetTransform(int handle, const Vec3& pos);
  // Adds / removes a body from the simulation without destroying it (colliders of inactive solid entities).
  void bodySetEnabled(int handle, bool enabled);

  // Kinematic character controller (sphere shape). Collides with static geometry only.
  int addCharacter(const Vec3& pos, float radius);
  void characterSetLinearVelocity(int character, const Vec3& velocity);
  void characterStep(int character, float dt, float gravityY);
  Vec3 characterPosition(int character) const;
  void characterSetPosition(int character, const Vec3& pos);
  bool characterSupported(int character) const;

  // Ray cast (direction is normalized internally). Returns true when something is hit within maxDist.
  // staticOnly restricts the test to static geometry (floor, walls, solid colliders) - used for camera collision.
  bool raycast(const Vec3& origin, const Vec3& direction, float maxDist, Vec3* outHitPoint = nullptr,
               bool staticOnly = false) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
