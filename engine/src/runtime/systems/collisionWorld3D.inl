// CollisionWorld3D: a frozen copy of solid bodies, queried from any thread.
// Included by physicsSystem3D.cpp, the one unit that includes Jolt (its build
// options are that file's: see engine/CMakeLists.txt), after Jolt.h and the
// headers below. Needs only Jolt and glm.

#include "engine/runtime/systems/collisionWorld3D.h"

#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <mutex>
#include <optional>

namespace sfs
{

namespace collisionWorld
{

void ready()
{
  static std::once_flag once;
  std::call_once(once,
                 []
                 {
                   JPH::RegisterDefaultAllocator();
                   JPH::Factory::sInstance = new JPH::Factory();
                   JPH::RegisterTypes();
                 });
}

// One layer for everything: a frozen world has no moving bodies to keep apart,
// and queries filter by the bodies' own layers (BodyFilter) instead.
class OneLayer final : public JPH::BroadPhaseLayerInterface
{
public:
  JPH::uint GetNumBroadPhaseLayers() const override { return 1; }
  JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer) const override
  {
    return JPH::BroadPhaseLayer(0);
  }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override
  {
    return "all";
  }
#endif
};
class AnyVsLayer final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer, JPH::BroadPhaseLayer) const override
  {
    return true;
  }
};
class AnyPair final : public JPH::ObjectLayerPairFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer, JPH::ObjectLayer) const override
  {
    return true;
  }
};

// A shape's primitive as Jolt sizes it (no smaller than MIN), and how it's
// placed in its body's frame. Exact: no rounded corners (a planner's
// centimetres are real ones).
struct Primitive
{
  CollisionShape3D::Kind kind = CollisionShape3D::Kind::Box;
  JPH::Vec3 halfExtent = JPH::Vec3::sZero(); // a box's
  float radius = 0.0f;                       // a sphere's or a capsule's
  float halfCylinder = 0.0f;                 // a capsule's
  JPH::Vec3 offset = JPH::Vec3::sZero();
  JPH::Quat turn = JPH::Quat::sIdentity();
};

Primitive primitiveOf(const CollisionShape3D& shape)
{
  constexpr float MIN = 0.005f;
  Primitive primitive;
  primitive.kind = shape.kind;
  primitive.offset = JPH::Vec3(shape.offset.x, shape.offset.y, shape.offset.z);
  primitive.turn = JPH::Quat(
      shape.rotation.x, shape.rotation.y, shape.rotation.z, shape.rotation.w);

  switch (shape.kind)
  {
  case CollisionShape3D::Kind::Box:
  {
    const glm::vec3 half = glm::max(shape.size * 0.5f, glm::vec3(MIN));
    primitive.halfExtent = JPH::Vec3(half.x, half.y, half.z);
    break;
  }
  case CollisionShape3D::Kind::Sphere:
    primitive.radius = std::max(shape.size.x, MIN);
    break;
  case CollisionShape3D::Kind::Capsule:
    primitive.radius = std::max(shape.size.x, MIN);
    primitive.halfCylinder =
        std::max(shape.size.y * 0.5f - primitive.radius, MIN);
    // (Jolt's stand along Y; ours along Z.)
    primitive.turn = primitive.turn * JPH::Quat::sRotation(JPH::Vec3::sAxisX(),
                                                           0.5f * JPH::JPH_PI);
    break;
  }

  return primitive;
}

JPH::RefConst<JPH::Shape> build(const CollisionShape3D& shape)
{
  const Primitive primitive = primitiveOf(shape);
  JPH::ShapeSettings::ShapeResult result;

  switch (primitive.kind)
  {
  case CollisionShape3D::Kind::Box:
    result = JPH::BoxShapeSettings(primitive.halfExtent, 0.0f).Create();
    break;
  case CollisionShape3D::Kind::Sphere:
    result = JPH::SphereShapeSettings(primitive.radius).Create();
    break;
  case CollisionShape3D::Kind::Capsule:
    result = JPH::CapsuleShapeSettings(primitive.halfCylinder, primitive.radius)
                 .Create();
    break;
  }

  if (result.HasError())
    return nullptr;

  if (primitive.offset == JPH::Vec3::sZero() &&
      primitive.turn == JPH::Quat::sIdentity())
    return result.Get();

  JPH::ShapeSettings::ShapeResult placed =
      JPH::RotatedTranslatedShapeSettings(
          primitive.offset, primitive.turn, result.Get())
          .Create();
  return placed.HasError() ? nullptr : placed.Get();
}

/**
 * One shape built in place, for a query that mustn't allocate: its primitive
 * stands at its own origin, and its offset and turn go into the pose it's
 * tried at.
 */
class LocalShape
{
public:
  /** Builds `shape`'s primitive. */
  explicit LocalShape(const CollisionShape3D& shape)
      : m_primitive(primitiveOf(shape))
  {
    switch (m_primitive.kind)
    {
    case CollisionShape3D::Kind::Box:
      m_shape = &m_box.emplace(m_primitive.halfExtent, 0.0f);
      break;
    case CollisionShape3D::Kind::Sphere:
      m_shape = &m_sphere.emplace(m_primitive.radius);
      break;
    case CollisionShape3D::Kind::Capsule:
      m_shape =
          &m_capsule.emplace(m_primitive.halfCylinder, m_primitive.radius);
      break;
    }

    // (Never freed through a reference: it isn't on Jolt's heap.)
    m_shape->SetEmbedded();
  }

