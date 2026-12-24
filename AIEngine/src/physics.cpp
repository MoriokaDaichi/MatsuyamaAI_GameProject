#include "physics.h"

#include <Jolt/Jolt.h>

#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace {

constexpr JPH::ObjectLayer kLayerNonMoving = 0;
constexpr JPH::ObjectLayer kLayerMoving = 1;
const JPH::BroadPhaseLayer kBpNonMoving(0);
const JPH::BroadPhaseLayer kBpMoving(1);

constexpr JPH::uint kMaxBodies = 2048;
constexpr JPH::uint kMaxBodyPairs = 2048;
constexpr JPH::uint kMaxContactConstraints = 2048;
constexpr float kFloorHalfExtent = 60.0f;
constexpr float kWallHeight = 4.0f;
constexpr float kWallThickness = 0.5f;
constexpr float kWakeMargin = 0.05f;  // extra reach when waking bodies that touch a removed collider

class BpLayerInterface final : public JPH::BroadPhaseLayerInterface {
public:
  JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
  JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
    return inLayer == kLayerNonMoving ? kBpNonMoving : kBpMoving;
  }
  const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override { return "Layer"; }
};

class ObjectVsBpFilter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
    if (inLayer2 == kBpNonMoving) return inLayer1 == kLayerMoving;
    return true;
  }
};

class ObjectPairFilter final : public JPH::ObjectLayerPairFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer, JPH::ObjectLayer) const override { return true; }
};

// Character controller collides with static geometry (floor, walls) only; dynamic bouncers pass through.
class StaticOnlyObjectFilter final : public JPH::ObjectLayerFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer inLayer) const override { return inLayer == kLayerNonMoving; }
};

// Collects contact begin/end events for rigid bodies. Safe to push without locking because the world runs
// on a single-threaded job system (all callbacks happen on the thread that calls PhysicsWorld::step).
class ContactCollector final : public JPH::ContactListener {
public:
  const JPH::PhysicsSystem* system = nullptr;
  std::vector<PhysicsContactEvent> events;

  void OnContactAdded(const JPH::Body& inBody1, const JPH::Body& inBody2, const JPH::ContactManifold&,
                      JPH::ContactSettings&) override {
    events.push_back(PhysicsContactEvent{static_cast<uint32_t>(inBody1.GetUserData()),
                                         static_cast<uint32_t>(inBody2.GetUserData()), true});
  }

  void OnContactRemoved(const JPH::SubShapeIDPair& inPair) override {
    uint32_t u1 = kWorldUserData;
    uint32_t u2 = kWorldUserData;
    if (system) {
      const JPH::BodyLockInterfaceNoLock& lock = system->GetBodyLockInterfaceNoLock();
      const JPH::Body* b1 = lock.TryGetBody(inPair.GetBody1ID());
      const JPH::Body* b2 = lock.TryGetBody(inPair.GetBody2ID());
      if (b1) u1 = static_cast<uint32_t>(b1->GetUserData());
      if (b2) u2 = static_cast<uint32_t>(b2->GetUserData());
    }
    events.push_back(PhysicsContactEvent{u1, u2, false});
  }
};

JPH::Vec3 toJolt(const Vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }

Vec3 fromJoltVec(const JPH::Vec3& v) { return Vec3(v.GetX(), v.GetY(), v.GetZ()); }

Vec3 fromJoltR(const JPH::RVec3& v) { return Vec3(static_cast<float>(v.GetX()), static_cast<float>(v.GetY()), static_cast<float>(v.GetZ())); }

}  // namespace

struct PhysicsWorld::Impl {
  JPH::TempAllocatorImpl tempAllocator{4 * 1024 * 1024};
  JPH::JobSystemSingleThreaded jobSystem{JPH::cMaxPhysicsJobs};
  BpLayerInterface bpLayers;
  ObjectVsBpFilter objectVsBp;
  ObjectPairFilter objectPair;
  JPH::PhysicsSystem physics;
  ContactCollector contactCollector;
  std::vector<JPH::BodyID> bodies;
  std::vector<JPH::Ref<JPH::CharacterVirtual>> characters;
  StaticOnlyObjectFilter staticOnlyFilter;

