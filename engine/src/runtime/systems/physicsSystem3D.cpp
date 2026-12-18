#include "engine/runtime/systems/physicsSystem3D.h"

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/characterController3DComponent.h"
#include "engine/core/components/characterJoint3DComponent.h"
#include "engine/core/components/ragdollComponent.h"
#include "engine/core/components/restPoseComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/sceneData/physicsLayers3D.h"
#include "engine/core/util/functionRef.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/facilities/physics3D.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/overlapFilter3D.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <Jolt/Jolt.h>
#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_common.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_geometric.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>
#include <glm/glm/vector_relational.hpp>
#include <Jolt/Core/Core.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/Reference.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/AABox.h>
#include <Jolt/Geometry/Plane.h>
#include <Jolt/Math/Math.h>
#include <Jolt/Math/MathTypes.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Real.h>
#include <Jolt/Math/Vec3.h>
#include <Jolt/Physics/Body/AllowedDOFs.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/MotionType.h>
#include <Jolt/Physics/Character/CharacterBase.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionGroup.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/SubShapeID.h>
#include <Jolt/Physics/Collision/Shape/SubShapeIDPair.h>
#include <Jolt/Physics/Collision/ShapeFilter.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/EActivation.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

// CollisionWorld3D (frozen worlds for queries off the main thread) lives in
// this unit too: the only one that includes Jolt.
#include "collisionWorld3D.inl"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

constexpr float STEP = 1.0f / 60.0f;
// Steps per update at most, so a long frame (a breakpoint, loading) doesn't
// snowball into ever longer catch-up frames.
constexpr int MAX_STEPS_PER_UPDATE = 4;

// With no dynamic bodies there's nothing to simulate, only contacts to find:
// it steps only when something moved, appeared or went, once at least STEP
// of real time has passed (or sooner when something has gone far), in one
// step for all the time since, split so that no moving body goes further in
// one than three quarters of its own width along the way (so it can't pass
// anything unnoticed, however thin), nor MAX_TRAVEL.
constexpr float WIDTH_PER_STEP = 0.75f;
constexpr float MAX_TRAVEL = 1.0f;
constexpr float MIN_TRAVEL = 0.01f;
constexpr int MOST_SUBSTEPS = 16;

// How much bigger a character's proxy body is than the shape it moves with:
// a character keeps Jolt's padding (2 cm) clear of what it walks against, and
// its proxy must reach that far to touch it (contacts, triggers).
constexpr float PROXY_MARGIN = 0.03f;

// The broad phase's layers: static bodies only need testing against moving
// ones.
constexpr JPH::BroadPhaseLayer::Type STATIC_LAYER = 0;
constexpr JPH::BroadPhaseLayer::Type MOVING_LAYER = 1;
constexpr JPH::uint LAYER_COUNT = 2;
// A body's object layer: its collider layer (0 to 31) and whether it moves,
// the low bit.
constexpr JPH::uint OBJECT_LAYERS = 64;

JPH::ObjectLayer objectLayerOf(int layer, bool moving)
{
  return static_cast<JPH::ObjectLayer>(std::clamp(layer, 0, 31) * 2 +
                                       (moving ? 1 : 0));
}

// Which bodies' layers meet: never two still ones, nor two whose collider
// layers the scene's PhysicsLayers3D has pass through each other.
class LayerPairs final : public JPH::ObjectLayerPairFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override
  {
    if ((a & 1) == 0 && (b & 1) == 0)
      return false;

    const unsigned left = a >> 1, right = b >> 1;
    return !((ignores[left] >> right) & 1u) && !((ignores[right] >> left) & 1u);
  }

  // The scene's PhysicsLayers3D::ignores, as of this update.
  std::array<uint32_t, 32> ignores{};
};

// A still body is tested against the moving ones' broad phase layer alone.
class LayerVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
  bool ShouldCollide(JPH::ObjectLayer layer,
                     JPH::BroadPhaseLayer broadPhase) const override
  {
    return (layer & 1) != 0 || broadPhase == JPH::BroadPhaseLayer(MOVING_LAYER);
  }
};

// --- Jolt setup, once per process --------------------------------------------