  LocalShape(const LocalShape&) = delete;
  LocalShape& operator=(const LocalShape&) = delete;

  /**
   * Where the primitive's centre goes for the shape to be at a pose (its
   * centre of mass is its origin).
   * @param position the pose's position
   * @param rotation the pose's rotation
   * @return the primitive's world transform
   */
  JPH::RMat44 centreOfMass(const glm::vec3& position,
                           const glm::quat& rotation) const
  {
    const JPH::Quat turn =
        JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w).Normalized();
    return JPH::RMat44::sRotationTranslation(
        turn * m_primitive.turn,
        JPH::RVec3(position.x, position.y, position.z) +
            turn * m_primitive.offset);
  }

  /** @return the built primitive */
  const JPH::Shape* shape() const { return m_shape; }

private:
  Primitive m_primitive;
  std::optional<JPH::BoxShape> m_box;
  std::optional<JPH::SphereShape> m_sphere;
  std::optional<JPH::CapsuleShape> m_capsule;
  JPH::Shape* m_shape = nullptr;
};

JPH::RefConst<JPH::Shape> build(std::span<const CollisionShape3D> shapes)
{
  if (shapes.empty())
    return nullptr;

  if (shapes.size() == 1)
    return build(shapes.front());

  JPH::StaticCompoundShapeSettings compound;

  for (const CollisionShape3D& shape : shapes)
    if (JPH::RefConst<JPH::Shape> part = build(shape))
      compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), part);

  JPH::ShapeSettings::ShapeResult result = compound.Create();
  return result.HasError() ? nullptr : result.Get();
}

} // namespace collisionWorld

CollisionWorld3D::Probe::Probe(std::span<const CollisionShape3D> shapes)
{
  collisionWorld::ready();
  JPH::RefConst<JPH::Shape> shape = collisionWorld::build(shapes);

  if (!shape)
    return;

  // (Held by a shared_ptr that keeps the Jolt reference.)
  auto* held = new JPH::RefConst<JPH::Shape>(shape);
  m_shape = std::shared_ptr<const void>(
      held,
      [](const void* p)
      { delete static_cast<const JPH::RefConst<JPH::Shape>*>(p); });
}

struct CollisionWorld3D::Impl
{
  collisionWorld::OneLayer layers;
  collisionWorld::AnyVsLayer anyVsLayer;
  collisionWorld::AnyPair anyPair;
  JPH::PhysicsSystem physics;
  std::vector<Body> bodies;

  // Leaves out bodies not in `mask` and those whose ids are in `ignore`.
  class Filter final : public JPH::BodyFilter
  {
  public:
    Filter(const std::vector<Body>& bodies,
           uint32_t mask,
           std::span<const uint64_t> ignore)
        : m_bodies(bodies), m_mask(mask), m_ignore(ignore)
    {
    }
    bool ShouldCollideLocked(const JPH::Body& body) const override
    {
      const Body& b = m_bodies[static_cast<std::size_t>(body.GetUserData())];

      if ((m_mask & (1u << (b.layer & 31u))) == 0)
        return false;

      return std::find(m_ignore.begin(), m_ignore.end(), b.id) ==
             m_ignore.end();
    }

  private:
    const std::vector<Body>& m_bodies;
    uint32_t m_mask;
    std::span<const uint64_t> m_ignore;
  };

  // (Jolt places a query shape by its centre of mass, not its origin.)
  static JPH::RMat44 centreOfMass(const JPH::Shape* shape,
                                  const glm::vec3& position,
                                  const glm::quat& rotation)
  {
    return JPH::RMat44::sRotationTranslation(
               JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w)
                   .Normalized(),
               JPH::RVec3(position.x, position.y, position.z))
        .PreTranslated(shape->GetCenterOfMass());
  }

  static const JPH::Shape* shapeOf(const Probe& probe)
  {
    return probe.m_shape ? static_cast<const JPH::RefConst<JPH::Shape>*>(
                               probe.m_shape.get())
                               ->GetPtr()
                         : nullptr;
  }
};

