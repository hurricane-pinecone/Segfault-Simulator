#pragma once

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfs
{

/**
 * One shape of a body or a probe: a box, a sphere or an upright capsule,
 * placed at `offset` and turned by `rotation` in its body's frame. Its fields
 * keep the order a shape is written in, kind, size, offset, rotation, rather
 * than the alphabetical one, as shapes are written out positionally.
 */
struct CollisionShape3D
{
  /** The kinds of shape. */
  enum class Kind
  {
    /** A box of full size `size`. */
    Box,
    /** A sphere of radius `size.x`. */
    Sphere,
    /** An upright capsule of radius `size.x` and total height `size.y`. */
    Capsule,
  };

  /**
   * Metres: the least half size, radius or half length a shape is built
   * with, as Jolt's convex shapes need some volume. Whatever bounds how far a
   * shape reaches takes it from here.
   */
  static constexpr float MIN_HALF = 0.005f;

  /** What kind of shape it is. */
  Kind kind = Kind::Box;
  /** Its size, read as its kind says. */
  glm::vec3 size{1.0f};
  /** Where its middle is in its body's frame. */
  glm::vec3 offset{0.0f};
  /** How it's turned in its body's frame. */
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

/**
 * A frozen copy of solid bodies for asking "would this fit here?" away from
 * the simulation: a planner trying a vehicle's boxes at thousands of poses,
 * on worker threads, while the game goes on. Built once from a list of
 * bodies, as PhysicsSystem3D::snapshot() makes one of the scene's, it never
 * changes, and any number of threads may query it at once.
 *
 * Queries take a Probe, shapes built once and tried at many poses, a pose, a
 * mask of the body layers that count, bit n for layer n as the colliders'
 * `layer` says, and the ids of bodies to leave out, such as a vehicle's own
 * parts.
 */
class CollisionWorld3D
{
public:
  /** A solid body as the world is built from it. */
  struct Body
  {
    /** The caller's id for it; PhysicsSystem3D's is the entity's id. */
    uint64_t id = 0;
    /** Its layer, 0 to 31. */
    uint32_t layer = 0;
    /** Where its origin is. */
    glm::vec3 position{0.0f};
    /** How it's turned. */
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    /** Its shapes, in its own frame. */
    std::vector<CollisionShape3D> shapes;
  };

  /**
   * Shapes to try at poses. Building them is the costly part, so a probe is
   * built once and reused.
   */
  class Probe
  {
  public:
    /** An empty probe, which overlaps nothing. */
    Probe() = default;
    /**
     * A probe of some shapes.
     * @param shapes the shapes, in the probe's frame
     */
    explicit Probe(std::span<const CollisionShape3D> shapes);

    /**
     * Whether it has no shapes, as when none could be built.
     * @return true when it's empty
     */
    bool empty() const { return !m_shape; }

  private:
    friend class CollisionWorld3D;

    /** The Jolt shape the probe's shapes make, held by its reference. */
    std::shared_ptr<const void> m_shape;
  };

  /** A body's shape a probe overlaps. */
  struct Hit
  {
    /** How far they overlap: the least distance that would part them. */
    float depth = 0.0f;
    /** The body's id, Body::id. */
    uint64_t id = 0;
    /** The body's layer. */
    uint32_t layer = 0;
    /** Which of the body's shapes it is: its index in Body::shapes. */
    uint32_t part = 0;
    /** Where they touch, on the body's shape. */
    glm::vec3 point{0.0f};
  };

  /**
   * A world of bodies, frozen as they are.
   * @param bodies the bodies, copied
   */
  explicit CollisionWorld3D(std::span<const Body> bodies);
  CollisionWorld3D(const CollisionWorld3D&) = delete;
  ~CollisionWorld3D();
  CollisionWorld3D& operator=(const CollisionWorld3D&) = delete;

  /**
   * The bodies it was built from: their shapes, poses, ids and layers.
   * @return the bodies
   */
  const std::vector<Body>& bodies() const;

  /**
   * How far along a straight sweep from `from` to `to`, turned `fromRotation`
   * all the way, the probe first touches a body.
   * @param probe the probe
   * @param from where the sweep starts
   * @param fromRotation how the probe is turned
   * @param to where the sweep ends
   * @param layers the layers whose bodies count
   * @param ignore the ids of the bodies left out
   * @return 0 to 1 along the sweep; nothing when it touches none
   */
  std::optional<float> cast(const Probe& probe,
                            const glm::vec3& from,
                            const glm::quat& fromRotation,
                            const glm::vec3& to,
                            uint32_t layers = ~0u,
                            std::span<const uint64_t> ignore = {}) const;

  /**
   * The probe's deepest overlap with a body at a pose.
   * @param probe the probe
   * @param position where it stands
   * @param rotation how it's turned
   * @param layers the layers whose bodies count
   * @param ignore the ids of the bodies left out
   * @return the deepest overlap; nothing when it overlaps none
   */
  std::optional<Hit> overlap(const Probe& probe,
                             const glm::vec3& position,
                             const glm::quat& rotation,
                             uint32_t layers = ~0u,
                             std::span<const uint64_t> ignore = {}) const;

  /**
   * Every body's shape the probe overlaps at a pose, each once, with its
   * deepest overlap with any of the probe's shapes: an all-hits overlap
   * query, as a physics engine's contact queries give them.
   * @param probe the probe
   * @param position where it stands
   * @param rotation how it's turned
   * @param layers the layers whose bodies count
   * @param ignore the ids of the bodies left out
   * @param out the overlaps, cleared first, in no particular order
   */
  void overlapAll(const Probe& probe,
                  const glm::vec3& position,
                  const glm::quat& rotation,
                  uint32_t layers,
                  std::span<const uint64_t> ignore,
                  std::vector<Hit>& out) const;

  /**
   * Whether the probe at a pose overlaps any body.
   * @param probe the probe
   * @param position where it stands
   * @param rotation how it's turned
   * @param layers the layers whose bodies count
   * @param ignore the ids of the bodies left out
   * @return true when it overlaps one
   */
  bool overlaps(const Probe& probe,
                const glm::vec3& position,
                const glm::quat& rotation,
                uint32_t layers = ~0u,
                std::span<const uint64_t> ignore = {}) const;

  /**
   * How many bodies it holds.
   * @return the count
   */
  std::size_t size() const;

private:
  /** The Jolt world and the bodies it was built from. */
  struct Impl;

  /** Its Jolt world. */
  std::unique_ptr<Impl> m;
};

/**
 * A turn about Z, the usual turn of something standing on the ground.
 * @param yaw radians, counter-clockwise seen from above
 * @return the rotation
 */
inline glm::quat yawRotation(float yaw)
{
  return glm::quat(std::cos(0.5f * yaw), 0.0f, 0.0f, std::sin(0.5f * yaw));
}

} // namespace sfs
