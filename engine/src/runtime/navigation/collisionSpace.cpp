#include "engine/runtime/navigation/collisionSpace.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/functionRef.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/clearanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{
/**
 * A hair more than the broad phase needs clear: Jolt's least half size of a
 * shape, CollisionShape3D::MIN_HALF, and rounding.
 */
constexpr float HAIR = 0.02f;

/**
 * Metres round the colliders the relief lattices cover: a pose further out
 * reads the ground for itself.
 */
constexpr float RELIEF_MARGIN = 64.0f;

/** The bit a relief cell's word carries once it's made. */
constexpr uint64_t RELIEF_MADE = 1ull << 63;

/**
 * Testing: every pose the broad phase settles is asked of Jolt too, and a
 * miss is logged as an error. SFS_BROAD_CHECK, development builds only.
 * @return whether it's on
 */
bool broadCheck()
{
  static const bool on = debugFeatures::flag("SFS_BROAD_CHECK");
  return on;
}

/**
 * Logs a pose the broad phase called clear that touches, the first 20.
 * @param pose the pose
 */
void broadMissed(Pose2 pose)
{
  static std::atomic<int> logged{0};

  if (logged++ >= 20)
    return;

  char line[200];
  std::snprintf(line,
                sizeof(line),
                "CollisionSpace: the broad phase called a pose clear that "
                "touches, at (%.3f, %.3f, %.4f)",
                pose.position.x,
                pose.position.y,
                pose.heading);
  LOG_ERROR(line);
}
} // namespace

/**
 * What prepare() hands back: the boxes as grown, whose outlines overlaps()
 * measures depths by, the probe, the discs covering its shapes as they'd
 * stand untilted, and how far each shape's points are from the reference
 * point, which bounds how far a tilt moves them.
 */
struct CollisionSpace::Prepared
{
  /** A disc of a shape's cover. */
  struct Disc
  {
    /** Its middle, in the body's frame. */
    glm::vec2 centre{0.0f};
    /** Its radius, in metres. */
    float radius = 0.0f;
    /** The index of the shape it covers. */
    uint32_t shape = 0;
  };

  /** The boxes as grown. */
  std::vector<Box3> boxes;
  /**
   * One disc round every disc of the cover, the probe's circumscribed one:
   * clear of a world, the probe is, with no disc of the cover looked at.
   */
  Disc cover;
  /** The discs covering every shape. */
  std::vector<Disc> discs;
  /** The Jolt probe. */
  CollisionWorld3D::Probe probe;
  /** The reach bin of its stance's reach, its relief lattice's. */
  std::size_t reachBin = 0;
  /** How far round its pose its stance reads the ground. */
  float reach = 0.0f;
  /** Each shape's farthest point from the reference point along x, y, z. */
  std::vector<glm::vec3> spread;
  /** What it stands on. */
  BoxBounds span;
};

CollisionSpace::CollisionSpace(
    std::vector<std::shared_ptr<const CollisionWorld3D>> worlds,
    Options options)
    : m_fields(options.fields ? options.fields : std::make_shared<Fields>()),
      m_options(std::move(options)), m_worlds(std::move(worlds))
{
  m_bounds = {glm::vec2(1e9f), glm::vec2(-1e9f)};

  for (const auto& w : m_worlds)
    for (const CollisionWorld3D::Body& b : w->bodies())
      for (const CollisionShape3D& s : b.shapes)
      {
        const float r =
            glm::length(glm::vec2(s.size)) + glm::length(glm::vec2(s.offset));
        const glm::vec2 c{b.position.x, b.position.y};
        m_bounds.lo = glm::min(m_bounds.lo, c - r);
        m_bounds.hi = glm::max(m_bounds.hi, c + r);
      }

  if (m_bounds.lo.x > m_bounds.hi.x)
    m_bounds = {glm::vec2(-1.0f), glm::vec2(1.0f)};

  m_reliefLo = m_bounds.lo - RELIEF_MARGIN;
  const float tile = RELIEF_CELL * static_cast<float>(RELIEF_TILE);
  m_reliefTiles =
      glm::ivec2(glm::ceil((m_bounds.hi + RELIEF_MARGIN - m_reliefLo) / tile));
}