CollisionWorld3D::CollisionWorld3D(std::span<const Body> bodies)
    : m(std::make_unique<Impl>())
{
  collisionWorld::ready();
  m->bodies.assign(bodies.begin(), bodies.end());
  const JPH::uint count = static_cast<JPH::uint>(m->bodies.size());
  // (No pairs or contacts ever: it's never stepped. Jolt's tables want a few
  // buckets all the same.)
  m->physics.Init(std::max<JPH::uint>(count, 1),
                  0,
                  64,
                  64,
                  m->layers,
                  m->anyVsLayer,
                  m->anyPair);
  JPH::BodyInterface& add = m->physics.GetBodyInterfaceNoLock();
  std::vector<JPH::BodyID> ids;
  ids.reserve(count);

  for (std::size_t i = 0; i < m->bodies.size(); ++i)
  {
    const Body& body = m->bodies[i];
    JPH::RefConst<JPH::Shape> shape = collisionWorld::build(body.shapes);

    if (!shape)
      continue;

    JPH::BodyCreationSettings settings(
        shape,
        JPH::RVec3(body.position.x, body.position.y, body.position.z),
        JPH::Quat(
            body.rotation.x, body.rotation.y, body.rotation.z, body.rotation.w)
            .Normalized(),
        JPH::EMotionType::Static,
        0);
    settings.mUserData = i;

    if (const JPH::Body* created = add.CreateBody(settings))
      ids.push_back(created->GetID());
  }

  if (!ids.empty())
  {
    JPH::BodyInterface::AddState state =
        add.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
    add.AddBodiesFinalize(ids.data(),
                          static_cast<int>(ids.size()),
                          state,
                          JPH::EActivation::DontActivate);
  }

  m->physics.OptimizeBroadPhase();
}

CollisionWorld3D::~CollisionWorld3D() = default;

bool CollisionWorld3D::overlaps(const Probe& probe,
                                const glm::vec3& position,
                                const glm::quat& rotation,
                                uint32_t layers,
                                std::span<const uint64_t> ignore) const
{
  const JPH::Shape* shape = Impl::shapeOf(probe);

  if (!shape || m->bodies.empty())
    return false;

  JPH::CollideShapeSettings settings;
  JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
  const Impl::Filter filter(m->bodies, layers, ignore);
  m->physics.GetNarrowPhaseQueryNoLock().CollideShape(
      shape,
      JPH::Vec3::sReplicate(1.0f),
      Impl::centreOfMass(shape, position, rotation),
      settings,
      JPH::RVec3::sZero(),
      hit,
      {},
      {},
      filter);
  return hit.HadHit();
}

std::optional<CollisionWorld3D::Hit>
CollisionWorld3D::overlap(const Probe& probe,
                          const glm::vec3& position,
                          const glm::quat& rotation,
                          uint32_t layers,
                          std::span<const uint64_t> ignore) const
{
  const JPH::Shape* shape = Impl::shapeOf(probe);

  if (!shape || m->bodies.empty())
    return std::nullopt;

  JPH::CollideShapeSettings settings;
  JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
  const Impl::Filter filter(m->bodies, layers, ignore);
  m->physics.GetNarrowPhaseQueryNoLock().CollideShape(
      shape,
      JPH::Vec3::sReplicate(1.0f),
      Impl::centreOfMass(shape, position, rotation),
      settings,
      JPH::RVec3::sZero(),
      hits,
      {},
      {},
      filter);

  if (!hits.HadHit())
    return std::nullopt;

  const JPH::CollideShapeResult* deepest = &hits.mHits.front();

  for (const JPH::CollideShapeResult& each : hits.mHits)
    if (each.mPenetrationDepth > deepest->mPenetrationDepth)
      deepest = &each;

  const JPH::BodyLockInterfaceNoLock& locks =
      m->physics.GetBodyLockInterfaceNoLock();
  JPH::BodyLockRead lock(locks, deepest->mBodyID2);

  if (!lock.Succeeded())
    return std::nullopt;

  const Body& body =
      m->bodies[static_cast<std::size_t>(lock.GetBody().GetUserData())];
  const JPH::Vec3 point = deepest->mContactPointOn2;
  return Hit{body.id,
             body.layer,
             glm::vec3(point.GetX(), point.GetY(), point.GetZ()),
             deepest->mPenetrationDepth};
}

std::optional<float>
CollisionWorld3D::cast(const Probe& probe,
                       const glm::vec3& from,
                       const glm::quat& fromRotation,
                       const glm::vec3& to,
                       uint32_t layers,
                       std::span<const uint64_t> ignore) const
{
  const JPH::Shape* shape = Impl::shapeOf(probe);

  if (!shape || m->bodies.empty())
    return std::nullopt;

  const glm::vec3 d = to - from;
  const JPH::RShapeCast sweep = JPH::RShapeCast::sFromWorldTransform(
      shape,
      JPH::Vec3::sReplicate(1.0f),
      JPH::RMat44::sRotationTranslation(
          JPH::Quat(
              fromRotation.x, fromRotation.y, fromRotation.z, fromRotation.w)
              .Normalized(),
          JPH::RVec3(from.x, from.y, from.z)),
      JPH::Vec3(d.x, d.y, d.z));
  JPH::ShapeCastSettings settings;
  JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hit;
  const Impl::Filter filter(m->bodies, layers, ignore);
  m->physics.GetNarrowPhaseQueryNoLock().CastShape(
      sweep, settings, JPH::RVec3::sZero(), hit, {}, {}, filter);

  if (!hit.HadHit())
    return std::nullopt;

  return std::clamp(hit.mHit.mFraction, 0.0f, 1.0f);
}

std::size_t CollisionWorld3D::size() const { return m->bodies.size(); }

const std::vector<CollisionWorld3D::Body>& CollisionWorld3D::bodies() const
{
  return m->bodies;
}

} // namespace sfs