void joltTrace(const char* format, ...)
{
  char buffer[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  LOG_INFO(std::string("Jolt: ") + buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool joltAssert(const char* expression,
                const char* message,
                const char* file,
                JPH::uint line)
{
  LOG_ERROR(std::string("Jolt assert: ") + expression +
            (message ? std::string(" ") + message : "") + " (" + file + ":" +
            std::to_string(line) + ")");
  return false; // carry on rather than break
}
#endif

void initJolt()
{
  static std::once_flag once;
  std::call_once(once,
                 []
                 {
                   JPH::Trace = joltTrace;
                   JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = joltAssert;)
                 });
  collisionWorld::ready(); // (the allocator, the factory and the types: once)
}

// --- conversions
// --------------------------------------------------------------

JPH::Vec3 toJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::Quat toJolt(const glm::quat& q) { return JPH::Quat(q.x, q.y, q.z, q.w); }
glm::vec3 toGlm(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
glm::quat toGlm(JPH::QuatArg q)
{
  return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
}

// --- what a body is made of
// -----------------------------------------------------

struct ColliderDesc
{
  enum class Kind
  {
    Box,
    Sphere,
    Capsule,
  };
  Kind kind = Kind::Box;
  glm::vec3 size{0.0f}; // box: full size; sphere: x = radius; capsule: x =
                        // radius, y = height
  glm::vec3 offset{0.0f};
  bool trigger = false;
  int layer = 0;

  bool operator==(const ColliderDesc&) const = default;
};

// Everything a body is built from. A change means rebuilding the body; a move
// (position, rotation) doesn't.
struct BodyDesc
{
  std::vector<ColliderDesc>
      colliders; // already scaled by the entity's world scale
  glm::vec3 scale{1.0f};
  JPH::EMotionType motion = JPH::EMotionType::Static;
  RigidBody3DComponent body;
  bool sensor = false;
  // A character (CharacterController3DComponent): its body is the proxy that
  // stands in for it in the world, moved by its CharacterVirtual.
  bool character = false;

  bool operator==(const BodyDesc& other) const
  {
    const RigidBody3DComponent& a = body;
    const RigidBody3DComponent& b = other.body;
    return colliders == other.colliders && scale == other.scale &&
           motion == other.motion && sensor == other.sensor &&
           character == other.character && a.mass == b.mass &&
           a.kinematic == b.kinematic && a.friction == b.friction &&
           a.bounciness == b.bounciness && a.linearDamping == b.linearDamping &&
           a.angularDamping == b.angularDamping &&
           a.gravityScale == b.gravityScale && a.maxSpeed == b.maxSpeed &&
           a.lockRotation == b.lockRotation && a.touchStatic == b.touchStatic;
  }
};

// The layer a body is on: its colliders' lowest.
int lowestLayer(const BodyDesc& desc)
{
  int lowest = 31;

  for (const ColliderDesc& collider : desc.colliders)
    lowest = std::min(lowest, std::clamp(collider.layer, 0, 31));

  return desc.colliders.empty() ? 0 : lowest;
}

glm::vec3 worldScale(const glm::mat4& world)
{
  return {glm::length(glm::vec3(world[0])),
          glm::length(glm::vec3(world[1])),
          glm::length(glm::vec3(world[2]))};
}

// The components an entity's body is made from (null: it hasn't that one).
// Kept with the body: a component stays where it is until it's removed.
struct Parts
{
  const BoxCollider3DComponent* box = nullptr;
  const SphereCollider3DComponent* sphere = nullptr;
  const CapsuleCollider3DComponent* capsule = nullptr;
  const RigidBody3DComponent* rigid = nullptr;
  const CharacterController3DComponent* controller = nullptr;

  static Parts of(const Entity& entity)
  {
    Parts parts;
    parts.box = entity.getComponent<BoxCollider3DComponent>();
    parts.sphere = entity.getComponent<SphereCollider3DComponent>();
    parts.capsule = entity.getComponent<CapsuleCollider3DComponent>();
    parts.rigid = entity.getComponent<RigidBody3DComponent>();
    parts.controller = entity.getComponent<CharacterController3DComponent>();
    return parts;
  }

  bool anyCollider() const { return box || sphere || capsule; }
  // A character: a controller, and the capsule it moves as.
  bool character() const { return controller && capsule; }
  bool operator==(const Parts&) const = default;
};

// Calls `fn` with each collider, scaled by `s`, in a fixed order (box,
// sphere, capsule).
template <typename Fn>
void forEachCollider(const Parts& parts, const glm::vec3& s, Fn&& fn)
{
  if (const BoxCollider3DComponent* box = parts.box)
    fn(ColliderDesc{.kind = ColliderDesc::Kind::Box,
                    .size = box->size * s,
                    .offset = box->offset * s,
                    .trigger = box->trigger,
                    .layer = box->layer});

  if (const SphereCollider3DComponent* sphere = parts.sphere)
    fn(ColliderDesc{
        .kind = ColliderDesc::Kind::Sphere,
        .size = glm::vec3(sphere->radius * std::max({s.x, s.y, s.z}), 0, 0),
        .offset = sphere->offset * s,
        .trigger = sphere->trigger,
        .layer = sphere->layer});

  if (const CapsuleCollider3DComponent* capsule = parts.capsule)
    fn(ColliderDesc{
        .kind = ColliderDesc::Kind::Capsule,
        .size = glm::vec3(
            capsule->radius * std::max(s.x, s.y), capsule->height * s.z, 0),
        .offset = capsule->offset * s,
        .trigger = capsule->trigger,
        .layer = capsule->layer});
}

// Whether a snapshot holds a body: a solid one that isn't dynamic, which
// staticRevision() follows.
bool inSnapshots(const BodyDesc& desc)
{
  return desc.motion != JPH::EMotionType::Dynamic && !desc.sensor;
}

bool sameScale(const glm::vec3& a, const glm::vec3& b)
{
  const glm::vec3 tolerance = 1e-4f * glm::max(glm::abs(b), glm::vec3(1.0f));
  return glm::all(glm::lessThanEqual(glm::abs(a - b), tolerance));
}

std::optional<BodyDesc> describe(const Parts& parts, const glm::mat4& world)
{
  BodyDesc desc;
  desc.scale = worldScale(world);
  forEachCollider(parts,
                  desc.scale,
                  [&](const ColliderDesc& collider)
                  { desc.colliders.push_back(collider); });

  if (desc.colliders.empty())
    return std::nullopt;

  // A trigger body detects rather than blocks; a mix of triggers and solid
  // colliders on one entity stays solid.
  desc.sensor = std::all_of(desc.colliders.begin(),
                            desc.colliders.end(),
                            [](const ColliderDesc& c) { return c.trigger; });

  if (parts.controller && !parts.capsule)
  {
    static bool warned = false;

    if (!warned)
      LOG_WARN("PhysicsSystem3D: a CharacterController3DComponent needs a "
               "CapsuleCollider3DComponent for its shape: it isn't a "
               "character");

    warned = true;
  }

  if (parts.character())
  {
    if (parts.rigid)
    {
      static bool warned = false;

      if (!warned)
        LOG_WARN("PhysicsSystem3D: an entity has both a rigid body and a "
                 "character controller: it's a character");

      warned = true;
    }

    // (Its proxy is solid, whatever its colliders say.)
    desc.character = true;
    desc.sensor = false;
    desc.motion = JPH::EMotionType::Kinematic;
    return desc;
  }

  if (parts.rigid)
  {
    desc.body = *parts.rigid;
    desc.motion = desc.body.kinematic ? JPH::EMotionType::Kinematic
                                      : JPH::EMotionType::Dynamic;
  }

  return desc;
}

// Whether describe() would still give `desc` at the same scale: checked every
// update without building anything.
bool matches(const Parts& parts, const BodyDesc& desc)
{
  std::size_t count = 0;
  bool same = true;
  forEachCollider(parts,
                  desc.scale,
                  [&](const ColliderDesc& collider)
                  {
                    same = same && count < desc.colliders.size() &&
                           desc.colliders[count] == collider;
                    ++count;
                  });

  if (!same || count != desc.colliders.size())
    return false;

  if (parts.character() || desc.character)
    return parts.character() && desc.character;

  if (!parts.rigid)
    return desc.motion == JPH::EMotionType::Static;

  const RigidBody3DComponent& a = desc.body;
  const RigidBody3DComponent& b = *parts.rigid;
  const JPH::EMotionType motion =
      b.kinematic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic;
  return desc.motion == motion && a.mass == b.mass &&
         a.friction == b.friction && a.bounciness == b.bounciness &&
         a.linearDamping == b.linearDamping &&
         a.angularDamping == b.angularDamping &&
         a.gravityScale == b.gravityScale && a.maxSpeed == b.maxSpeed &&
         a.lockRotation == b.lockRotation && a.touchStatic == b.touchStatic;
}

bool sameTransform(const TransformComponent& a, const TransformComponent& b)
{
  return a.position == b.position && a.rotation == b.rotation &&
         a.scale == b.scale;
}

// Whether two components' bytes are the same, a word at a time (they're
// made of floats and ints, so their sizes are whole words).
bool sameWords(const std::byte* a, const std::byte* b, std::uint32_t size)
{
  for (std::uint32_t i = 0; i < size; i += 4)
  {
    std::uint32_t x, y;
    std::memcpy(&x, a + i, 4);
    std::memcpy(&y, b + i, 4);

    if (x != y)
      return false;
  }

  return true;
}
static_assert(sizeof(TransformComponent) % 4 == 0 &&
              sizeof(CharacterJoint3DComponent) % 4 == 0 &&
              sizeof(BoxCollider3DComponent) % 4 == 0 &&
              sizeof(SphereCollider3DComponent) % 4 == 0 &&
              sizeof(CapsuleCollider3DComponent) % 4 == 0 &&
              sizeof(RigidBody3DComponent) % 4 == 0);

// An entity and its ancestors as its world matrix was last worked out from:
// unchanged, so is the matrix.
struct Chain
{
  struct Link
  {
    const TransformComponent* transform = nullptr; // (none: identity)
    TransformComponent value;
    Entity at;
    Entity up; // the parent then
  };
  std::vector<Link> links;

  enum class State
  {
    Same,
    Moved,    // the same entities, some transform changed
    Relinked, // a parent changed
  };

  void cache(const Entity& entity)
  {
    links.clear();
    Entity at = entity;

    for (int depth = 0; at.isValid() && depth < 64; ++depth)
    {
      Link link;

      if (TransformComponent* transform = at.getComponent<TransformComponent>())
      {
        link.transform = transform;
        link.value = *link.transform;
      }

      link.at = at;
      link.up = hierarchy::parentOf(at);
      links.push_back(link);
      at = link.up;
    }
  }

  State state() const
  {
    State result = State::Same;

    for (const Link& link : links)
    {
      if (hierarchy::parentOf(link.at) != link.up)
        return State::Relinked;

      if (link.transform && !sameTransform(*link.transform, link.value))
        result = State::Moved;
    }

    return result;
  }

  // Whether `other` is made of the same entities and components (whatever
  // their values).
  bool sameLinks(const Chain& other) const
  {
    if (links.size() != other.links.size())
      return false;

    for (std::size_t i = 0; i < links.size(); ++i)
      if (links[i].transform != other.links[i].transform ||
          links[i].at != other.links[i].at)
        return false;

    return true;
  }

  void refresh()
  {
    for (Link& link : links)
      if (link.transform)
        link.value = *link.transform;
  }
};

JPH::RefConst<JPH::Shape> createShape(const ColliderDesc& collider)
{
  JPH::ShapeSettings::ShapeResult result;
  JPH::Quat rotation = JPH::Quat::sIdentity();
  constexpr float MIN = 0.005f;

  switch (collider.kind)
  {
  case ColliderDesc::Kind::Box:
  {
    const glm::vec3 half = glm::max(collider.size * 0.5f, glm::vec3(MIN));
    const float convexRadius = std::min(
        JPH::cDefaultConvexRadius, std::min({half.x, half.y, half.z}) * 0.5f);
    result = JPH::BoxShapeSettings(toJolt(half), convexRadius).Create();
    break;
  }
  case ColliderDesc::Kind::Sphere:
    result = JPH::SphereShapeSettings(std::max(collider.size.x, MIN)).Create();
    break;
  case ColliderDesc::Kind::Capsule:
  {
    const float radius = std::max(collider.size.x, MIN);
    const float halfCylinder = std::max(collider.size.y * 0.5f - radius, MIN);
    result = JPH::CapsuleShapeSettings(halfCylinder, radius).Create();
    // Jolt's capsules stand along Y; ours along Z.
    rotation = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), 0.5f * JPH::JPH_PI);
    break;
  }
  }

  if (result.HasError())
  {
    LOG_ERROR(std::string("PhysicsSystem3D: can't build a collider: ") +
              result.GetError().c_str());
    return nullptr;
  }

  if (collider.offset == glm::vec3(0.0f) && rotation == JPH::Quat::sIdentity())
    return result.Get();

  JPH::ShapeSettings::ShapeResult placed =
      JPH::RotatedTranslatedShapeSettings(
          toJolt(collider.offset), rotation, result.Get())
          .Create();

  if (placed.HasError())
  {
    LOG_ERROR(std::string("PhysicsSystem3D: can't place a collider: ") +
              placed.GetError().c_str());
    return nullptr;
  }

  return placed.Get();
}

JPH::RefConst<JPH::Shape> createShape(const BodyDesc& desc)
{
  if (desc.colliders.size() == 1)
    return createShape(desc.colliders.front());

  JPH::StaticCompoundShapeSettings compound;

  for (const ColliderDesc& collider : desc.colliders)
    if (JPH::RefConst<JPH::Shape> shape = createShape(collider))
      compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), shape);

  JPH::ShapeSettings::ShapeResult result = compound.Create();

  if (result.HasError())
  {
    LOG_ERROR(std::string("PhysicsSystem3D: can't build a body of several "
                          "colliders: ") +
              result.GetError().c_str());
    return nullptr;
  }

  return result.Get();
}

// Contacts arrive per pair of sub-shapes; a pair of bodies may have several.
// Bodies are keyed by their ids, smaller first.
using BodyPair = std::pair<JPH::uint32, JPH::uint32>;

BodyPair makePair(const JPH::BodyID& a, const JPH::BodyID& b)
{
  const JPH::uint32 x = a.GetIndexAndSequenceNumber();
  const JPH::uint32 y = b.GetIndexAndSequenceNumber();
  return x < y ? BodyPair{x, y} : BodyPair{y, x};
}

// Collects contact changes during a step (on the stepping thread: the job
// system is single-threaded). A contact begins when the shapes touch: Jolt
// also reports speculative contacts (shapes up to its speculative distance,
// 2 cm, apart, not touching), and those only count once they touch.
class ContactCollector : public JPH::ContactListener
{
public:
  // What happened to a pair of bodies' contact.
  enum class Happened
  {
    Began,
    WentDeeper,
    Ended,
  };
  struct Change
  {
    float depth = 0.0f;
    Happened happened = Happened::Ended;
    BodyPair pair;
    glm::vec3 point{0.0f};
    // (Began: how fast the pair's second body moved against its first.)
    glm::vec3 relativeVelocity{0.0f};
    bool trigger = false;
  };
  // (Deeper by less than this isn't told: Jolt's depths wobble that much.)
  static constexpr float DEEPER_STEP = 0.001f;
  std::vector<Change> changes;

  void OnContactAdded(const JPH::Body& a,
                      const JPH::Body& b,
                      const JPH::ContactManifold& manifold,
                      JPH::ContactSettings&) override
  {
    touch(a, b, manifold);
  }

  void OnContactPersisted(const JPH::Body& a,
                          const JPH::Body& b,
                          const JPH::ContactManifold& manifold,
                          JPH::ContactSettings&) override
  {
    touch(a, b, manifold);
  }

  void OnContactRemoved(const JPH::SubShapeIDPair& pair) override
  {
    if (touching.erase(keyOf(pair.GetBody1ID(),
                             pair.GetSubShapeID1(),
                             pair.GetBody2ID(),
                             pair.GetSubShapeID2())) > 0)
      changes.push_back(
          {.pair = makePair(pair.GetBody1ID(), pair.GetBody2ID())});
  }

  // A body gone: its contacts with it (ended by the caller).
  void forget(JPH::uint32 body)
  {
    std::erase_if(touching,
                  [&](const auto& entry)
                  {
                    const Key& k = entry.first;
                    return std::get<0>(k) == body || std::get<2>(k) == body;
                  });
  }

private:
  // (Body 1, its sub-shape, body 2, its sub-shape.)
  using Key = std::tuple<JPH::uint32, JPH::uint32, JPH::uint32, JPH::uint32>;
  // (Each touching sub-shape pair's deepest overlap so far.)
  std::map<Key, float> touching;

  static Key keyOf(const JPH::BodyID& a,
                   const JPH::SubShapeID& sa,
                   const JPH::BodyID& b,
                   const JPH::SubShapeID& sb)
  {
    return {a.GetIndexAndSequenceNumber(),
            sa.GetValue(),
            b.GetIndexAndSequenceNumber(),
            sb.GetValue()};
  }