CollisionSpace::~CollisionSpace()
{
  for (std::atomic<Reliefs*>& r : m_reliefs)
    delete r.load(std::memory_order_acquire);
}

Clearance CollisionSpace::clearance(const void* prepared, glm::vec2 point) const
{
  Clearance all;

  if (!prepared)
    return all;

  for (const std::shared_ptr<const ClearanceField>& field :
       *static_cast<const std::vector<std::shared_ptr<const ClearanceField>>*>(
           prepared))
    all = nearerOf(all, field->room(point));

  return all;
}

bool CollisionSpace::fits(const void* prepared, Pose2 pose) const
{
  const auto& p = *static_cast<const Prepared*>(prepared);
  return !query(p,
                pose,
                m_options.ignore,
                [&](std::size_t k, const Stance& at)
                {
                  return m_worlds[k]->overlaps(p.probe,
                                               at.position,
                                               at.rotation,
                                               m_options.layers,
                                               m_options.ignore);
                });
}

std::optional<Space::Hit> CollisionSpace::hit(const void* prepared,
                                              Pose2 pose) const
{
  return hitExcept(prepared, pose, {});
}

std::optional<Space::Hit>
CollisionSpace::hitExcept(const void* prepared,
                          Pose2 pose,
                          std::span<const uint64_t> ignore) const
{
  const std::span<const uint64_t> left = leftOut(ignore);
  const auto& p = *static_cast<const Prepared*>(prepared);
  std::optional<Hit> out;
  query(p,
        pose,
        left,
        [&](std::size_t k, const Stance& at)
        {
          if (const auto h = m_worlds[k]->overlap(
                  p.probe, at.position, at.rotation, m_options.layers, left))
            out = Hit{.id = h->id, .point = {h->point.x, h->point.y}};

          return out.has_value();
        });
  return out;
}

void CollisionSpace::overlaps(const void* prepared,
                              Pose2 pose,
                              std::span<const uint64_t> ignore,
                              std::vector<Overlap>& out) const
{
  const std::span<const uint64_t> left = leftOut(ignore);
  const auto& p = *static_cast<const Prepared*>(prepared);
  thread_local std::vector<CollisionWorld3D::Hit> hits;
  query(p,
        pose,
        left,
        [&](std::size_t k, const Stance& at)
        {
          m_worlds[k]->overlapAll(
              p.probe, at.position, at.rotation, m_options.layers, left, hits);

          // Jolt says which shapes overlap. How deep is the ground-plane
          // depth of the boxes in each shape's outline, as every Space
          // measures it; a shape Jolt finds only through the stance's tilt
          // overlaps by nothing on the ground.
          for (const CollisionWorld3D::Hit& h : hits)
          {
            const SolidOutline* outline = outlineOf(h.id, h.part);
            float depth = 0.0f;

            if (outline)
              for (const Box3& box : p.boxes)
                depth = std::max(
                    depth, depthIn(box, pose, *outline).value_or(0.0f));

            out.push_back({.depth = depth,
                           .id = h.id,
                           .part = h.part,
                           .point = {h.point.x, h.point.y}});
          }

          return false;
        });
}

std::shared_ptr<const void> CollisionSpace::prepare(std::span<const Box3> boxes,
                                                    float grow,
                                                    float extend,
                                                    float widen) const
{
  return m_fields->preparedOf(boxes,
                              grow,
                              extend,
                              widen,
                              [&]
                              { return prepared(boxes, grow, extend, widen); });
}

std::shared_ptr<const void>
CollisionSpace::prepareClearance(std::span<const Box3> boxes) const
{
  const HeightBand band = bandOf(boxes);
  auto each =
      std::make_shared<std::vector<std::shared_ptr<const ClearanceField>>>();
  each->reserve(m_worlds.size());

  for (const auto& w : m_worlds)
    each->push_back(m_fields->fieldOf(w, m_options, band));

  return each;
}

void CollisionSpace::raster(glm::vec2 origin,
                            float cell,
                            int width,
                            int height,
                            float inflate,
                            std::vector<uint8_t>& out) const
{
  rasterOf(footprints(),
           m_options.rasterLow,
           m_options.rasterHigh,
           origin,
           cell,
           width,
           height,
           inflate,
           out);
}

