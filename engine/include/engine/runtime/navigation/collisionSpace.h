#pragma once

#include "engine/core/util/functionRef.h"
#include "engine/runtime/navigation/clearanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sfs::nav
{

/**
 * Each collider's footprint on the ground as it stands, from one frozen
 * world: a box's outline yawed as it's turned, or the upright box round it
 * when tipped, and a sphere's or a capsule's circle, with its height band over
 * the ground under its middle and its body's id. THE one place a collider's
 * 2D outline is worked out: CollisionSpace::raster() and anything that traces
 * what's solid in 2D, such as a game's own obstacle outlines or its
 * cells, take it from here, never from a copy of their own.
 * @param world the frozen world
 * @param layers the layers whose bodies count
 * @param ignore the ids of the bodies left out
 * @param ground the ground; null for level ground at 0
 * @return one outline per shape of every body that counts
 */
std::vector<SolidOutline> footprints(const CollisionWorld3D& world,
                                     uint32_t layers = ~0u,
                                     std::span<const uint64_t> ignore = {},
                                     const Ground* ground = nullptr);

/**
 * The navigation Space of engine colliders: one or more frozen
 * CollisionWorld3Ds, such as the scene's static snapshot from
 * PhysicsSystem3D::snapshot() and parked vehicles in another, queried with
 * the vehicle's boxes as exact Jolt shapes, so a plan touches exactly what
 * the physics would. Heights count: a box only meets what its bottom..top
 * reaches, so a raised attachment clears a low rail. Safe from any thread.
 *
 * A broad phase goes first, the textbook distance-field test over a disc
 * cover (Ziegler and Stiller, 2010). Each world's clearance says how far each
 * point is at least from its nearest collider at any height: a
 * ClearanceField of Kind::Bound, made once per world and kept while the
 * world lives, or the colliders themselves for a world of a few. Each probe
 * shape is covered by discs laid on the pose untilted, and each disc's
 * radius is grown by the most the ground under the pose can lean that shape
 * over, from the ground's relief round it (Ground::reliefIn(), tiltIn()). A
 * probe whose every disc is clear by more than a hair is clear of the world
 * with no stance worked out and no Jolt query. Only a pose near something
 * gets its stance and the exact check, so the answers are the exact check's
 * by construction: the bound is conservative, never a guess. clearance()
 * reads each world's Voronoi field, a ClearanceField of Kind::Room, of the
 * colliders in the asking boxes' height band only, as prepareClearance()
 * makes it, and the room a way keeps is priced from it.
 */
class CollisionSpace : public Space
{
public:
  class Fields;

  /** How a CollisionSpace reads its worlds. */
  struct Options
  {
    /** Off: every fit and hit is asked of Jolt exactly, for tests. */
    bool broadPhase = true;
    /** How its clearance fields are laid out. */
    ClearanceField::Options clearance;
    /**
     * Where its clearance fields are kept, shared with every space over the
     * same worlds that's given the same: the scene's, from its
     * PlanningState. Null: its own, made for it alone.
     */
    std::shared_ptr<Fields> fields;
    /** The ground; null for level ground at 0. */
    std::shared_ptr<const Ground> ground;
    /**
     * Names the ground: spaces over the same world with the same key share
     * the room's fields, whose heights are over the ground. Whoever hands a
     * space a new ground gives it a new key; 0 is level ground, or the one
     * ground a game ever gives.
     */
    uint64_t groundKey = 0;
    /** The ids of bodies left out, such as the agent's own parts. */
    std::vector<uint64_t> ignore;
    /** The collider layers that count. */
    uint32_t layers = ~0u;
    /**
     * Metres up: a collider whose bottom is above it is left out of raster().
     */
    float rasterHigh = 4.5f;
    /** Metres up: a collider whose top is below it is left out of raster(). */
    float rasterLow = 0.05f;
  };

  /**
   * What CollisionSpaces work out once and share: the clearance fields made
   * over frozen worlds, each kept while its world lives, by the layers,
   * ignored ids, layout and band it was made for, and a room's by its
   * ground's key too, so a static world's is made once however many spaces
   * are made over it, one per change of what stands parked, and made again
   * over a new ground; and the probes prepared for boxes, which are the same
   * over any world, kept up to PREPARED_MOST. Safe from any thread.
   */
  class Fields
  {
  public:
    /**
     * A world's clearance field: the broad phase's of every collider with no
     * band, or the room's of those in `band`, their heights over the
     * options' ground; made if it isn't kept.
     * @param world the world
     * @param options the asking space's options
     * @param band the band; none for the broad phase's
     * @return the field
     */
    std::shared_ptr<const ClearanceField>
    fieldOf(const std::shared_ptr<const CollisionWorld3D>& world,
            const Options& options,
            std::optional<HeightBand> band);

    /**
     * A probe prepared for some boxes, kept from an earlier ask for the same
     * or made by `make` and kept.
     * @param boxes the boxes
     * @param grow metres added all round
     * @param extend metres added at either end
     * @param widen metres added either side
     * @param make makes the probe when none is kept
     * @return the probe
     */
    std::shared_ptr<const void>
    preparedOf(std::span<const Box3> boxes,
               float grow,
               float extend,
               float widen,
               FunctionRef<std::shared_ptr<const void>()> make);

  private:
    /** A field kept, with what it was made for. */
    struct Kept
    {
      /** The band; none for the broad phase's. */
      std::optional<HeightBand> band;
      /** The field. */
      std::shared_ptr<const ClearanceField> clearance;
      /** Its ground's key; 0 for the broad phase's, which has no heights. */
      uint64_t groundKey = 0;
      /** The bodies left out. */
      std::vector<uint64_t> ignore;
      /** The layers that count. */
      uint32_t layers = 0;
      /** Its layout. */
      ClearanceField::Options options;
      /** The world, to match by. */
      const CollisionWorld3D* raw = nullptr;
      /** The world, to know when it's gone. */
      std::weak_ptr<const CollisionWorld3D> world;
    };

    /** A probe kept, with the boxes and sizes it was prepared for. */
    struct KeptProbe
    {
      /** The boxes. */
      std::vector<Box3> boxes;
      /** Metres added at either end. */
      float extend = 0.0f;
      /** Metres added all round. */
      float grow = 0.0f;
      /** The probe. */
      std::shared_ptr<const void> probe;
      /** Metres added either side. */
      float widen = 0.0f;
    };

    /** The most probes kept; past it the oldest half are let go. */
    static constexpr std::size_t PREPARED_MOST = 4096;

    std::vector<Kept> m_kept;
    std::mutex m_mutex;
    /** The probes kept, by a hash of what they were prepared for. */
    std::unordered_multimap<uint64_t, KeptProbe> m_probes;
    /** The probes' hashes in the order they were kept. */
    std::vector<uint64_t> m_probeOrder;
  };

  /**
   * A space over frozen worlds.
   * @param worlds the worlds, each kept alive while the space lives
   * @param options how they're read
   */
  CollisionSpace(std::vector<std::shared_ptr<const CollisionWorld3D>> worlds,
                 Options options);
  CollisionSpace(const CollisionSpace&) = delete;
  ~CollisionSpace() override;
  CollisionSpace& operator=(const CollisionSpace&) = delete;
  Rect bounds() const override { return m_bounds; }
  /**
   * Each world's Voronoi field's room in the band, together by nearerOf().
   * @param prepared the fields, from prepareClearance()
   * @param point where from
   * @return the distances
   */
  Clearance clearance(const void* prepared, glm::vec2 point) const override;
  bool fits(const void* prepared, Pose2 pose) const override;
  /**
   * Its colliders' footprints: sfs::nav::footprints() of every world, by its
   * layers, ignored ids and ground, worked out the first time they're asked
   * for, since its worlds never change.
   * @return the footprints, kept while the space lives
   */
  const std::vector<SolidOutline>& footprints() const;
  std::optional<Hit> hit(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hitExcept(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore) const override;
  /**
   * How it reads its worlds: its layers, ignored ids, ground and fields.
   * @return the options it was made with
   */
  inline const Options& options() const { return m_options; }
  /**
   * Its footprints().
   * @return a copy of them
   */
  std::vector<SolidOutline> outlines() const override { return footprints(); }
  /**
   * Each world's body shapes the prepared shapes overlap, by Jolt's all-hits
   * overlap query after the broad phase; a part is the shape's index in its
   * body's CollisionWorld3D::Body::shapes. How deep is the boxes' ground-plane
   * depth in the shape's footprint, depthIn(), as a BoxSpace measures it, not
   * Jolt's own.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the bodies left out, besides its own
   * @param out the overlaps, added to
   */
  void overlaps(const void* prepared,
                Pose2 pose,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const override;
  std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                      float grow,
                                      float extend,
                                      float widen) const override;
  /**
   * Each world's Voronoi field of the colliders in the boxes' band, their
   * heights over the ground, made if it isn't yet and kept as the broad
   * phase's is.
   * @param boxes the boxes
   * @return the fields, for clearance()
   */
  std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const override;
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out) const override;

  /**
   * The frozen worlds it reads, as it was made with them: what a recording of
   * the space keeps, to make it again.
   * @return the worlds
   */
  inline const std::vector<std::shared_ptr<const CollisionWorld3D>>&
  worlds() const
  {
    return m_worlds;
  }

private:
  /** Where a shape's footprint is in footprints(), for outlineOf(). */
  struct FootAt
  {
    /** Its body's id. */
    uint64_t id = 0;
    /** Its index in footprints(). */
    uint32_t index = 0;
    /** Its index in its body's shapes. */
    uint32_t part = 0;
  };

  /** What prepare() hands back. */
  struct Prepared;

  /**
   * A tile of a relief lattice: the ground's relief round the poses of each
   * of its cells, for spans that reach up to one reach, its height range
   * and slope packed in one word with MADE set, 0 till it's made.
   */
  struct ReliefTile
  {
    /** Each cell's, row by row. */
    std::array<std::atomic<uint64_t>, 256> cells{};
  };

  /** One reach bin's relief lattice, its tiles made as they're read. */
  struct Reliefs
  {
    Reliefs(std::size_t tiles, float reach);
    Reliefs(const Reliefs&) = delete;
    ~Reliefs();
    Reliefs& operator=(const Reliefs&) = delete;

    /** How many tiles it has. */
    std::size_t count = 0;
    /** Metres round a pose the ground is read to. */
    float reach = 0.0f;
    /** Each tile, row by row; null till it's first read. */
    std::unique_ptr<std::atomic<ReliefTile*>[]> tiles;
  };

  /**
   * Each world's clearance for the broad phase, made the first time it's
   * asked for. A static world's is kept and shared while it lives.
   * @return one field per world, in their order
   */
  const std::vector<std::shared_ptr<const ClearanceField>>& clearances() const;

  /**
   * Whether a probe is clear of a world by its clearance, standing at a pose
   * however the ground can tilt it there: its circumscribed disc, or else
   * every disc of its cover, laid on the pose untilted is clear of the world
   * by more than its shapes' lean and a hair.
   * @param clear the world's clearance
   * @param p the probe
   * @param pose where it stands
   * @param leans each shape's lean, in metres
   * @return true when it's clear
   */
  static bool clearBy(const ClearanceField& clear,
                      const Prepared& p,
                      Pose2 pose,
                      std::span<const float> leans);

  /**
   * How far each shape of a probe can lean over at a pose: the most any
   * point of it moves along the ground when the stance tilts it as far as
   * the ground there can.
   * @param p the probe
   * @param pose where it stands
   * @param out each shape's, in metres, in this thread's scratch
   */
  void leansAt(const Prepared& p, Pose2 pose, std::vector<float>& out) const;

  /**
   * How far each shape of a probe leans over when it's tilted by at most a
   * pitch and roll: the most any point of it moves along the ground.
   * @param p the probe
   * @param tilt the most it's pitched and rolled either way
   * @param out each shape's, in metres
   */
  static void leansBy(const Prepared& p, Tilt tilt, std::vector<float>& out);

  /**
   * The bodies a query leaves out: its own exclusions and the query's
   * together. The broad phase's field counts every solid but its own
   * exclusions, so clear by it is clear.
   * @param ignore the query's
   * @return both, in this thread's scratch while there are any of the
   *   query's, valid until its next query
   */
  std::span<const uint64_t> leftOut(std::span<const uint64_t> ignore) const;

  /**
   * A body shape's footprint, by a binary search of the footprints, made if
   * they aren't yet.
   * @param id its body's id
   * @param part its index in its body's shapes
   * @return its footprint, or null for one left out of footprints()
   */
  const SolidOutline* outlineOf(uint64_t id, uint32_t part) const;

  /**
   * A probe for some boxes, as prepare() hands it back, made afresh.
   * @param boxes the boxes
   * @param grow metres added all round
   * @param extend metres added at either end
   * @param widen metres added either side
   * @return the probe
   */
  static std::shared_ptr<const void>
  prepared(std::span<const Box3> boxes, float grow, float extend, float widen);

  /**
   * THE query: the broad phase on each world, and on each it can't clear,
   * the stance worked out once and `exact` asked; counted and timed.
   * @param p the probe
   * @param pose where it stands
   * @param left the bodies left out of the exact query, leftOut()
   * @param exact a bool(std::size_t world, const Stance&) asking a world
   *   exactly, true to stop there
   * @return true when `exact` stopped it
   */
  template <typename Exact>
  bool query(const Prepared& p,
             Pose2 pose,
             std::span<const uint64_t> left,
             Exact&& exact) const;

  /**
   * The ground's relief round a pose, for everything a probe's stance reads,
   * from the relief lattice cell it's in: bounds over the cell grown by the
   * probe's reach bin. Off the lattice, read from the ground.
   * @param position where it stands
   * @param p the probe
   * @return the relief
   */
  GroundRelief reliefAt(glm::vec2 position, const Prepared& p) const;

  /** Metres across a cell of the relief lattices. */
  static constexpr float RELIEF_CELL = 4.0f;
  /**
   * How many reach bins the relief lattices keep; a larger reach is read
   * from the ground every time.
   */
  static constexpr std::size_t RELIEF_REACHES = 32;
  /** Metres a reach bin spans. */
  static constexpr float RELIEF_REACH_STEP = 1.0f;
  /** Cells along a relief tile's side. */
  static constexpr int RELIEF_TILE = 16;

  Rect m_bounds;
  mutable std::vector<std::shared_ptr<const ClearanceField>> m_clear;
  mutable std::atomic<bool> m_clearMade{false};
  mutable std::once_flag m_clearOnce;
  std::shared_ptr<Fields> m_fields;
  mutable std::vector<SolidOutline> m_foot;
  /** footprints()'s shapes sorted by id and part, for outlineOf(). */
  mutable std::vector<FootAt> m_footAt;
  mutable std::once_flag m_footOnce;
  Options m_options;
  /** The relief lattices' lowest corner. */
  glm::vec2 m_reliefLo{0.0f};
  /** The relief lattices' tiles across and up. */
  glm::ivec2 m_reliefTiles{0};
  /** Each reach bin's relief lattice, made as it's first read. */
  mutable std::array<std::atomic<Reliefs*>, RELIEF_REACHES> m_reliefs{};
  std::vector<std::shared_ptr<const CollisionWorld3D>> m_worlds;
};

} // namespace sfs::nav