  void touch(const JPH::Body& a,
             const JPH::Body& b,
             const JPH::ContactManifold& manifold)
  {
    const bool trigger = a.IsSensor() || b.IsSensor();

    // (Speculative: not touching yet.)
    if (!trigger && manifold.mPenetrationDepth < 0.0f)
      return;

    const float depth =
        trigger ? 0.0f : std::max(0.0f, manifold.mPenetrationDepth);
    const auto [entry, added] = touching.try_emplace(
        keyOf(
            a.GetID(), manifold.mSubShapeID1, b.GetID(), manifold.mSubShapeID2),
        depth);

    if (!added)
    {
      if (trigger || depth < entry->second + DEEPER_STEP)
        return;

      entry->second = depth;
      changes.push_back({.depth = depth,
                         .happened = Happened::WentDeeper,
                         .pair = makePair(a.GetID(), b.GetID())});
      return;
    }

    const JPH::RVec3 at = manifold.GetWorldSpaceContactPointOn1(0);
    // b against a; the pair puts the lower id first.
    glm::vec3 against = toGlm(b.GetPointVelocity(at) - a.GetPointVelocity(at));

    if (a.GetID().GetIndexAndSequenceNumber() >
        b.GetID().GetIndexAndSequenceNumber())
      against = -against;

    changes.push_back({.depth = depth,
                       .happened = Happened::Began,
                       .pair = makePair(a.GetID(), b.GetID()),
                       .point = glm::vec3(at.GetX(), at.GetY(), at.GetZ()),
                       .relativeVelocity = trigger ? glm::vec3(0.0f) : against,
                       .trigger = trigger});
  }
};

// The ragdoll a body belongs to: the RagdollComponent on its own entity, or
// else on its nearest ancestor (null: none).
const RagdollComponent* ragdollOf(const Entity& entity, Entity& owner)
{
  owner = hierarchy::findAncestor<RagdollComponent>(entity);
  return owner.getComponent<const RagdollComponent>();
}

// Whether an entity is a bone of a ragdoll whose bones have no bodies now: a
// dynamic body below a RagdollComponent that isn't simulating.
bool dormant(const Entity& entity, const Parts& parts)
{
  if (!parts.rigid || parts.rigid->kinematic)
    return false;

  Entity owner;
  const RagdollComponent* ragdoll = ragdollOf(entity, owner);
  return ragdoll && owner != entity && !ragdoll->built;
}

// An axis at right angles to `axis` (unit), as near `wanted` as can be.
glm::vec3 across(const glm::vec3& axis, const glm::vec3& wanted)
{
  glm::vec3 side = wanted - axis * glm::dot(wanted, axis);

  if (glm::length(side) < 1e-4f)
    side = glm::cross(axis,
                      std::abs(axis.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f)
                                              : glm::vec3(0.0f, 1.0f, 0.0f));

  return glm::normalize(side);
}

} // namespace

// --- the system
// ------------------------------------------------------------------

struct PhysicsSystem3D::Impl
{
  struct Record
  {
    Entity entity;
    JPH::BodyID body;
    BodyDesc desc;
    glm::mat4 lastWorld{1.0f}; // the world matrix last read or written
    // What it's made from, and what lastWorld was worked out from: so an
    // unchanged entity costs a compare.
    Parts parts;
    Chain chain;
    // Kinematic, with no dynamic bodies about: where Jolt has it, whether
    // it's been moved since, and whether it still has its last move's speed.
    glm::mat4 joltWorld{1.0f};
    bool pendingMove = false;
    bool coasting = false;
    // Its shape's half size (body space), and its farthest point's distance.
    glm::vec3 halfExtent{0.0f};
    float reach = 0.0f;
    uint32_t layers = 0; // its colliders' layers, a bit each
    // Dynamic: the component's velocities as last given to the body, so
    // others there have been written by code since. A character: how fast it
    // moved at its last move, as velocity() reads it.
    glm::vec3 velocity{0.0f};
    glm::vec3 angularVelocity{0.0f};
    // The ragdoll it's a bone of, or whose own body it is (none: invalid).
    Entity ragdoll;
    // Its CharacterJoint3DComponent's constraint, the body it holds it to and
    // the component as it was made from.
    JPH::Ref<JPH::Constraint> joint;
    JPH::BodyID jointTo;
    CharacterJoint3DComponent jointDesc;
    // A character: what moves it, whether it's in the world (its controller
    // enabled) and the launches given it since it last moved.
    JPH::Ref<JPH::CharacterVirtual> character;
    bool characterOn = true;
    glm::vec3 launch{0.0f};
  };

  class OverlapBodies;
  class OverlapEntities;

  struct ActivePair
  {
    int count = 0;
    bool trigger = false;
    float depth = 0.0f; // the deepest any of its sub-shape pairs has gone
  };

  // First: Jolt must be set up (its allocator, above all) before any member
  // below is constructed, since they allocate through it.
  struct JoltReady
  {
    JoltReady() { initJolt(); }
  } joltReady;

  JPH::BroadPhaseLayerInterfaceTable broadPhaseLayers{OBJECT_LAYERS,
                                                      LAYER_COUNT};
  LayerPairs layerPairs;
  LayerVsBroadPhase layerVsBroadPhase;
  std::unique_ptr<JPH::TempAllocatorImpl> tempAllocator;
  std::unique_ptr<JPH::JobSystemSingleThreaded> jobs;
  JPH::PhysicsSystem physics;
  ContactCollector contacts;
  // The bodies of one ragdoll (one group: its entity's id, every body in sub
  // group 0) never collide with each other; a body in no group collides with
  // everything.
  JPH::Ref<JPH::GroupFilterTable> ragdollGroups = new JPH::GroupFilterTable(1);

  // The bodies, packed, and where each entity's is (by id; -1: none).
  std::vector<Record> records;
  std::vector<int> slots;
  std::unordered_map<JPH::uint32, Entity> entityByBody;
  std::map<BodyPair, ActivePair> activePairs;
  std::vector<Contact3D> begun;
  std::vector<Contact3D> ended;
  std::vector<Contact3D> deepened;
  double accumulator = 0.0;
  bool optimised = false;
  uint64_t revision = 1; // (bodies added, removed or rebuilt, statics moved)
  // Static bodies added, removed, rebuilt or moved.
  uint64_t staticRevision = 1;

  // The registry's component and hierarchy link changes as of the last
  // update, and whether any collider was on an entity without a transform
  // when it last looked for new bodies (which gaining one would make a body).
  struct Seen
  {
    uint64_t box = ~0ull, sphere = ~0ull, capsule = ~0ull, rigid = ~0ull,
             controller = ~0ull, transform = ~0ull, links = ~0ull;
    bool operator==(const Seen&) const = default;
  } seen;
  bool orphans = false;
  bool lookAgain = false; // a body couldn't be made: try again next update

  // Every component the bodies are made from or placed by (their own, and
  // their ancestors' transforms), each once, with a copy of its bytes as last
  // seen and the bodies it's part of: what the updates compare, all in one
  // go, while no entity has gained or lost one and no link has changed.
  struct Watch
  {
    const std::byte* at = nullptr;
    std::uint32_t size = 0;
    std::uint32_t copy = 0;  // where its copy is in `watchedBytes`
    std::uint32_t first = 0; // its bodies' slots, in `watchers`
    std::uint32_t last = 0;
  };
  std::vector<Watch> watches;
  std::vector<std::byte> watchedBytes;
  std::vector<int> watchers;
  bool watchesStale = true; // bodies or their parts changed: list them again
  std::vector<char> dirty;  // by slot
  Chain scratch;
  std::vector<int> dirtySlots;

  int dynamicCount = 0;
  int jointCount = 0; // bodies with a constraint
  // Ragdoll changes as of the last look at the ragdolls.
  uint64_t ragdollsSeen = ~0ull;
  // Joint and body changes as of the last look at the joints.
  struct JointsSeen
  {
    uint64_t components = ~0ull, links = ~0ull, revision = ~0ull;
    bool operator==(const JointsSeen&) const = default;
  } jointsSeen;
  std::vector<int> writeOrder; // active dynamic bodies' slots, parents first
  int pendingCount = 0;        // kinematic bodies moved since the last step
  bool changed = false;        // bodies added, removed or teleported since then
  double sinceStep = 0.0;      // game time since the last step (no dynamics)
  UpdateStats stats;

  Impl()
  {
    for (JPH::uint layer = 0; layer < OBJECT_LAYERS; ++layer)
      broadPhaseLayers.MapObjectToBroadPhaseLayer(
          static_cast<JPH::ObjectLayer>(layer),
          JPH::BroadPhaseLayer((layer & 1) != 0 ? MOVING_LAYER : STATIC_LAYER));

    tempAllocator = std::make_unique<JPH::TempAllocatorImpl>(16 * 1024 * 1024);
    jobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);