const std::vector<SolidOutline>& CollisionSpace::footprints() const
{
  std::call_once(
      m_footOnce,
      [this]
      {
        for (const auto& w : m_worlds)
        {
          std::vector<SolidOutline> each = nav::footprints(
              *w, m_options.layers, m_options.ignore, m_options.ground.get());
          m_foot.insert(m_foot.end(),
                        std::make_move_iterator(each.begin()),
                        std::make_move_iterator(each.end()));
        }

        m_footAt.reserve(m_foot.size());

        for (std::size_t i = 0; i < m_foot.size(); ++i)
          m_footAt.push_back({.id = m_foot[i].id,
                              .index = static_cast<uint32_t>(i),
                              .part = m_foot[i].part});

        std::ranges::sort(m_footAt,
                          {},
                          [](const FootAt& f)
                          { return std::pair(f.id, f.part); });
      });
  return m_foot;
}

const std::vector<std::shared_ptr<const ClearanceField>>&
CollisionSpace::clearances() const
{
  // Every query asks, so there's no lock once they're made.
  if (m_clearMade.load(std::memory_order_acquire))
    return m_clear;

  std::call_once(
      m_clearOnce,
      [this]
      {
        for (const auto& w : m_worlds)
          m_clear.push_back(m_fields->fieldOf(w, m_options, std::nullopt));

        m_clearMade.store(true, std::memory_order_release);
      });
  return m_clear;
}

bool CollisionSpace::clearBy(const ClearanceField& clear,
                             const Prepared& p,
                             Pose2 pose,
                             std::span<const float> leans)
{
  const glm::vec2 f = math::directionOf(pose.heading);
  const glm::vec2 l = math::leftOf(f);

  // The circumscribed disc first: in the open, one read settles it.
  if (!p.discs.empty())
  {
    const float lean = *std::max_element(leans.begin(), leans.end());
    const glm::vec2 at =
        pose.position + f * p.cover.centre.x + l * p.cover.centre.y;

    if (clear.clear(at, p.cover.radius + lean + HAIR))
      return true;
  }

  for (const Prepared::Disc& d : p.discs)
  {
    const glm::vec2 at = pose.position + f * d.centre.x + l * d.centre.y;

    if (!clear.clear(at, d.radius + leans[d.shape] + HAIR))
      return false;
  }

  return true;
}

void CollisionSpace::leansAt(const Prepared& p,
                             Pose2 pose,
                             std::vector<float>& out) const
{
  if (!m_options.ground)
  {
    out.assign(p.spread.size(), 0.0f);
    return;
  }

  leansBy(p, tiltIn(reliefAt(pose.position, p), p.span), out);
}

void CollisionSpace::leansBy(const Prepared& p,
                             Tilt tilt,
                             std::vector<float>& out)
{
  out.assign(p.spread.size(), 0.0f);
  const float pitch = std::abs(tilt.pitch);
  const float roll = std::abs(tilt.roll);

  if (pitch <= 0.0f && roll <= 0.0f)
    return;

  // The stance turns a point q of the body by roll about x, then pitch about
  // y: along the ground it moves by x (cos P - 1) + (y sin R + z cos R) sin P
  // along and by y (cos R - 1) - z sin R across. Each term is at most its
  // farthest point's, with the angles at their bounds.
  const float sinP = std::sin(pitch);
  const float cosP = std::cos(pitch);
  const float sinR = std::sin(roll);
  const float cosR = std::cos(roll);

  for (std::size_t i = 0; i < p.spread.size(); ++i)
  {
    const glm::vec3 q = p.spread[i];
    const float along = q.x * (1.0f - cosP) + (q.y * sinR + q.z) * sinP;
    const float across = q.y * (1.0f - cosR) + q.z * sinR;
    out[i] = std::sqrt(along * along + across * across);
  }
}

std::span<const uint64_t>
CollisionSpace::leftOut(std::span<const uint64_t> ignore) const
{
  if (ignore.empty())
    return m_options.ignore;

  thread_local std::vector<uint64_t> both;
  both.assign(m_options.ignore.begin(), m_options.ignore.end());
  both.insert(both.end(), ignore.begin(), ignore.end());
  return both;
}

