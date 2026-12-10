// CollisionWorld3D: a frozen copy of solid bodies, queried from any thread.
// It is included by physicsSystem3D.cpp, the one unit that includes Jolt and
// whose build options engine/CMakeLists.txt sets, after Jolt.h and the headers
// below. It needs only Jolt and glm.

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

/**
 * Readies Jolt for the frozen worlds, once per process: its allocator, its
 * factory and its types. PhysicsSystem3D calls it too, before its own world.
 */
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
// and queries filter by the bodies' own layers in a BodyFilter instead.
class OneLayer final : public JPH::BroadPhaseLayerInterface
{
public:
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

  JPH::uint GetNumBroadPhaseLayers() const override { return 1; }
};

// Every layer meets the one broad phase layer.
class AnyVsLayer final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer, JPH::BroadPhaseLayer) const override
  {
    return true;
  }
};

// Every layer meets every other.
class AnyPair final : public JPH::ObjectLayerPairFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer, JPH::ObjectLayer) const override
  {
    return true;
  }
};

// A shape's primitive as Jolt sizes it, no smaller than MIN, and how it's
// placed in its body's frame. It is exact, with no rounded corners, as a
// planner's centimetres are real ones.
struct Primitive
{
  // A capsule's half height between its two half spheres.
  float halfCylinder = 0.0f;
  // A box's half sizes.
  JPH::Vec3 halfExtent = JPH::Vec3::sZero();
  CollisionShape3D::Kind kind = CollisionShape3D::Kind::Box;
  JPH::Vec3 offset = JPH::Vec3::sZero();
  // A sphere's or a capsule's radius.
  float radius = 0.0f;
  JPH::Quat turn = JPH::Quat::sIdentity();
};

Primitive primitiveOf(const CollisionShape3D& shape)
{
  constexpr float MIN = CollisionShape3D::MIN_HALF;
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
    // Jolt's capsules stand along Y and ours along Z.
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
  /**
   * Builds a shape's primitive in place.
   * @param shape the shape
   */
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

    // It is never freed through a reference, as it isn't on Jolt's heap.
    m_shape->SetEmbedded();
  }

  LocalShape(const LocalShape&) = delete;
  LocalShape& operator=(const LocalShape&) = delete;

  /**
   * Where the primitive's centre goes for the shape to be at a pose. Its
   * centre of mass is its origin.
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

  /**
   * The primitive, for a query.
   * @return the built primitive
   */
  const JPH::Shape* shape() const { return m_shape; }

private:
  std::optional<JPH::BoxShape> m_box;
  std::optional<JPH::CapsuleShape> m_capsule;
  Primitive m_primitive;
  JPH::Shape* m_shape = nullptr;
  std::optional<JPH::SphereShape> m_sphere;
};

JPH::RefConst<JPH::Shape> build(std::span<const CollisionShape3D> shapes)
{
  if (shapes.empty())
    return nullptr;

  if (shapes.size() == 1)
    return build(shapes.front());

  // Each part carries its index in `shapes`, as the compound orders its parts
  // its own way.
  JPH::StaticCompoundShapeSettings compound;

  for (std::size_t i = 0; i < shapes.size(); ++i)
    if (JPH::RefConst<JPH::Shape> part = build(shapes[i]))
      compound.AddShape(JPH::Vec3::sZero(),
                        JPH::Quat::sIdentity(),
                        part,
                        static_cast<JPH::uint32>(i));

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

  // A shared_ptr holds the Jolt reference.
  auto* held = new JPH::RefConst<JPH::Shape>(shape);
  m_shape = std::shared_ptr<const void>(
      held,
      [](const void* p)
      { delete static_cast<const JPH::RefConst<JPH::Shape>*>(p); });
}

struct CollisionWorld3D::Impl
{
  // Every body shape a query overlaps, each once at its deepest, straight into
  // a caller's list: nothing is allocated once the list has room.
  class AllShapes final : public JPH::CollideShapeCollector
  {
  public:
    AllShapes(const Impl& impl, std::vector<Hit>& out)
        : m_impl(impl), m_out(out)
    {
    }

    void AddHit(const JPH::CollideShapeResult& result) override
    {
      const std::optional<Hit> hit = m_impl.hitOf(result);

      if (!hit)
        return;

      const auto same = std::find_if(
          m_out.begin(),
          m_out.end(),
          [&](const Hit& h) { return h.id == hit->id && h.part == hit->part; });

      if (same == m_out.end())
        m_out.push_back(*hit);
      else if (hit->depth > same->depth)
        *same = *hit;
    }

  private:
    const Impl& m_impl;
    std::vector<Hit>& m_out;
  };

  // Leaves out bodies not in `mask` and those whose ids are in `ignore`.
  class Filter final : public JPH::BodyFilter
  {
  public:
    Filter(const std::vector<Body>& bodies,
           uint32_t mask,
           std::span<const uint64_t> ignore)
        : m_bodies(bodies), m_ignore(ignore), m_mask(mask)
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
    std::span<const uint64_t> m_ignore;
    uint32_t m_mask;
  };