  JPH::BodyInterface& bodyInterface() { return physics.GetBodyInterface(); }
};

PhysicsWorld::PhysicsWorld() = default;
PhysicsWorld::~PhysicsWorld() = default;
PhysicsWorld::PhysicsWorld(PhysicsWorld&&) noexcept = default;
PhysicsWorld& PhysicsWorld::operator=(PhysicsWorld&&) noexcept = default;

bool PhysicsWorld::initialized() const { return impl_ != nullptr; }

void PhysicsWorld::shutdown() { impl_.reset(); }

void PhysicsWorld::init(float arenaHalf, float worldGravityY) {
  impl_.reset();
  // Jolt requires type registration once per process.
  static const bool registered = []() {
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
    return true;
  }();
  (void)registered;

  auto impl = std::make_unique<Impl>();
  impl->physics.Init(kMaxBodies, 0, kMaxBodyPairs, kMaxContactConstraints, impl->bpLayers, impl->objectVsBp,
                     impl->objectPair);
  impl->contactCollector.system = &impl->physics;
  impl->physics.SetContactListener(&impl->contactCollector);
  impl->physics.SetGravity(JPH::Vec3(0.0f, worldGravityY, 0.0f));
  impl_ = std::move(impl);

  // Floor (top surface at y = 0) and invisible arena boundary walls.
  addStaticBox(Vec3(0.0f, -0.5f, 0.0f), Vec3(kFloorHalfExtent, 0.5f, kFloorHalfExtent));
  const float wallCenter = arenaHalf + kWallThickness;
  const float wallSpan = arenaHalf + 2.0f * kWallThickness;
  addStaticBox(Vec3(wallCenter, kWallHeight, 0.0f), Vec3(kWallThickness, kWallHeight, wallSpan));
  addStaticBox(Vec3(-wallCenter, kWallHeight, 0.0f), Vec3(kWallThickness, kWallHeight, wallSpan));
  addStaticBox(Vec3(0.0f, kWallHeight, wallCenter), Vec3(wallSpan, kWallHeight, kWallThickness));
  addStaticBox(Vec3(0.0f, kWallHeight, -wallCenter), Vec3(wallSpan, kWallHeight, kWallThickness));
}

int PhysicsWorld::addStaticBox(const Vec3& center, const Vec3& halfExtents, uint32_t userData) {
  if (!impl_) return -1;
  JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(toJolt(halfExtents));
  JPH::BodyCreationSettings settings(shape, JPH::RVec3(center.x, center.y, center.z), JPH::Quat::sIdentity(),
                                     JPH::EMotionType::Static, kLayerNonMoving);
  settings.mUserData = userData;
  JPH::BodyInterface& bi = impl_->bodyInterface();
  const JPH::BodyID id = bi.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
  impl_->bodies.push_back(id);
  return static_cast<int>(impl_->bodies.size() - 1);
}

int PhysicsWorld::addDynamicSphere(const Vec3& pos, float radius, const Vec3& velocity, float restitution, float friction,
                                     uint32_t userData) {
  if (!impl_) return -1;
  JPH::RefConst<JPH::Shape> shape = new JPH::SphereShape(radius);
  JPH::BodyCreationSettings settings(shape, JPH::RVec3(pos.x, pos.y, pos.z), JPH::Quat::sIdentity(),
                                     JPH::EMotionType::Dynamic, kLayerMoving);
  settings.mRestitution = restitution;
  settings.mFriction = friction;
  settings.mLinearVelocity = toJolt(velocity);
  settings.mLinearDamping = 0.12f;
  settings.mAngularDamping = 0.25f;
  settings.mUserData = userData;
  JPH::BodyInterface& bi = impl_->bodyInterface();
  const JPH::BodyID id = bi.CreateAndAddBody(settings, JPH::EActivation::Activate);
  impl_->bodies.push_back(id);
  return static_cast<int>(impl_->bodies.size() - 1);
}