const SolidOutline* CollisionSpace::outlineOf(uint64_t id, uint32_t part) const
{
  footprints();
  const auto it = std::ranges::lower_bound(m_footAt,
                                           std::pair(id, part),
                                           {},
                                           [](const FootAt& f)
                                           { return std::pair(f.id, f.part); });

  if (it == m_footAt.end() || it->id != id || it->part != part)
    return nullptr;

  return &m_foot[it->index];
}

std::shared_ptr<const void>
CollisionSpace::prepared(std::span<const Box3> boxes,
                         float grow,
                         float extend,
                         float widen)
{
  auto p = std::make_shared<Prepared>();
  std::vector<CollisionShape3D> shapes;
  p->boxes.reserve(boxes.size());
  p->spread.reserve(boxes.size());
  shapes.reserve(boxes.size());

  for (Box3 b : boxes)
  {
    b.back -= grow + extend;
    b.front += grow + extend;
    b.half += grow + widen;
    p->boxes.push_back(b);
    shapes.push_back(
        {.kind = CollisionShape3D::Kind::Box,
         .size = {b.front - b.back,
                  2.0f * b.half,
                  std::max(b.top - b.bottom, 0.01f)},
         .offset = {
             0.5f * (b.back + b.front), b.shift, 0.5f * (b.bottom + b.top)}});
  }

  // Each shape is covered by discs along its length, a long box by a few so
  // that one beside a fence isn't taken as near it for its whole length.
  // Each disc is round its stretch of the shape as it stands untilted: its
  // radius is the reach over the ground of that stretch's half and the other
  // two half axes, so every point of the stretch is within it.
  for (std::size_t i = 0; i < shapes.size(); ++i)
  {
    const CollisionShape3D& s = shapes[i];
    const glm::mat3 axes = glm::mat3_cast(s.rotation);
    const glm::vec3 half =
        glm::max(0.5f * s.size, glm::vec3(CollisionShape3D::MIN_HALF));
    const glm::vec2 along = glm::vec2(axes[0]) * half.x;
    const float side = half.y * glm::length(glm::vec2(axes[1])) +
                       half.z * glm::length(glm::vec2(axes[2]));
    const int n = std::clamp(
        static_cast<int>(std::ceil(half.x / std::max(half.y, 0.5f))), 1, 6);
    const float radius = glm::length(along) / static_cast<float>(n) + side;
    const glm::vec2 centre(s.offset);

    for (int k = 0; k < n; ++k)
    {
      // The middle of the k-th of n equal stretches along its length.
      const float t =
          (2.0f * static_cast<float>(k) + 1.0f) / static_cast<float>(n) - 1.0f;
      p->discs.push_back({.centre = centre + along * t,
                          .radius = radius,
                          .shape = static_cast<uint32_t>(i)});
    }

    // Its corners' farthest from the reference point along each axis: a
    // box's farthest point along an axis is a corner.
    const glm::vec3 reach = glm::abs(axes[0]) * half.x +
                            glm::abs(axes[1]) * half.y +
                            glm::abs(axes[2]) * half.z;
    p->spread.push_back(glm::abs(s.offset) + reach);
  }

  if (!p->discs.empty())
  {
    glm::vec2 lo = p->discs.front().centre;
    glm::vec2 hi = lo;

    for (const Prepared::Disc& d : p->discs)
    {
      lo = glm::min(lo, d.centre);
      hi = glm::max(hi, d.centre);
    }

    p->cover.centre = 0.5f * (lo + hi);

    for (const Prepared::Disc& d : p->discs)
      p->cover.radius = std::max(
          p->cover.radius, glm::length(d.centre - p->cover.centre) + d.radius);
  }

  p->probe = CollisionWorld3D::Probe(shapes);
  p->span = boundsOf(boxes);
  p->reach = stanceReach(p->span);
  p->reachBin =
      static_cast<std::size_t>(std::ceil(p->reach / RELIEF_REACH_STEP));
  return p;
}