    physics.Init(/*maxBodies*/ 65536,
                 /*bodyMutexes*/ 0,
                 /*maxBodyPairs*/ 65536,
                 /*maxContactConstraints*/ 16384,
                 broadPhaseLayers,
                 layerVsBroadPhase,
                 layerPairs);
    physics.SetGravity(
        JPH::Vec3(0.0f, 0.0f, -facility::Physics3D::STANDARD_GRAVITY));
    physics.SetContactListener(&contacts);
  }

  ~Impl()
  {
    for (Record& record : records)
      if (record.joint)
        dropJoint(record);

    for (const Record& record : records)
      destroyBody(record.body);
  }

  JPH::BodyInterface& bodies() { return physics.GetBodyInterface(); }
  const JPH::BodyInterface& bodies() const
  {
    return physics.GetBodyInterface();
  }

  void destroyBody(const JPH::BodyID& body)
  {
    // (A character's proxy is out of the world while it's off.)
    if (bodies().IsAdded(body))
      bodies().RemoveBody(body);

    bodies().DestroyBody(body);
  }

  int slotOf(Entity::EntityId id) const
  {
    return id < slots.size() ? slots[id] : -1;
  }

  // The record of a body a query found (its user data is its entity's id).
  const Record* recordOf(const JPH::Body& body) const
  {
    const int slot = slotOf(static_cast<Entity::EntityId>(body.GetUserData()));
    return slot >= 0 && records[slot].body == body.GetID() ? &records[slot]
                                                           : nullptr;
  }

  const Record* find(const Entity& entity) const
  {
    const int slot = slotOf(entity.getId());
    return slot >= 0 && records[slot].entity == entity ? &records[slot]
                                                       : nullptr;
  }

  // A dynamic body's id, if the entity has one.
  std::optional<JPH::BodyID> dynamicBody(const Entity& entity) const
  {
    const Record* record = find(entity);

    if (!record || record->desc.motion != JPH::EMotionType::Dynamic)
      return std::nullopt;

    return record->body;
  }

  // Makes the entity's body and adds its record; false if it can't.
  bool addRecord(const Entity& entity,
                 const Parts& parts,
                 BodyDesc desc,
                 const glm::mat4& world)
  {
    JPH::RefConst<JPH::Shape> shape = createShape(desc);
    // A character's proxy reaches a little past the shape it moves as.
    JPH::RefConst<JPH::Shape> proxy = shape;

    if (desc.character && shape)
    {
      BodyDesc grown = desc;

      for (ColliderDesc& collider : grown.colliders)
        collider.size += collider.kind == ColliderDesc::Kind::Capsule
                             ? glm::vec3(PROXY_MARGIN, 2.0f * PROXY_MARGIN, 0)
                             : glm::vec3(2.0f * PROXY_MARGIN);

      proxy = createShape(grown);
    }

    if (!shape || !proxy)
    {
      lookAgain = true;
      return false;
    }

    const TransformComponent pose = TransformComponent::fromMatrix(world);
    const bool moving = desc.motion != JPH::EMotionType::Static;
    JPH::BodyCreationSettings settings(
        proxy,
        toJolt(pose.position),
        toJolt(pose.rotation),
        desc.motion,
        objectLayerOf(lowestLayer(desc), moving));
    const RigidBody3DComponent& body = desc.body;
    settings.mIsSensor = desc.sensor;
    settings.mFriction = body.friction;
    settings.mRestitution = body.bounciness;
    settings.mLinearDamping = body.linearDamping;
    settings.mAngularDamping = body.angularDamping;
    settings.mGravityFactor = body.gravityScale;
    settings.mMaxLinearVelocity = std::max(body.maxSpeed, 0.01f);

    if (desc.motion == JPH::EMotionType::Dynamic)
    {
      settings.mOverrideMassProperties =
          JPH::EOverrideMassProperties::CalculateInertia;
      settings.mMassPropertiesOverride.mMass = std::max(body.mass, 0.001f);

      if (body.lockRotation)
        settings.mAllowedDOFs = JPH::EAllowedDOFs::TranslationX |
                                JPH::EAllowedDOFs::TranslationY |
                                JPH::EAllowedDOFs::TranslationZ;
    }

    // A kinematic trigger (e.g. a moving pickup zone) should notice static
    // bodies too; so should a kinematic body that asks to (touchStatic).
    settings.mCollideKinematicVsNonDynamic =
        desc.sensor || body.touchStatic || desc.character;
    // (How a query's hit finds its record.)
    settings.mUserData = entity.getId();
    // A ragdoll's bones, and a body on its own entity, keep out of each
    // other's way; its bones start at the speed it had as it went limp.
    Entity ragdoll;
    glm::vec3 inherited(0.0f);

    if (const RagdollComponent* limp = ragdollOf(entity, ragdoll))
    {
      settings.mCollisionGroup = JPH::CollisionGroup(
          ragdollGroups,
          static_cast<JPH::CollisionGroup::GroupID>(ragdoll.getId()),
          0);

      if (ragdoll != entity && limp->built &&
          desc.motion == JPH::EMotionType::Dynamic)
        inherited = limp->inherited;
      else if (ragdoll != entity)
        ragdoll = Entity();
    }

    const JPH::BodyID id = bodies().CreateAndAddBody(
        settings,
        moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

    if (id.IsInvalid())
    {
      LOG_ERROR("PhysicsSystem3D: out of bodies");
      lookAgain = true;
      return false;
    }

    Record record;
    record.entity = entity;
    record.body = id;
    record.desc = std::move(desc);
    record.lastWorld = world;
    record.joltWorld = world;
    record.parts = parts;
    record.ragdoll = ragdoll;
    record.chain.cache(entity);
    const JPH::AABox bounds = shape->GetLocalBounds();
    record.halfExtent = toGlm(bounds.GetExtent());
    record.reach = glm::length(
        glm::max(toGlm(bounds.mMin.Abs()), toGlm(bounds.mMax.Abs())));

    for (const ColliderDesc& collider : record.desc.colliders)
      record.layers |= 1u << std::clamp(collider.layer, 0, 31);

    if (record.desc.character)
      makeCharacter(record, shape, *parts.controller, pose);

    if (record.desc.motion == JPH::EMotionType::Dynamic)
    {
      ++dynamicCount;
      // The speed it's made with (one spawned flying).
      record.velocity = body.velocity;
      record.angularVelocity = body.angularVelocity;

      if (body.velocity + inherited != glm::vec3(0.0f))
        bodies().SetLinearVelocity(id, toJolt(body.velocity + inherited));

      if (body.angularVelocity != glm::vec3(0.0f) && !body.lockRotation)
        bodies().SetAngularVelocity(id, toJolt(body.angularVelocity));
    }

    const Entity::EntityId key = entity.getId();

    if (key >= slots.size())
      slots.resize(key + 1, -1);

    slots[key] = static_cast<int>(records.size());
    records.push_back(std::move(record));
    watchesStale = true;
    entityByBody[id.GetIndexAndSequenceNumber()] = entity;
    ++revision;
    staticRevision += inSnapshots(records.back().desc) ? 1 : 0;
    changed = true;
    return true;
  }

  // Ends the contacts of the body with id `key`, as it leaves the world.
  void endContacts(JPH::uint32 key)
  {
    contacts.forget(key);

    for (auto pair = activePairs.begin(); pair != activePairs.end();)
      if (pair->first.first == key || pair->first.second == key)
      {
        reportEnded(pair->first, pair->second);
        pair = activePairs.erase(pair);
      }
      else
        ++pair;
  }

  // The filters a character moves with: its proxy's layer's, never its own
  // proxy.
  struct CharacterFilters
  {
    JPH::DefaultBroadPhaseLayerFilter broadPhase;
    JPH::DefaultObjectLayerFilter layers;
    JPH::IgnoreSingleBodyFilter self;
    JPH::ShapeFilter shapes;
  };

  CharacterFilters filtersOf(const Record& record) const
  {
    const JPH::ObjectLayer layer =
        objectLayerOf(lowestLayer(record.desc), true);
    return {physics.GetDefaultBroadPhaseLayerFilter(layer),
            physics.GetDefaultLayerFilter(layer),
            JPH::IgnoreSingleBodyFilter(record.body),
            {}};
  }

  // Gives a character's record the CharacterVirtual that moves it, as
  // `shape` (standing upright, Z up) at `pose`.
  void makeCharacter(Record& record,
                     const JPH::RefConst<JPH::Shape>& shape,
                     const CharacterController3DComponent& controller,
                     const TransformComponent& pose)
  {
    JPH::Ref<JPH::CharacterVirtualSettings> settings =
        new JPH::CharacterVirtualSettings();
    settings->mShape = shape;
    settings->mUp = JPH::Vec3::sAxisZ();
    settings->mMaxSlopeAngle = glm::radians(controller.maxSlope);
    settings->mMass = std::max(controller.mass, 0.001f);
    settings->mMaxStrength = std::max(controller.pushStrength, 0.0f);

    // Only what touches the bottom of its capsule holds it up: a wall it
    // brushes doesn't. (In the shape's frame: its lower sphere's middle.)
    for (const ColliderDesc& collider : record.desc.colliders)
      if (collider.kind == ColliderDesc::Kind::Capsule)
      {
        const float bottom = collider.offset.z - 0.5f * collider.size.y;
        settings->mSupportingVolume =
            JPH::Plane(JPH::Vec3::sAxisZ(), -(bottom + collider.size.x));
      }

    record.character = new JPH::CharacterVirtual(settings,
                                                 toJolt(pose.position),
                                                 toJolt(pose.rotation),
                                                 record.entity.getId(),
                                                 &physics);
    record.characterOn = true;

    if (!controller.enabled)
      setCharacterOn(record, false);
  }

  // Puts a character in the world, where its entity is, or takes it out.
  void setCharacterOn(Record& record, bool on)
  {
    if (record.characterOn == on)
      return;

    record.characterOn = on;
    changed = true;

    if (!on)
    {
      endContacts(record.body.GetIndexAndSequenceNumber());
      bodies().RemoveBody(record.body);
      return;
    }

    const TransformComponent pose =
        TransformComponent::fromMatrix(record.lastWorld);
    record.character->SetPosition(toJolt(pose.position));
    record.character->SetRotation(toJolt(pose.rotation));
    record.character->SetLinearVelocity(JPH::Vec3::sZero());
    record.launch = glm::vec3(0.0f);
    record.velocity = glm::vec3(0.0f);
    bodies().AddBody(record.body, JPH::EActivation::DontActivate);
    bodies().SetPositionAndRotation(record.body,
                                    toJolt(pose.position),
                                    toJolt(pose.rotation),
                                    JPH::EActivation::DontActivate);
    CharacterFilters filters = filtersOf(record);
    record.character->RefreshContacts(filters.broadPhase,
                                      filters.layers,
                                      filters.self,
                                      filters.shapes,
                                      *tempAllocator);
  }

  // Moves every character in the world `seconds` along: each asked
  // velocity, gravity and launch swept through the world (sliding, stepping
  // up and down, pushing loose bodies), its proxy put where it ends, and its
  // entity's transform and ground state written.
  void moveCharacters(float seconds)
  {
    SFS_PROFILE_SCOPE("physics3D/characters");
    const glm::vec3 gravity = toGlm(physics.GetGravity());

    for (Record& record : records)
    {
      if (!record.character)
        continue;

      auto* controller =
          record.entity.getComponent<CharacterController3DComponent>();

      if (!controller)
        continue; // (gone: the next sync drops it)

      setCharacterOn(record, controller->enabled);

      if (!record.characterOn || seconds <= 0.0f)
        continue;

      JPH::CharacterVirtual& character = *record.character;
      character.SetMaxSlopeAngle(glm::radians(controller->maxSlope));
      character.SetMass(std::max(controller->mass, 0.001f));
      character.SetMaxStrength(std::max(controller->pushStrength, 0.0f));
      const glm::vec3 fall = gravity * controller->gravityScale;
      const bool grounded = character.GetGroundState() ==
                            JPH::CharacterBase::EGroundState::OnGround;
      const glm::vec3 before = toGlm(character.GetLinearVelocity());
      // On the ground it moves with what it stands on; off it, it keeps its
      // vertical speed. Gravity pulls either way (on the ground it presses
      // down, so it stays there).
      glm::vec3 velocity = grounded ? toGlm(character.GetGroundVelocity())
                                    : glm::vec3(0.0f, 0.0f, before.z);

      velocity += fall * seconds + record.launch;
      velocity += glm::vec3(controller->velocity, 0.0f);
      record.launch = glm::vec3(0.0f);
      character.SetLinearVelocity(toJolt(velocity));

      JPH::CharacterVirtual::ExtendedUpdateSettings update;
      update.mStickToFloorStepDown =
          JPH::Vec3(0.0f, 0.0f, -controller->stickDown);
      update.mWalkStairsStepUp = JPH::Vec3(0.0f, 0.0f, controller->stepHeight);
      CharacterFilters filters = filtersOf(record);
      character.ExtendedUpdate(seconds,
                               toJolt(fall),
                               update,
                               filters.broadPhase,
                               filters.layers,
                               filters.self,
                               filters.shapes,
                               *tempAllocator);

      // (On the ground, the push into it that held it there isn't speed.)
      record.velocity = toGlm(character.GetLinearVelocity());

      if (character.GetGroundState() ==
          JPH::CharacterBase::EGroundState::OnGround)
        record.velocity.z = character.GetGroundVelocity().GetZ();

      const JPH::RVec3 at = character.GetPosition();
      bodies().SetPositionAndRotation(record.body,
                                      at,
                                      character.GetRotation(),
                                      JPH::EActivation::DontActivate);

      switch (character.GetGroundState())
      {
      case JPH::CharacterBase::EGroundState::OnGround:
        controller->ground = CharacterGround::OnGround;
        break;
      case JPH::CharacterBase::EGroundState::OnSteepGround:
        controller->ground = CharacterGround::OnSteepGround;
        break;
      case JPH::CharacterBase::EGroundState::NotSupported:
        controller->ground = CharacterGround::Falling;
        break;
      case JPH::CharacterBase::EGroundState::InAir:
        controller->ground = CharacterGround::InAir;
        break;
      }

      const bool touching = controller->ground != CharacterGround::InAir;
      controller->groundNormal = touching ? toGlm(character.GetGroundNormal())
                                          : glm::vec3(0.0f, 0.0f, 1.0f);
      controller->groundEntity =
          touching
              ? entityOf(
                    character.GetGroundBodyID().GetIndexAndSequenceNumber())
              : Entity();

      // Its position into its transform; its turn is code's.
      TransformComponent pose =
          TransformComponent::fromMatrix(record.lastWorld);
      pose.position = glm::vec3(at.GetX(), at.GetY(), at.GetZ());
      hierarchy::setWorldMatrix(record.entity, pose.matrix());
      record.lastWorld = hierarchy::worldMatrix(record.entity);
      record.chain.refresh();
      changed = true;
    }
  }

  // Takes away the body's constraint.
  void dropJoint(Record& record)
  {
    physics.RemoveConstraint(record.joint);
    record.joint = nullptr;
    record.jointTo = JPH::BodyID();
    --jointCount;
  }

  // Holds the body to `to`'s by a swing-twist constraint at the joint's
  // pivot. The limits are about the joint's axes as they'd be with the bone
  // at rest under its parent (its RestPoseComponent, when it hangs from its
  // target), so they don't hang on the pose it went limp in.
  void makeJoint(Record& record,
                 const Record& to,
                 const CharacterJoint3DComponent& joint)
  {
    const glm::mat4& world = record.lastWorld;
    glm::mat4 rest = world;
    const RestPoseComponent* restPose =
        record.entity.getComponent<RestPoseComponent>();

    if (restPose && hierarchy::parentOf(record.entity) == to.entity)
      rest = to.lastWorld * TransformComponent(restPose->position,
                                               restPose->rotation,
                                               restPose->scale)
                                .matrix();

    const auto frame = [&](const glm::mat4& m,
                           JPH::RVec3& pivot,
                           JPH::Vec3& twist,
                           JPH::Vec3& plane)
    {
      const glm::mat3 turn(m);
      const glm::vec3 along = turn * joint.twistAxis;
      const glm::vec3 twistAxis = glm::length(along) > 1e-6f
                                      ? glm::normalize(along)
                                      : glm::vec3(0.0f, 0.0f, 1.0f);
      const glm::vec3 point = glm::vec3(m * glm::vec4(joint.anchor, 1.0f));
      pivot = JPH::RVec3(point.x, point.y, point.z);
      twist = toJolt(twistAxis);
      plane = toJolt(across(twistAxis, turn * joint.bendAxis));
    };

    JPH::SwingTwistConstraintSettings settings;
    settings.mSpace = JPH::EConstraintSpace::WorldSpace;
    frame(
        rest, settings.mPosition1, settings.mTwistAxis1, settings.mPlaneAxis1);
    frame(
        world, settings.mPosition2, settings.mTwistAxis2, settings.mPlaneAxis2);
    // Jolt's plane cone is the swing within the plane of the twist and plane
    // axes, a turn about the third axis; its normal cone is the turn about
    // the plane axis, the bend axis here.
    settings.mNormalHalfConeAngle =
        glm::radians(std::clamp(joint.bendLimit, 0.0f, 180.0f));
    settings.mPlaneHalfConeAngle =
        glm::radians(std::clamp(joint.sideLimit, 0.0f, 180.0f));
    settings.mTwistMinAngle =
        glm::radians(std::clamp(joint.twistMin, -180.0f, 0.0f));
    settings.mTwistMaxAngle =
        glm::radians(std::clamp(joint.twistMax, 0.0f, 180.0f));
    settings.mMaxFrictionTorque = std::max(joint.friction, 0.0f);
    JPH::TwoBodyConstraint* made =
        bodies().CreateConstraint(&settings, to.body, record.body);

    if (!made)
    {
      LOG_ERROR("PhysicsSystem3D: can't make a joint");
      return;
    }

    physics.AddConstraint(made);
    bodies().ActivateConstraint(made);
    record.joint = made;
    record.jointTo = to.body;
    record.jointDesc = joint;
    ++jointCount;
  }

  // Ragdolls turned on or off since the last update: on, their bones get
  // bodies (when it looks for bodies, below) starting at the speed of the
  // nearest moving body at or above them; off, their bones lose them. A
  // ragdoll added over bodies already made (its bones loaded before it)
  // takes theirs away too.
  void syncRagdolls(Registry& registry)
  {
    for (const Entity& entity : registry.query<RagdollComponent>())
    {
      RagdollComponent* found = entity.getComponent<RagdollComponent>();

      if (!found)
        continue;

      RagdollComponent& ragdoll = *found;

      if (ragdoll.simulating == ragdoll.built)
        continue;

      ragdoll.built = ragdoll.simulating;

      if (ragdoll.built)
      {
        ragdoll.inherited = glm::vec3(0.0f);

        for (Entity at = entity; at.isValid(); at = hierarchy::parentOf(at))
        {
          const Record* moving = find(at);

          if (moving && moving->desc.motion != JPH::EMotionType::Static)
          {
            ragdoll.inherited = toGlm(bodies().GetLinearVelocity(moving->body));
            break;
          }
        }

        lookAgain = true;
        continue;
      }

      for (int slot = static_cast<int>(records.size()) - 1; slot >= 0; --slot)
        if (records[slot].ragdoll == entity && records[slot].entity != entity)
          removeAt(slot);
    }

    const uint64_t changes = registry.componentChanges<RagdollComponent>();

    if (changes == ragdollsSeen)
      return;

    ragdollsSeen = changes;

    for (int slot = static_cast<int>(records.size()) - 1; slot >= 0; --slot)
      if (dormant(records[slot].entity, records[slot].parts))
        removeAt(slot);
  }

  // Makes the constraints of joints whose bodies both exist, and takes away
  // those whose bodies or targets changed: only when a joint, a joint's
  // target or a body has come or gone since the last look.
  void syncJoints(Registry& registry)
  {
    const JointsSeen now{registry.componentChanges<CharacterJoint3DComponent>(),
                         registry.relationChanges<CharacterJoint3DComponent>(),
                         revision};

    if (now == jointsSeen)
      return;

    jointsSeen = now;

    for (const Entity& entity : registry.query<CharacterJoint3DComponent>())
    {
      const int slot = slotOf(entity.getId());

      if (slot < 0 || records[slot].entity != entity)
        continue;

      Record& record = records[slot];
      const CharacterJoint3DComponent* held =
          entity.getComponent<CharacterJoint3DComponent>();

      // (Listed, but its joint just went with its target: none now.)
      if (!held)
      {
        if (record.joint)
          dropJoint(record);

        continue;
      }

      const CharacterJoint3DComponent& joint = *held;
      const EntityView target = entity.target<CharacterJoint3DComponent>();
      const Record* to =
          target.isValid() ? find(registry.getEntity(target)) : nullptr;

      if (to == &record)
        to = nullptr;

      if (record.joint && to && record.jointTo == to->body &&
          sameWords(reinterpret_cast<const std::byte*>(&joint),
                    reinterpret_cast<const std::byte*>(&record.jointDesc),
                    sizeof(CharacterJoint3DComponent)))
        continue;

      if (record.joint)
        dropJoint(record);

      if (to)
        makeJoint(record, *to, joint);
    }
  }

  // Removes the body at `slot`; the last record takes its place.
  void removeAt(int slot)
  {
    Record& record = records[slot];
    const JPH::uint32 key = record.body.GetIndexAndSequenceNumber();

    // Its joint goes with it, and so do those held to it (made again if it
    // comes back).
    if (jointCount > 0)
      for (Record& other : records)
        if (other.joint && (&other == &record || other.jointTo == record.body))
          dropJoint(other);

    // Its contacts end with it.
    endContacts(key);
    destroyBody(record.body);
    entityByBody.erase(key);

    if (record.desc.motion == JPH::EMotionType::Dynamic)
      --dynamicCount;

    if (record.pendingMove)
      --pendingCount;

    staticRevision += inSnapshots(record.desc) ? 1 : 0;
    slots[record.entity.getId()] = -1;

    if (slot + 1 != static_cast<int>(records.size()))
    {
      record = std::move(records.back());
      slots[record.entity.getId()] = slot;
    }

    records.pop_back();
    ++revision;
    changed = true;
    watchesStale = true;
  }

  // A frozen copy of the bodies snapshots hold, of the entities `include`
  // accepts.
  std::shared_ptr<const CollisionWorld3D>
  snapshot(FunctionRef<bool(const Entity&)> include) const
  {
    std::vector<CollisionWorld3D::Body> bodies;
    bodies.reserve(records.size());

    for (const Impl::Record& record : records)
    {
      if (!inSnapshots(record.desc) || !include(record.entity))
        continue;

      CollisionWorld3D::Body body;
      body.id = record.entity.getId();
      body.layer = 31;
      const TransformComponent pose =
          TransformComponent::fromMatrix(record.lastWorld);
      body.position = pose.position;
      body.rotation = pose.rotation;

      for (const ColliderDesc& collider : record.desc.colliders)
      {
        if (collider.trigger)
          continue;

        body.layer =
            std::min(body.layer,
                     static_cast<uint32_t>(std::clamp(collider.layer, 0, 31)));
        CollisionShape3D shape;
        shape.offset = collider.offset;
        shape.size = collider.size;

        switch (collider.kind)
        {
        case ColliderDesc::Kind::Box:
          shape.kind = CollisionShape3D::Kind::Box;
          break;
        case ColliderDesc::Kind::Sphere:
          shape.kind = CollisionShape3D::Kind::Sphere;
          break;
        case ColliderDesc::Kind::Capsule:
          shape.kind = CollisionShape3D::Kind::Capsule;
          break;
        }

        body.shapes.push_back(shape);
      }

      if (!body.shapes.empty())
        bodies.push_back(std::move(body));
    }

    return std::make_shared<const CollisionWorld3D>(bodies);
  }

  Entity entityOf(JPH::uint32 body) const
  {
    const auto it = entityByBody.find(body);
    return it == entityByBody.end() ? Entity() : it->second;
  }

  void reportEnded(const BodyPair& pair, const ActivePair& active)
  {
    ended.push_back({.a = entityOf(pair.first),
                     .b = entityOf(pair.second),
                     .trigger = active.trigger,
                     .depth = active.depth});
  }

  // Bring the bodies in line with the components: new, removed, rebuilt and
  // moved-by-code bodies. Each body is checked every update: while no entity
  // has gained or lost the components a body is made from (or a transform or
  // parent), through what it found last time, a compare when nothing's
  // changed. The scene is searched for new bodies only when an entity has
  // gained or lost a collider (or, if it matters, a transform).
  void sync(Registry& registry, float frameTime)
  {
    stats.lookedForBodies = false;
    const bool fixedSteps = dynamicCount > 0;
    const Seen now{registry.componentChanges<BoxCollider3DComponent>(),
                   registry.componentChanges<SphereCollider3DComponent>(),
                   registry.componentChanges<CapsuleCollider3DComponent>(),
                   registry.componentChanges<RigidBody3DComponent>(),
                   registry.componentChanges<CharacterController3DComponent>(),
                   registry.componentChanges<TransformComponent>(),
                   registry.links().linkVersion};
    const bool settled = now == seen;

    // Backwards: a removed body's place is taken by one already checked.
    if (!settled || watchesStale)
    {
      for (int slot = static_cast<int>(records.size()) - 1; slot >= 0; --slot)
        check(slot, frameTime, fixedSteps, settled);
    }
    else
    {
      // Just the bodies something of theirs changed for.
      findChanged();

      for (const int slot : dirtySlots)
        check(slot, frameTime, fixedSteps, settled);
    }

    const bool look = now.box != seen.box || now.sphere != seen.sphere ||
                      now.capsule != seen.capsule ||
                      (orphans && now.transform != seen.transform) || lookAgain;
    seen = now;

    if (look)
    {
      lookAgain = false;
      lookForBodies(registry);
    }

    if (watchesStale)
      listWatches();
  }

  // The slots of the bodies a watched component changed for, last first.
  void findChanged()
  {
    dirty.assign(records.size(), 0);
    dirtySlots.clear();

    for (const Watch& watch : watches)
    {
      std::byte* copy = watchedBytes.data() + watch.copy;

      if (sameWords(watch.at, copy, watch.size))
        continue;

      std::memcpy(copy, watch.at, watch.size);

      for (std::uint32_t i = watch.first; i < watch.last; ++i)
        if (!dirty[watchers[i]])
        {
          dirty[watchers[i]] = 1;
          dirtySlots.push_back(watchers[i]);
        }
    }

    std::sort(dirtySlots.begin(), dirtySlots.end(), std::greater<int>());
  }

  void listWatches()
  {
    // In memory order (a component type's are stored by entity id), so the
    // compares run through memory rather than jump about it.
    struct Entry
    {
      const std::byte* at;
      std::size_t size;
      int slot;
    };
    std::vector<Entry> entries;
    const auto watch = [&](const void* at, std::size_t size, int slot)
    {
      if (at)
        entries.push_back({.at = static_cast<const std::byte*>(at),
                           .size = size,
                           .slot = slot});
    };

    for (int slot = 0; slot < static_cast<int>(records.size()); ++slot)
    {
      const Record& record = records[slot];

      for (const Chain::Link& link : record.chain.links)
        watch(link.transform, sizeof(TransformComponent), slot);

      watch(record.parts.box, sizeof(BoxCollider3DComponent), slot);
      watch(record.parts.sphere, sizeof(SphereCollider3DComponent), slot);
      watch(record.parts.capsule, sizeof(CapsuleCollider3DComponent), slot);
      watch(record.parts.rigid, sizeof(RigidBody3DComponent), slot);
    }

    std::sort(entries.begin(),
              entries.end(),
              [](const Entry& a, const Entry& b)
              { return std::less<const std::byte*>()(a.at, b.at); });

    // One watch a component, however many bodies it's part of.
    watches.clear();
    watchedBytes.clear();
    watchers.clear();

    for (const Entry& entry : entries)
    {
      if (watches.empty() || watches.back().at != entry.at)
      {
        Watch added;
        added.at = entry.at;
        added.size = static_cast<std::uint32_t>(entry.size);
        added.copy = static_cast<std::uint32_t>(watchedBytes.size());
        added.first = static_cast<std::uint32_t>(watchers.size());
        watchedBytes.insert(
            watchedBytes.end(), entry.at, entry.at + entry.size);
        watches.push_back(added);
      }

      watchers.push_back(entry.slot);
      watches.back().last = static_cast<std::uint32_t>(watchers.size());
    }

    watchesStale = false;
  }

  // Whether the body at `slot` still matches its entity: removes, rebuilds
  // or moves it if not. `settled`: no entity has gained or lost a component
  // the body's made from since the last check.
  void check(int slot, float frameTime, bool fixedSteps, bool settled)
  {
    Record& record = records[slot];
    const Entity entity = record.entity;

    if (!settled)
    {
      if (!entity.isValid() || !entity.hasComponent<TransformComponent>())
      {
        removeAt(slot);
        return;
      }

      const Parts parts = Parts::of(entity);

      // (Or moved under a ragdoll that isn't simulating: a bone, no body.)
      if (!parts.anyCollider() || dormant(entity, parts))
      {
        removeAt(slot);
        return;
      }

      // (A component stays put while the entity has it: its parts and
      // ancestors are watched where they were unless some came or went.)
      scratch.cache(entity);

      if (!(parts == record.parts) || !scratch.sameLinks(record.chain))
        watchesStale = true;

      record.parts = parts;
      std::swap(record.chain.links, scratch.links);
    }

    glm::mat4 world = record.lastWorld;

    switch (settled ? record.chain.state() : Chain::State::Moved)
    {
    case Chain::State::Same:
      break;
    case Chain::State::Moved:
      record.chain.refresh();
      world = hierarchy::worldMatrix(entity);
      break;
    case Chain::State::Relinked:
      // (Moved under a ragdoll that isn't simulating: a bone with no body.)
      if (dormant(entity, record.parts))
      {
        removeAt(slot);
        return;
      }

      record.chain.cache(entity);
      world = hierarchy::worldMatrix(entity);
      watchesStale = true;
      break;
    }

    const bool moved = world != record.lastWorld;

    // (A turned matrix's scale comes out a little different each time: only
    // a real change of scale rebuilds the body.)
    if (!matches(record.parts, record.desc) ||
        (moved && !sameScale(worldScale(world), record.desc.scale)))
    {
      std::optional<BodyDesc> desc = describe(record.parts, world);

      if (!desc || !(*desc == record.desc))
      {
        const Parts parts = record.parts;
        removeAt(slot); // a different body now: made again

        if (desc)
          addRecord(entity, parts, std::move(*desc), world);

        return;
      }
    }

    if (moved || (fixedSteps && record.pendingMove))
      move(record, world, frameTime, fixedSteps);

    if (record.desc.motion == JPH::EMotionType::Dynamic && record.parts.rigid)
      takeVelocity(record, *record.parts.rigid);
  }

  // Gives a dynamic body the velocities game code wrote on its component
  // since they were last given.
  void takeVelocity(Record& record, const RigidBody3DComponent& rigid)
  {
    if (rigid.velocity != record.velocity)
    {
      record.velocity = rigid.velocity;
      bodies().SetLinearVelocity(record.body, toJolt(rigid.velocity));
    }

    if (rigid.angularVelocity != record.angularVelocity)
    {
      record.angularVelocity = rigid.angularVelocity;

      if (!record.desc.body.lockRotation)
        bodies().SetAngularVelocity(record.body, toJolt(rigid.angularVelocity));
    }
  }

  // Moved by code since the last update.
  void
  move(Record& record, const glm::mat4& world, float frameTime, bool fixedSteps)
  {
    const TransformComponent pose = TransformComponent::fromMatrix(world);

    // A character moved by code is put there.
    if (record.character)
    {
      record.character->SetPosition(toJolt(pose.position));
      record.character->SetRotation(toJolt(pose.rotation));

      if (record.characterOn)
        bodies().SetPositionAndRotation(record.body,
                                        toJolt(pose.position),
                                        toJolt(pose.rotation),
                                        JPH::EActivation::DontActivate);

      record.lastWorld = world;
      changed = true;
      return;
    }

    switch (record.desc.motion)
    {
    case JPH::EMotionType::Static:
      bodies().SetPositionAndRotation(record.body,
                                      toJolt(pose.position),
                                      toJolt(pose.rotation),
                                      JPH::EActivation::DontActivate);
      ++revision;
      staticRevision += record.desc.sensor ? 0 : 1;
      changed = true;
      break;
    case JPH::EMotionType::Kinematic:
      if (fixedSteps)
      {
        // Moves through the world (pushing what's in the way) over this
        // frame.
        bodies().MoveKinematic(record.body,
                               toJolt(pose.position),
                               toJolt(pose.rotation),
                               std::max(frameTime, STEP));
        record.joltWorld = world;
        record.coasting = true;

        if (record.pendingMove)
        {
          record.pendingMove = false;
          --pendingCount;
        }
      }
      else if (!record.pendingMove)
      {
        // Moved there at the next step.
        record.pendingMove = true;
        ++pendingCount;
      }

      break;
    case JPH::EMotionType::Dynamic:
      bodies().SetPositionAndRotation(record.body,
                                      toJolt(pose.position),
                                      toJolt(pose.rotation),
                                      JPH::EActivation::Activate);
      changed = true;
      break;
    }

    record.lastWorld = world;
  }

  // New bodies: entities with a transform and a collider but no body yet.
  void lookForBodies(Registry& registry)
  {
    stats.lookedForBodies = true;
    orphans = false;
    bool created = false;
    const auto visit = [&](const Entity& entity)
    {
      if (find(entity))
        return;

      if (!entity.hasComponent<TransformComponent>())
      {
        orphans = true;
        return;
      }

      const Parts parts = Parts::of(entity);

      // (A ragdoll's bone gets its body when the ragdoll goes limp.)
      if (dormant(entity, parts))
        return;

      const glm::mat4 world = hierarchy::worldMatrix(entity);

      if (std::optional<BodyDesc> desc = describe(parts, world))
        created = addRecord(entity, parts, std::move(*desc), world) || created;
    };

    for (const Entity& entity : registry.query<BoxCollider3DComponent>())
      visit(entity);

    for (const Entity& entity : registry.query<SphereCollider3DComponent>())
      visit(entity);

    for (const Entity& entity : registry.query<CapsuleCollider3DComponent>())
      visit(entity);

    // A big batch (a scene's first update) makes the broad phase lopsided.
    if (created && !optimised)
    {
      physics.OptimizeBroadPhase();
      optimised = true;
    }
  }

  void step(float seconds)
  {
    {
      SFS_PROFILE_SCOPE("physics3D/step");
      physics.Update(seconds, 1, tempAllocator.get(), jobs.get());
    }
    collectContacts();
    ++stats.steps;
  }

  // With dynamic bodies: fixed steps of STEP, and their poses read back.
  void stepFixed(double deltaTime)
  {
    sinceStep = 0.0;
    changed = false;
    accumulator += deltaTime;
    int steps = 0;

    while (accumulator >= STEP && steps < MAX_STEPS_PER_UPDATE)
    {
      step(STEP);
      accumulator -= STEP;
      ++steps;
    }

    if (steps == MAX_STEPS_PER_UPDATE)
      accumulator = 0.0; // fell behind: drop the rest rather than catch up

    if (steps > 0)
      writeBack();
  }

  // How many steps the kinematic bodies' moves since the last one need
  // (none: not yet).
  int stepsNeeded() const
  {
    float most = 0.0f; // the furthest any went, in steps' worth

    for (const Record& record : records)
    {
      if (!record.pendingMove)
        continue;

      const TransformComponent from =
          TransformComponent::fromMatrix(record.joltWorld);
      const TransformComponent to =
          TransformComponent::fromMatrix(record.lastWorld);
      const glm::vec3 offset = to.position - from.position;
      const float distance = glm::length(offset);
      // Its width along the way: how far it may go between looks.
      float along = 0.0f;

      if (distance > 0.0f)
      {
        const glm::vec3 way =
            glm::abs(glm::inverse(to.rotation) * (offset / distance));
        along = 2.0f * WIDTH_PER_STEP * glm::dot(way, record.halfExtent);
      }

      const float narrowest =
          2.0f * WIDTH_PER_STEP *
          std::min(
              {record.halfExtent.x, record.halfExtent.y, record.halfExtent.z});
      const float turned =
          2.0f * std::acos(std::min(
                     std::abs(glm::dot(from.rotation, to.rotation)), 1.0f));
      const float steps =
          distance / std::clamp(along, MIN_TRAVEL, MAX_TRAVEL) +
          turned * record.reach / std::clamp(narrowest, MIN_TRAVEL, MAX_TRAVEL);
      most = std::max(most, steps);
    }

    // (Just past a whole number of steps' worth: that many.)
    return most >= 1.0f ? static_cast<int>(std::ceil(most - 0.01f)) : 0;
  }

  // With no dynamic bodies: only when something has moved, appeared or
  // gone, in as few steps as finding every contact takes.
  void stepKinematic(double deltaTime, double timeScale)
  {
    accumulator = 0.0;

    if (pendingCount == 0 && !changed)
    {
      sinceStep = 0.0;
      return;
    }

    sinceStep += deltaTime;

    if (sinceStep <= 0.0)
      return; // (paused)

    const int needed = pendingCount > 0 ? stepsNeeded() : 0;

    if (!changed && needed == 0 &&
        sinceStep < STEP * std::max(timeScale, 1.0) * 0.999)
      return; // not far enough yet

    const float seconds = static_cast<float>(sinceStep);

    for (Record& record : records)
    {
      if (record.desc.motion != JPH::EMotionType::Kinematic)
        continue;

      if (record.pendingMove)
      {
        const TransformComponent pose =
            TransformComponent::fromMatrix(record.lastWorld);
        bodies().MoveKinematic(
            record.body, toJolt(pose.position), toJolt(pose.rotation), seconds);
        record.joltWorld = record.lastWorld;
        record.pendingMove = false;
        record.coasting = true;
      }
      else if (record.coasting)
      {
        // Stopped: it mustn't carry on at its last move's speed.
        bodies().SetLinearAndAngularVelocity(
            record.body, JPH::Vec3::sZero(), JPH::Vec3::sZero());
        record.coasting = false;
      }
    }

    pendingCount = 0;
    changed = false;
    sinceStep = 0.0;

    const int steps = std::clamp(needed, 1, MOST_SUBSTEPS);

    for (int i = 0; i < steps; ++i)
      step(seconds / static_cast<float>(steps));
  }

  // Dynamic bodies' new poses into their transforms, a parent's before its
  // children's (a ragdoll's bones hang from each other): a child's is worked
  // out from where its parent is now.
  void writeBack()
  {
    writeOrder.clear();

    for (int slot = 0; slot < static_cast<int>(records.size()); ++slot)
      if (records[slot].desc.motion == JPH::EMotionType::Dynamic &&
          bodies().IsActive(records[slot].body))
        writeOrder.push_back(slot);

    std::stable_sort(writeOrder.begin(),
                     writeOrder.end(),
                     [&](int a, int b) {
                       return records[a].chain.links.size() <
                              records[b].chain.links.size();
                     });

    for (const int slot : writeOrder)
    {
      Record& record = records[slot];
      JPH::RVec3 position;
      JPH::Quat rotation;
      bodies().GetPositionAndRotation(record.body, position, rotation);
      const glm::mat4 world =
          TransformComponent(
              toGlm(position), toGlm(rotation), record.desc.scale)
              .matrix();
      hierarchy::setWorldMatrix(record.entity, world);
      // As it reads back, so it doesn't look moved-by-code next time.
      record.lastWorld = hierarchy::worldMatrix(record.entity);
      record.chain.refresh();
    }
  }

  void collectContacts()
  {
    SFS_PROFILE_SCOPE("physics3D/contacts");
    // (Pairs that went deeper this update, and where each is in `deepened`.)
    std::map<BodyPair, size_t> deeper;
    const auto deepen =
        [&](const BodyPair& pair, ActivePair& active, float depth)
    {
      if (active.trigger || depth <= active.depth)
        return;

      active.depth = depth;
      const auto [at, first] = deeper.try_emplace(pair, deepened.size());

      if (first)
        deepened.push_back({.a = entityOf(pair.first),
                            .b = entityOf(pair.second),
                            .depth = depth});
      else
        deepened[at->second].depth = depth;
    };

    for (const ContactCollector::Change& change : contacts.changes)
    {
      if (change.happened == ContactCollector::Happened::Began)
      {
        ActivePair& active = activePairs[change.pair];

        if (active.count++ == 0)
        {
          active.trigger = change.trigger;
          active.depth = change.depth;
          begun.push_back({.a = entityOf(change.pair.first),
                           .b = entityOf(change.pair.second),
                           .trigger = change.trigger,
                           .point = change.point,
                           .depth = change.depth,
                           .relativeVelocity = change.relativeVelocity});
        }
        else
          deepen(change.pair, active, change.depth);

        continue;
      }

      const auto it = activePairs.find(change.pair);

      if (it == activePairs.end())
        continue;

      if (change.happened == ContactCollector::Happened::WentDeeper)
      {
        deepen(change.pair, it->second, change.depth);
        continue;
      }

      if (--it->second.count == 0)
      {
        reportEnded(change.pair, it->second);
        activePairs.erase(it);
      }
    }

    contacts.changes.clear();
  }
};