  // Jolt places a query shape by its centre of mass, not its origin.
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

  // Asks Jolt which bodies a probe at a pose overlaps, into `collector`:
  // false, asking nothing, for an empty probe or world.
  template <typename Collector>
  bool collide(const Probe& probe,
               const glm::vec3& position,
               const glm::quat& rotation,
               uint32_t layers,
               std::span<const uint64_t> ignore,
               Collector& collector) const
  {
    const JPH::Shape* shape = shapeOf(probe);

    if (!shape || bodies.empty())
      return false;

    const JPH::CollideShapeSettings settings;
    const Filter filter(bodies, layers, ignore);
    physics.GetNarrowPhaseQueryNoLock().CollideShape(
        shape,
        JPH::Vec3::sReplicate(1.0f),
        centreOfMass(shape, position, rotation),
        settings,
        JPH::RVec3::sZero(),
        collector,
        {},
        {},
        filter);
    return true;
  }

  // A Jolt overlap as a Hit: nothing if its body can't be read.
  std::optional<Hit> hitOf(const JPH::CollideShapeResult& result) const
  {
    const JPH::BodyLockRead lock(
        physics.GetBodyLockInterfaceNoLock(), result.mBodyID2);

    if (!lock.Succeeded())
      return std::nullopt;

    const Body& body =
        bodies[static_cast<std::size_t>(lock.GetBody().GetUserData())];
    const JPH::Vec3 point = result.mContactPointOn2;
    return Hit{.depth = result.mPenetrationDepth,
               .id = body.id,
               .layer = body.layer,
               .part = partOf(lock.GetBody(), result.mSubShapeID2),
               .point = glm::vec3(point.GetX(), point.GetY(), point.GetZ())};
  }

  // Which of a body's shapes a query's sub-shape id names: its index in
  // Body::shapes, which a compound's parts carry.
  static uint32_t partOf(const JPH::Body& body, const JPH::SubShapeID& id)
  {
    const JPH::Shape* shape = body.GetShape();

    if (shape->GetSubType() != JPH::EShapeSubType::StaticCompound)
      return 0;

    const auto* compound = static_cast<const JPH::StaticCompoundShape*>(shape);
    JPH::SubShapeID rest;
    const JPH::uint32 index = compound->GetSubShapeIndexFromID(id, rest);
    return index < compound->GetNumSubShapes()
               ? compound->GetCompoundUserData(index)
               : 0;
  }

  static const JPH::Shape* shapeOf(const Probe& probe)
  {
    return probe.m_shape ? static_cast<const JPH::RefConst<JPH::Shape>*>(
                               probe.m_shape.get())
                               ->GetPtr()
                         : nullptr;
  }

  collisionWorld::AnyPair anyPair;
  collisionWorld::AnyVsLayer anyVsLayer;
  std::vector<Body> bodies;
  collisionWorld::OneLayer layers;
  JPH::PhysicsSystem physics;
};

CollisionWorld3D::CollisionWorld3D(std::span<const Body> bodies)
    : m(std::make_unique<Impl>())
{
  collisionWorld::ready();
  m->bodies.assign(bodies.begin(), bodies.end());
  const JPH::uint count = static_cast<JPH::uint>(m->bodies.size());
  // It never has pairs or contacts, as it's never stepped, but Jolt's tables
  // want a few buckets all the same.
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

const std::vector<CollisionWorld3D::Body>& CollisionWorld3D::bodies() const
{
  return m->bodies;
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

std::optional<CollisionWorld3D::Hit>
CollisionWorld3D::overlap(const Probe& probe,
                          const glm::vec3& position,
                          const glm::quat& rotation,
                          uint32_t layers,
                          std::span<const uint64_t> ignore) const
{
  // An overlap's early-out fraction is less its penetration, so the closest
  // hit Jolt keeps is the deepest.
  JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> deepest;

  if (!m->collide(probe, position, rotation, layers, ignore, deepest) ||
      !deepest.HadHit())
    return std::nullopt;

  return m->hitOf(deepest.mHit);
}

void CollisionWorld3D::overlapAll(const Probe& probe,
                                  const glm::vec3& position,
                                  const glm::quat& rotation,
                                  uint32_t layers,
                                  std::span<const uint64_t> ignore,
                                  std::vector<Hit>& out) const
{
  out.clear();
  Impl::AllShapes all(*m, out);
  m->collide(probe, position, rotation, layers, ignore, all);
}

bool CollisionWorld3D::overlaps(const Probe& probe,
                                const glm::vec3& position,
                                const glm::quat& rotation,
                                uint32_t layers,
                                std::span<const uint64_t> ignore) const
{
  JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
  return m->collide(probe, position, rotation, layers, ignore, hit) &&
         hit.HadHit();
}

std::size_t CollisionWorld3D::size() const { return m->bodies.size(); }

} // namespace sfs