template <typename Exact>
bool CollisionSpace::query(const Prepared& p,
                           Pose2 pose,
                           std::span<const uint64_t> left,
                           Exact&& exact) const
{
  // One query in 8 is timed and counted for 8: reading the clock twice a
  // query costs about as much as a broad-phase answer.
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.ms, stats.exact + stats.broad);
  const std::size_t broad = m_options.broadPhase ? clearances().size() : 0;
  thread_local std::vector<float> leans;
  thread_local std::vector<float> stoodLeans;
  std::optional<Stance> at;
  bool asked = false;

  if (broad > 0)
    leansAt(p, pose, leans);

  for (std::size_t k = 0; k < m_worlds.size(); ++k)
  {
    // The broad phase first by the most the ground can lean the probe, then,
    // once its stance is worked out, by how far that stance really leans it.
    bool clear = k < broad && clearBy(*m_clear[k], p, pose, leans);

    if (!clear && k < broad)
    {
      if (!at)
      {
        at = stanceOf(pose, p.span, m_options.ground.get());
        leansBy(p, {.pitch = at->pitch, .roll = at->roll}, stoodLeans);
      }

      clear = clearBy(*m_clear[k], p, pose, stoodLeans);
    }

    if (clear)
    {
      if (broadCheck())
      {
        const Stance stood = stanceOf(pose, p.span, m_options.ground.get());

        if (m_worlds[k]->overlaps(p.probe,
                                  stood.position,
                                  stood.rotation,
                                  m_options.layers,
                                  left))
          broadMissed(pose);
      }

      continue;
    }

    if (!at)
      at = stanceOf(pose, p.span, m_options.ground.get());

    asked = true;

    if (exact(k, *at))
    {
      ++stats.exact;
      return true;
    }
  }

  ++(asked ? stats.exact : stats.broad);
  return false;
}

GroundRelief CollisionSpace::reliefAt(glm::vec2 position,
                                      const Prepared& p) const
{
  const Ground& ground = *m_options.ground;
  const glm::vec2 cellAt = (position - m_reliefLo) / RELIEF_CELL;
  const glm::ivec2 cell(glm::floor(cellAt));
  const glm::ivec2 tile = cell / RELIEF_TILE;

  if (p.reachBin >= RELIEF_REACHES || cell.x < 0 || cell.y < 0 ||
      tile.x >= m_reliefTiles.x || tile.y >= m_reliefTiles.y)
    return ground.reliefIn({position - p.reach, position + p.reach});

  // The bin's lattice and the cell's tile, made by whichever read comes
  // first; another made at once is dropped.
  std::atomic<Reliefs*>& slot = m_reliefs[p.reachBin];
  Reliefs* reliefs = slot.load(std::memory_order_acquire);

  if (!reliefs)
  {
    auto* made =
        new Reliefs(static_cast<std::size_t>(m_reliefTiles.x) * m_reliefTiles.y,
                    RELIEF_REACH_STEP * static_cast<float>(p.reachBin));

    if (slot.compare_exchange_strong(reliefs, made, std::memory_order_acq_rel))
      reliefs = made;
    else
      delete made;
  }

  std::atomic<ReliefTile*>& tileSlot =
      reliefs
          ->tiles[static_cast<std::size_t>(tile.y) * m_reliefTiles.x + tile.x];
  ReliefTile* cells = tileSlot.load(std::memory_order_acquire);

  if (!cells)
  {
    auto* made = new ReliefTile;

    if (tileSlot.compare_exchange_strong(
            cells, made, std::memory_order_acq_rel))
      cells = made;
    else
      delete made;
  }

  const glm::ivec2 in = cell - tile * RELIEF_TILE;
  std::atomic<uint64_t>& word =
      cells->cells[static_cast<std::size_t>(in.y) * RELIEF_TILE + in.x];
  uint64_t packed = word.load(std::memory_order_relaxed);

  // Each cell's relief is over the cell grown by the bin's reach, which is
  // at least the probe's, so it bounds the ground every pose in the cell
  // stands on. Its range is never negative, so the sign bit marks it made.
  if (!(packed & RELIEF_MADE))
  {
    const glm::vec2 lo = m_reliefLo + glm::vec2(cell) * RELIEF_CELL;
    const GroundRelief r = ground.reliefIn(
        {lo - reliefs->reach, lo + RELIEF_CELL + reliefs->reach});
    const float range = r.high - r.low;
    const float known = std::isnan(range)
                            ? std::numeric_limits<float>::infinity()
                            : std::abs(range);
    packed = RELIEF_MADE |
             (static_cast<uint64_t>(std::bit_cast<uint32_t>(known)) << 32) |
             std::bit_cast<uint32_t>(r.slope);
    word.store(packed, std::memory_order_relaxed);
  }

  return {.high = std::bit_cast<float>(
              static_cast<uint32_t>((packed & ~RELIEF_MADE) >> 32)),
          .low = 0.0f,
          .slope = std::bit_cast<float>(static_cast<uint32_t>(packed))};
}