int PhysicsWorld::addDynamicBox(const Vec3& pos, const Vec3& halfExtents, const Vec3& velocity, float restitution,
                                float friction, uint32_t userData) {
  if (!impl_) return -1;
  JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(toJolt(halfExtents));
  JPH::BodyCreationSettings settings(shape, JPH::RVec3(pos.x, pos.y, pos.z), JPH::Quat::sIdentity(),
                                     JPH::EMotionType::Dynamic, kLayerMoving);
  settings.mRestitution = restitution;
  settings.mFriction = friction;
  settings.mLinearVelocity = toJolt(velocity);
  settings.mLinearDamping = 0.12f;
  settings.mAngularDamping = 0.25f;
  settings.mUserData = userData;
  JPH::BodyInterface& bi = impl_->bodyInterface();
  const JPH::BodyID id = bi.CreateAndAddBody(settings, JPH::EActivation::Activate);
  impl_->bodies.push_back(id);
  return static_cast<int>(impl_->bodies.size() - 1);
}

void PhysicsWorld::step(float dt) {
  if (!impl_) return;
  impl_->physics.Update(dt, 1, &impl_->tempAllocator, &impl_->jobSystem);
}

std::vector<PhysicsContactEvent> PhysicsWorld::takeContactEvents() {
  if (!impl_) return {};
  std::vector<PhysicsContactEvent> out;
  out.swap(impl_->contactCollector.events);
  return out;
}

Vec3 PhysicsWorld::bodyPosition(int handle) const {
  if (!impl_ || handle < 0 || handle >= static_cast<int>(impl_->bodies.size())) return Vec3();
  return fromJoltR(impl_->physics.GetBodyInterface().GetPosition(impl_->bodies[static_cast<size_t>(handle)]));
}

Vec3 PhysicsWorld::bodyLinearVelocity(int handle) const {
  if (!impl_ || handle < 0 || handle >= static_cast<int>(impl_->bodies.size())) return Vec3();
  return fromJoltVec(impl_->physics.GetBodyInterface().GetLinearVelocity(impl_->bodies[static_cast<size_t>(handle)]));
}

void PhysicsWorld::bodySetPosition(int handle, const Vec3& pos, const Vec3& velocity) {
  if (!impl_ || handle < 0 || handle >= static_cast<int>(impl_->bodies.size())) return;
  const JPH::BodyID id = impl_->bodies[static_cast<size_t>(handle)];
  JPH::BodyInterface& bi = impl_->bodyInterface();
  bi.SetPosition(id, JPH::RVec3(pos.x, pos.y, pos.z), JPH::EActivation::Activate);
  bi.SetLinearVelocity(id, toJolt(velocity));
}

void PhysicsWorld::bodySetTransform(int handle, const Vec3& pos) {
  if (!impl_ || handle < 0 || handle >= static_cast<int>(impl_->bodies.size())) return;
  impl_->bodyInterface().SetPosition(impl_->bodies[static_cast<size_t>(handle)], JPH::RVec3(pos.x, pos.y, pos.z),
                                     JPH::EActivation::DontActivate);
}

void PhysicsWorld::bodySetEnabled(int handle, bool enabled) {
  if (!impl_ || handle < 0 || handle >= static_cast<int>(impl_->bodies.size())) return;
  const JPH::BodyID id = impl_->bodies[static_cast<size_t>(handle)];
  JPH::BodyInterface& bi = impl_->bodyInterface();
  if (bi.IsAdded(id) == enabled) return;
  if (enabled) {
    bi.AddBody(id, JPH::EActivation::DontActivate);
  } else {
    // Wake touching bodies first: a ball sleeping on this collider would otherwise keep floating.
    JPH::AABox bounds = bi.GetTransformedShape(id).GetWorldSpaceBounds();
    bounds.ExpandBy(JPH::Vec3::sReplicate(kWakeMargin));
    bi.ActivateBodiesInAABox(bounds, JPH::BroadPhaseLayerFilter(), JPH::ObjectLayerFilter());
    bi.RemoveBody(id);
  }
}