// --- overlap queries
// -------------------------------------------------------------

namespace
{

// Skips the static or the moving bodies' half of the broad phase when an
// overlap filter leaves them all out.
class OverlapBroadPhase final : public JPH::BroadPhaseLayerFilter
{
public:
  explicit OverlapBroadPhase(const OverlapFilter3D& filter)
      : m_static(filter.staticBodies),
        m_moving(filter.kinematicBodies || filter.dynamicBodies)
  {
  }

  bool ShouldCollide(JPH::BroadPhaseLayer layer) const override
  {
    return layer == JPH::BroadPhaseLayer(STATIC_LAYER) ? m_static : m_moving;
  }

private:
  bool m_static;
  bool m_moving;
};

} // namespace

// The bodies an overlap filter counts.
class PhysicsSystem3D::Impl::OverlapBodies final : public JPH::BodyFilter
{
public:
  OverlapBodies(const Impl& impl, const OverlapFilter3D& filter)
      : m_impl(impl), m_filter(filter),
        m_anyEntity(filter.layers == ~0u && filter.ignore.empty())
  {
  }

  bool ShouldCollideLocked(const JPH::Body& body) const override
  {
    if (body.IsSensor() && !m_filter.triggers)
      return false;

    switch (body.GetMotionType())
    {
    case JPH::EMotionType::Static:
      if (!m_filter.staticBodies)
        return false;

      break;
    case JPH::EMotionType::Kinematic:
      if (!m_filter.kinematicBodies)
        return false;

      break;
    case JPH::EMotionType::Dynamic:
      if (!m_filter.dynamicBodies)
        return false;

      break;
    }

    if (m_anyEntity)
      return true;

    const Record* record = m_impl.recordOf(body);

    if (!record || (record->layers & m_filter.layers) == 0)
      return false;

    return std::find(m_filter.ignore.begin(),
                     m_filter.ignore.end(),
                     EntityView(record->entity)) == m_filter.ignore.end();
  }

private:
  const Impl& m_impl;
  const OverlapFilter3D& m_filter;
  bool m_anyEntity; // every layer counts and nothing is ignored
};

