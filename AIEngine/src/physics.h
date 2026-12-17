#pragma once
#include "vecmath.h"
#include <memory>
#include <vector>

// Jolt Physics wrapper (Sprint 2): static boxes, dynamic spheres/boxes, a kinematic character
// (JPH::CharacterVirtual) and ray casts. Single-threaded job system for deterministic simulation.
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
  int addStaticBox(const Vec3& center, const Vec3& halfExtents);
  int addDynamicSphere(const Vec3& pos, float radius, const Vec3& velocity, float restitution, float friction = 0.6f);
  int addDynamicBox(const Vec3& pos, const Vec3& halfExtents, const Vec3& velocity, float restitution,
                    float friction = 0.6f);

  // Advances rigid body simulation by dt (fixed step).
  void step(float dt);

  Vec3 bodyPosition(int handle) const;
  Vec3 bodyLinearVelocity(int handle) const;

  // Kinematic character controller (sphere shape). Collides with static geometry only.
  int addCharacter(const Vec3& pos, float radius);
  void characterSetLinearVelocity(int character, const Vec3& velocity);
  void characterStep(int character, float dt, float gravityY);
  Vec3 characterPosition(int character) const;
  bool characterSupported(int character) const;

  // Ray cast (direction is normalized internally). Returns true when something is hit within maxDist.
  bool raycast(const Vec3& origin, const Vec3& direction, float maxDist, Vec3* outHitPoint = nullptr) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