int PhysicsWorld::addCharacter(const Vec3& pos, float radius) {
  if (!impl_) return -1;
  JPH::Ref<JPH::CharacterVirtualSettings> settings = new JPH::CharacterVirtualSettings();
  settings->mMaxSlopeAngle = JPH::DegreesToRadians(46.0f);
  settings->mShape = new JPH::SphereShape(radius);
  settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -0.03f);
  settings->mMass = 70.0f;
  settings->mPredictiveContactDistance = 0.05f;
  JPH::Ref<JPH::CharacterVirtual> character =
      new JPH::CharacterVirtual(settings, JPH::RVec3(pos.x, pos.y, pos.z), JPH::Quat::sIdentity(), 0, &impl_->physics);
  impl_->characters.push_back(character);
  return static_cast<int>(impl_->characters.size() - 1);
}

void PhysicsWorld::characterSetLinearVelocity(int character, const Vec3& velocity) {
  if (!impl_ || character < 0 || character >= static_cast<int>(impl_->characters.size())) return;
  impl_->characters[static_cast<size_t>(character)]->SetLinearVelocity(toJolt(velocity));
}

void PhysicsWorld::characterStep(int character, float dt, float gravityY) {
  if (!impl_ || character < 0 || character >= static_cast<int>(impl_->characters.size())) return;
  JPH::CharacterVirtual::ExtendedUpdateSettings settings;
  settings.mStickToFloorStepDown = JPH::Vec3(0.0f, -0.25f, 0.0f);
  settings.mWalkStairsStepUp = JPH::Vec3::sZero();
  const JPH::BroadPhaseLayerFilter bpFilter;
  const JPH::BodyFilter bodyFilter;
  const JPH::ShapeFilter shapeFilter;
  impl_->characters[static_cast<size_t>(character)]->ExtendedUpdate(dt, JPH::Vec3(0.0f, gravityY, 0.0f), settings, bpFilter,
                                                                   impl_->staticOnlyFilter, bodyFilter, shapeFilter,
                                                                   impl_->tempAllocator);
}

Vec3 PhysicsWorld::characterPosition(int character) const {
  if (!impl_ || character < 0 || character >= static_cast<int>(impl_->characters.size())) return Vec3();
  return fromJoltR(impl_->characters[static_cast<size_t>(character)]->GetPosition());
}

void PhysicsWorld::characterSetPosition(int character, const Vec3& pos) {
  if (!impl_ || character < 0 || character >= static_cast<int>(impl_->characters.size())) return;
  impl_->characters[static_cast<size_t>(character)]->SetPosition(JPH::RVec3(pos.x, pos.y, pos.z));
}

bool PhysicsWorld::characterSupported(int character) const {
  if (!impl_ || character < 0 || character >= static_cast<int>(impl_->characters.size())) return false;
  return impl_->characters[static_cast<size_t>(character)]->IsSupported();
}

bool PhysicsWorld::raycast(const Vec3& origin, const Vec3& direction, float maxDist, Vec3* outHitPoint,
                             bool staticOnly) const {
  if (!impl_) return false;
  const float len = vlen(direction);
  if (len < 1e-6f || maxDist <= 0.0f) return false;
  const Vec3 n = Vec3(direction.x / len, direction.y / len, direction.z / len);
  const JPH::RRayCast ray(JPH::RVec3(origin.x, origin.y, origin.z), JPH::Vec3(n.x * maxDist, n.y * maxDist, n.z * maxDist));
  const JPH::RayCastSettings settings;
  JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> collector;
  if (staticOnly) {
    const JPH::BroadPhaseLayerFilter bpFilter;
    const StaticOnlyObjectFilter objectFilter;
    impl_->physics.GetNarrowPhaseQuery().CastRay(ray, settings, collector, bpFilter, objectFilter);
  } else {
    impl_->physics.GetNarrowPhaseQuery().CastRay(ray, settings, collector);
  }
  if (!collector.HadHit()) return false;
  if (outHitPoint) {
    const float dist = collector.mHit.mFraction * maxDist;
    *outHitPoint = Vec3(origin.x + n.x * dist, origin.y + n.y * dist, origin.z + n.z * dist);
  }
  return true;
}