// Writes the entity of each body the query's shape overlaps into the
// caller's buffer, once, and stops when it's full. Jolt hands over a body's
// hits together, after OnBody().
class PhysicsSystem3D::Impl::OverlapEntities final
    : public JPH::CollideShapeCollector
{
public:
  OverlapEntities(const Impl& impl, std::span<EntityView> out)
      : m_impl(impl), m_out(out)
  {
  }

  void AddHit(const JPH::CollideShapeResult&) override
  {
    if (m_taken || !m_body)
      return;

    m_taken = true;
    m_out[m_count++] = m_body->entity;

    if (m_count == m_out.size())
      ForceEarlyOut();
  }

  std::size_t count() const { return m_count; }

  void OnBody(const JPH::Body& body) override
  {
    m_body = m_impl.recordOf(body);
    m_taken = false;
  }

private:
  const Impl& m_impl;
  std::span<EntityView> m_out;
  std::size_t m_count = 0;
  const Record* m_body = nullptr;
  bool m_taken = false;
};

PhysicsSystem3D::PhysicsSystem3D(Scene* scene)
    : m(std::make_unique<Impl>()), m_scene(scene)
{
}

PhysicsSystem3D::~PhysicsSystem3D() = default;

void PhysicsSystem3D::setGravity(const glm::vec3& gravity)
{
  m->physics.SetGravity(toJolt(gravity));
}