std::shared_ptr<const ClearanceField> CollisionSpace::Fields::fieldOf(
    const std::shared_ptr<const CollisionWorld3D>& world,
    const Options& options,
    std::optional<HeightBand> band)
{
  const std::lock_guard lock(m_mutex);
  std::erase_if(m_kept, [](const Kept& k) { return k.world.expired(); });
  const auto sameBand = [&](const std::optional<HeightBand>& other)
  {
    return band.has_value() == other.has_value() &&
           (!band ||
            (band->bottom == other->bottom && band->top == other->top));
  };

  // The broad phase's field doesn't depend on the ground.
  const uint64_t groundKey = band ? options.groundKey : 0;

  for (const Kept& k : m_kept)
    if (k.raw == world.get() && k.layers == options.layers &&
        k.ignore == options.ignore && k.options == options.clearance &&
        sameBand(k.band) && k.groundKey == groundKey)
      return k.clearance;

  std::vector<SolidOutline> foot;

  if (band)
  {
    foot = nav::footprints(
        *world, options.layers, options.ignore, options.ground.get());
    std::erase_if(foot, [&](const SolidOutline& f) { return !band->meets(f); });
  }
  else
    foot = nav::footprints(*world, options.layers, options.ignore);

  auto made = std::make_shared<const ClearanceField>(
      std::move(foot),
      band ? ClearanceField::Kind::Room : ClearanceField::Kind::Bound,
      options.clearance);
  m_kept.push_back({.band = band,
                    .clearance = made,
                    .groundKey = groundKey,
                    .ignore = options.ignore,
                    .layers = options.layers,
                    .options = options.clearance,
                    .raw = world.get(),
                    .world = world});
  return made;
}

std::shared_ptr<const void> CollisionSpace::Fields::preparedOf(
    std::span<const Box3> boxes,
    float grow,
    float extend,
    float widen,
    FunctionRef<std::shared_ptr<const void>()> make)
{
  // FNV-1a over the boxes' and sizes' bytes.
  uint64_t key = 1469598103934665603ull;
  const auto add = [&](const void* data, std::size_t bytes)
  {
    for (std::size_t i = 0; i < bytes; ++i)
    {
      key ^= static_cast<const unsigned char*>(data)[i];
      key *= 1099511628211ull;
    }
  };
  add(boxes.data(), boxes.size_bytes());
  add(&grow, sizeof grow);
  add(&extend, sizeof extend);
  add(&widen, sizeof widen);
  const auto same = [&](const KeptProbe& k)
  {
    return k.grow == grow && k.extend == extend && k.widen == widen &&
           std::ranges::equal(k.boxes, boxes);
  };

  {
    const std::lock_guard lock(m_mutex);
    const auto [first, last] = m_probes.equal_range(key);

    for (auto it = first; it != last; ++it)
      if (same(it->second))
        return it->second.probe;
  }

  std::shared_ptr<const void> made = make();
  const std::lock_guard lock(m_mutex);

  // Past the most kept, the oldest half are let go.
  if (m_probeOrder.size() >= PREPARED_MOST)
  {
    const std::size_t drop = m_probeOrder.size() / 2;

    for (std::size_t i = 0; i < drop; ++i)
      if (const auto it = m_probes.find(m_probeOrder[i]); it != m_probes.end())
        m_probes.erase(it);

    m_probeOrder.erase(
        m_probeOrder.begin(),
        m_probeOrder.begin() + static_cast<std::ptrdiff_t>(drop));
  }

  m_probes.emplace(key,
                   KeptProbe{.boxes = {boxes.begin(), boxes.end()},
                             .extend = extend,
                             .grow = grow,
                             .probe = made,
                             .widen = widen});
  m_probeOrder.push_back(key);
  return made;
}