glm::vec3 PhysicsSystem3D::gravity() const
{
  return toGlm(m->physics.GetGravity());
}

void PhysicsSystem3D::update(double deltaTime)
{
  m->begun.clear();
  m->ended.clear();
  m->deepened.clear();
  m->stats.steps = 0;

  if (!registry)
    return;

  {
    SFS_PROFILE_SCOPE("physics3D/sync");
    // (The scene's layer matrix, as of this update: none, every layer meets.)
    const PhysicsLayers3D* layers =
        registry->sceneData<const PhysicsLayers3D>();
    m->layerPairs.ignores =
        layers ? layers->ignores : std::array<uint32_t, 32>{};
    m->syncRagdolls(*registry);
    m->sync(*registry, static_cast<float>(deltaTime));
    m->syncJoints(*registry);
  }

  // Characters walk before the bodies step, so their proxies are where they
  // went when contacts are found.
  m->moveCharacters(static_cast<float>(deltaTime));

  if (m->dynamicCount > 0)
  {
    // (Kinematic bodies moved before there were dynamic ones.)
    if (m->pendingCount > 0)
      for (Impl::Record& record : m->records)
        if (record.pendingMove)
          m->move(record,
                  record.lastWorld,
                  static_cast<float>(deltaTime),
                  /*fixedSteps*/ true);

    m->stepFixed(deltaTime);
  }
  else
    m->stepKinematic(deltaTime, time().timeScale());

  sendContacts();

  if (!m_scene)
    return;

  // Copied: a handler may destroy entities or switch scenes.
  const std::vector<Contact3D> begun = m->begun;
  const std::vector<Contact3D> ended = m->ended;

  for (const Contact3D& contact : begun)
    m_scene->notifyContact(contact, true);

  for (const Contact3D& contact : ended)
    m_scene->notifyContact(contact, false);
}

std::optional<RaycastHit3D> PhysicsSystem3D::raycast(const Ray& ray,
                                                     float maxDistance) const
{
  class SolidOnly : public JPH::BodyFilter
  {
  public:
    bool ShouldCollideLocked(const JPH::Body& body) const override
    {
      return !body.IsSensor();
    }
  };

  const JPH::RRayCast cast{
      toJolt(ray.origin), toJolt(ray.direction * maxDistance)};
  JPH::RayCastResult hit;

  if (!m->physics.GetNarrowPhaseQuery().CastRay(cast, hit, {}, {}, SolidOnly()))
    return std::nullopt;

  RaycastHit3D result;
  const JPH::RVec3 point = cast.GetPointOnRay(hit.mFraction);
  result.entity = m->entityOf(hit.mBodyID.GetIndexAndSequenceNumber());
  result.point = toGlm(point);
  result.distance = hit.mFraction * maxDistance;
  JPH::BodyLockRead lock(m->physics.GetBodyLockInterface(), hit.mBodyID);

  if (lock.Succeeded())
    result.normal = toGlm(
        lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));

  return result;
}

std::size_t PhysicsSystem3D::raycastAll(const Ray& ray,
                                        std::span<RaycastHit3D> out,
                                        float maxDistance) const
{
  if (out.empty())
    return 0;

  class SolidOnly : public JPH::BodyFilter
  {
  public:
    bool ShouldCollideLocked(const JPH::Body& body) const override
    {
      return !body.IsSensor();
    }
  };

  // Each body's nearest hit (a body of several shapes is met more than once),
  // in a buffer each thread reuses.
  class EachBody : public JPH::CastRayCollector
  {
  public:
    explicit EachBody(std::vector<JPH::RayCastResult>& found) : m_found(found)
    {
    }

    void AddHit(const JPH::RayCastResult& hit) override
    {
      for (JPH::RayCastResult& seen : m_found)
        if (seen.mBodyID == hit.mBodyID)
        {
          if (hit.mFraction < seen.mFraction)
            seen = hit;

          return;
        }

      m_found.push_back(hit);
    }

  private:
    std::vector<JPH::RayCastResult>& m_found;
  };

  thread_local std::vector<JPH::RayCastResult> found;
  found.clear();
  const JPH::RRayCast cast{
      toJolt(ray.origin), toJolt(ray.direction * maxDistance)};
  EachBody collector(found);
  m->physics.GetNarrowPhaseQuery().CastRay(
      cast, JPH::RayCastSettings(), collector, {}, {}, SolidOnly());
  std::sort(found.begin(),
            found.end(),
            [](const JPH::RayCastResult& a, const JPH::RayCastResult& b)
            { return a.mFraction < b.mFraction; });
  const std::size_t count = std::min(found.size(), out.size());

  for (std::size_t i = 0; i < count; ++i)
  {
    const JPH::RayCastResult& hit = found[i];
    const JPH::RVec3 point = cast.GetPointOnRay(hit.mFraction);
    RaycastHit3D& result = out[i];
    result = RaycastHit3D{};
    result.entity = m->entityOf(hit.mBodyID.GetIndexAndSequenceNumber());
    result.point = toGlm(point);
    result.distance = hit.mFraction * maxDistance;
    JPH::BodyLockRead lock(m->physics.GetBodyLockInterface(), hit.mBodyID);

    if (lock.Succeeded())
      result.normal = toGlm(
          lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, point));
  }

  return count;
}

std::size_t PhysicsSystem3D::overlap(const CollisionShape3D& shape,
                                     const glm::vec3& position,
                                     const glm::quat& rotation,
                                     const OverlapFilter3D& filter,
                                     std::span<EntityView> out) const
{
  if (out.empty())
    return 0;

  const collisionWorld::LocalShape query(shape);
  const JPH::CollideShapeSettings settings;
  const OverlapBroadPhase broadPhase(filter);
  const Impl::OverlapBodies bodies(*m, filter);
  Impl::OverlapEntities entities(*m, out);
  m->physics.GetNarrowPhaseQuery().CollideShape(
      query.shape(),
      JPH::Vec3::sReplicate(1.0f),
      query.centreOfMass(position, rotation),
      settings,
      JPH::RVec3::sZero(),
      entities,
      broadPhase,
      {},
      bodies);
  return entities.count();
}

glm::vec3 PhysicsSystem3D::velocity(const Entity& entity) const
{
  if (const Impl::Record* record = m->find(entity); record && record->character)
    return record->characterOn ? record->velocity : glm::vec3(0.0f);

  const auto body = m->dynamicBody(entity);
  return body ? toGlm(m->bodies().GetLinearVelocity(*body)) : glm::vec3(0.0f);
}

glm::vec3 PhysicsSystem3D::angularVelocity(const Entity& entity) const
{
  const auto body = m->dynamicBody(entity);
  return body ? toGlm(m->bodies().GetAngularVelocity(*body)) : glm::vec3(0.0f);
}

void PhysicsSystem3D::addImpulse(const Entity& entity, const glm::vec3& impulse)
{
  if (const auto body = m->dynamicBody(entity))
    m->bodies().AddImpulse(*body, toJolt(impulse));
}

void PhysicsSystem3D::launch(const Entity& entity, const glm::vec3& velocity)
{
  const int slot = m->slotOf(entity.getId());

  if (slot >= 0 && m->records[slot].entity == entity &&
      m->records[slot].character)
    m->records[slot].launch += velocity;
}

void PhysicsSystem3D::addImpulseAt(const Entity& entity,
                                   const glm::vec3& impulse,
                                   const glm::vec3& point)
{
  if (const auto body = m->dynamicBody(entity))
    m->bodies().AddImpulse(
        *body, toJolt(impulse), JPH::RVec3(point.x, point.y, point.z));
}

void PhysicsSystem3D::addExplosionImpulse(const Entity& entity,
                                          float strength,
                                          const glm::vec3& centre,
                                          float radius,
                                          float upwards)
{
  const auto body = m->dynamicBody(entity);

  if (!body || radius <= 0.0f)
    return;

  // Out from the blast's middle (lowered by `upwards`, so it lifts), its
  // strength falling to none at its edge, through the body's centre of mass.
  const JPH::RVec3 centreOfMass = m->bodies().GetCenterOfMassPosition(*body);
  const glm::vec3 middle(
      centreOfMass.GetX(), centreOfMass.GetY(), centreOfMass.GetZ());
  const glm::vec3 from = centre - glm::vec3(0.0f, 0.0f, upwards);
  const float away = glm::distance(middle, centre);

  if (away >= radius)
    return;

  const glm::vec3 out = middle - from;
  const float length = glm::length(out);
  const glm::vec3 direction =
      length > 1e-5f ? out / length : glm::vec3(0.0f, 0.0f, 1.0f);
  m->bodies().AddImpulse(
      *body, toJolt(direction * strength * (1.0f - away / radius)));
}

void PhysicsSystem3D::addForce(const Entity& entity, const glm::vec3& force)
{
  if (const auto body = m->dynamicBody(entity))
    m->bodies().AddForce(*body, toJolt(force));
}

const PhysicsSystem3D::UpdateStats& PhysicsSystem3D::lastUpdateStats() const
{
  return m->stats;
}

bool PhysicsSystem3D::sleeping(const Entity& entity) const
{
  const auto body = m->dynamicBody(entity);
  return body && !m->bodies().IsActive(*body);
}

bool PhysicsSystem3D::hasBody(const Entity& entity) const
{
  return m->find(entity) != nullptr;
}

uint64_t PhysicsSystem3D::revision() const { return m->revision; }

std::shared_ptr<const CollisionWorld3D> PhysicsSystem3D::snapshot() const
{
  return m->snapshot([](const Entity&) { return true; });
}

std::shared_ptr<const CollisionWorld3D>
PhysicsSystem3D::snapshot(FunctionRef<bool(const Entity&)> include) const
{
  return m->snapshot(include);
}

uint64_t PhysicsSystem3D::staticRevision() const { return m->staticRevision; }

const std::vector<Contact3D>& PhysicsSystem3D::contactsBegun() const
{
  return m->begun;
}

const std::vector<Contact3D>& PhysicsSystem3D::contactsEnded() const
{
  return m->ended;
}

const std::vector<Contact3D>& PhysicsSystem3D::contactsDeepened() const
{
  return m->deepened;
}

void PhysicsSystem3D::sendContacts()
{
  // A body sends its contacts when its rigid body says so, or it's a trigger.
  // A body gone since (an ended contact's) has no record and sends nothing.
  const auto sends = [this](const Entity& entity)
  {
    const int slot = entity.isValid() ? m->slotOf(entity.getId()) : -1;

    if (slot < 0)
      return false;

    const Impl::Record& record = m->records[static_cast<std::size_t>(slot)];
    return record.desc.sensor ||
           (record.character
                ? record.parts.controller &&
                      record.parts.controller->sendsContacts
                : record.parts.rigid && record.parts.rigid->sendsContacts);
  };

  // Each contact about each side that sends it, `a` being that side.
  const auto sendAll =
      [&]<typename Event>(const std::vector<Contact3D>& contacts)
  {
    for (const Contact3D& contact : contacts)
    {
      if (sends(contact.a))
        send(contact.a, Event{contact});

      if (!(contact.b == contact.a) && sends(contact.b))
      {
        Contact3D swapped = contact;
        std::swap(swapped.a, swapped.b);
        swapped.relativeVelocity = -contact.relativeVelocity;
        send(swapped.a, Event{swapped});
      }
    }
  };

  sendAll.template operator()<ContactBegunEvent>(m->begun);
  sendAll.template operator()<ContactDeepenedEvent>(m->deepened);
  sendAll.template operator()<ContactEndedEvent>(m->ended);
}

} // namespace sfs