CollisionSpace::Reliefs::Reliefs(std::size_t count, float reach)
    : count(count), reach(reach),
      tiles(std::make_unique<std::atomic<ReliefTile*>[]>(count))
{
}

CollisionSpace::Reliefs::~Reliefs()
{
  for (std::size_t i = 0; i < count; ++i)
    delete tiles[i].load(std::memory_order_acquire);
}

std::vector<SolidOutline> footprints(const CollisionWorld3D& world,
                                     uint32_t layers,
                                     std::span<const uint64_t> ignore,
                                     const Ground* ground)
{
  std::vector<SolidOutline> out;

  for (const CollisionWorld3D::Body& b : world.bodies())
  {
    if (!(layers & (1u << (b.layer & 31u))) ||
        std::find(ignore.begin(), ignore.end(), b.id) != ignore.end())
      continue;

    for (std::size_t i = 0; i < b.shapes.size(); ++i)
    {
      const CollisionShape3D& s = b.shapes[i];
      const glm::quat turn = b.rotation * s.rotation;
      const glm::vec3 centre = b.position + b.rotation * s.offset;
      SolidOutline f;
      f.centre = {centre.x, centre.y};
      f.id = b.id;
      f.part = static_cast<uint32_t>(i);
      float up = 0.0f;

      if (s.kind == CollisionShape3D::Kind::Box)
      {
        const glm::vec3 h = 0.5f * s.size;
        const glm::vec3 ax = turn * glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 ay = turn * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 az = turn * glm::vec3(0.0f, 0.0f, 1.0f);
        up = std::abs(ax.z) * h.x + std::abs(ay.z) * h.y + std::abs(az.z) * h.z;
        // Its yaw is its own x turned onto the ground. Standing upright its x
        // is flat; tipped right up, its y is.
        const glm::vec2 flat = glm::length(glm::vec2(ax)) > 1.0e-3f
                                   ? glm::vec2(ax)
                                   : glm::vec2(ay);
        f.yaw = std::atan2(flat.y, flat.x);
        // Its corners' reach along its yaw and across it, exact standing
        // upright and the upright box round it when tipped.
        const glm::vec2 u = math::directionOf(f.yaw);
        const glm::vec2 v = math::leftOf(u);
        const auto reach = [&](glm::vec2 d)
        {
          return std::abs(glm::dot(glm::vec2(ax), d)) * h.x +
                 std::abs(glm::dot(glm::vec2(ay), d)) * h.y +
                 std::abs(glm::dot(glm::vec2(az), d)) * h.z;
        };
        f.half = {reach(u), reach(v)};
      }
      else
      {
        f.circle = true;
        f.half = glm::vec2(s.size.x);
        up = s.kind == CollisionShape3D::Kind::Capsule ? 0.5f * s.size.y
                                                       : s.size.x;
        // A capsule lying over, its own Z axis turned off upright, has
        // its circle grown by its middle line's reach over the ground as it
        // lies.
        const glm::vec3 axis = turn * glm::vec3(0.0f, 0.0f, 1.0f);

        if (s.kind == CollisionShape3D::Kind::Capsule &&
            glm::length(glm::vec2(axis)) > 1.0e-4f)
        {
          const float half =
              std::max(0.5f * s.size.y - s.size.x, CollisionShape3D::MIN_HALF);
          f.half = glm::vec2(s.size.x + glm::length(glm::vec2(axis)) * half);
          up = s.size.x + std::abs(axis.z) * half;
        }
      }

      const float under = ground ? ground->heightAt(f.centre) : 0.0f;
      f.bottom = centre.z - up - under;
      f.top = centre.z + up - under;
      out.push_back(f);
    }
  }

  return out;
}

} // namespace sfs::nav
