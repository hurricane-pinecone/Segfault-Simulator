#include "engine/runtime/navigation/costmap.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{

/** How many entities' changes a snapshot keeps for changedSince(). */
constexpr std::size_t CHANGES_KEPT = 256;

/**
 * Tiles along a side of one block a rebuild works out its distances over at
 * once: the margin each block needs round it is paid once for this many.
 */
constexpr int BLOCK_TILES = 4;

/** An underside's byte for no overhead shape. */
constexpr uint8_t NO_UNDERSIDE = 255;

/** Metres an underside's byte steps by. */
constexpr float UNDERSIDE_STEP = 0.1f;

/**
 * A shape's footprint on the ground, its outline seen from above: a yawed
 * rectangle (an upright box), a convex polygon (a tipped box's corners'
 * hull), or a segment grown by a radius (a sphere's circle, a capsule's
 * outline).
 */
struct Foot
{
  /** What kind of outline it is. */
  enum class Kind : uint8_t
  {
    Rectangle,
    Polygon,
    Round,
  };

  /** A rectangle's direction along its first axis. */
  glm::vec2 axis{1.0f, 0.0f};
  /** A rectangle's middle; a round outline's segment's start. */
  glm::vec2 a{0.0f};
  /** A round outline's segment's end. */
  glm::vec2 b{0.0f};
  /** A polygon's corners, counter-clockwise. */
  std::array<glm::vec2, 8> corners{};
  /** How many corners a polygon has. */
  int count = 0;
  /** A rectangle's half sizes. */
  glm::vec2 half{0.0f};
  Kind kind = Kind::Round;
  /** A round outline's radius. */
  float radius = 0.0f;
};

/** A rectangle with nothing in it: its lo above its hi. */
const Rect NOTHING{{1.0f, 1.0f}, {-1.0f, -1.0f}};

/** One rebuild's scratch, kept by the thread for the next. */
struct Scratch
{
  std::vector<float> distances;
  std::vector<uint32_t> near;
  std::vector<uint8_t> overhead;
  std::vector<uint8_t> solid;
};

/**
 * The 2D cross product of two vectors.
 * @param u one
 * @param v the other
 * @return u.x v.y - u.y v.x
 */
float cross(glm::vec2 u, glm::vec2 v) { return u.x * v.y - u.y * v.x; }

/**
 * How far a point is from a segment.
 * @param p the point
 * @param a the segment's start
 * @param b its end
 * @return metres
 */
float segmentDistance(glm::vec2 p, glm::vec2 a, glm::vec2 b)
{
  const glm::vec2 ab = b - a;
  const float l2 = glm::dot(ab, ab);
  const float t =
      l2 > 0.0f ? std::clamp(glm::dot(p - a, ab) / l2, 0.0f, 1.0f) : 0.0f;
  return glm::length(p - (a + t * ab));
}

/**
 * A shape's footprint: what of the ground it stands over, seen from above.
 * @param s the shape
 * @return its outline
 */
Foot footOf(const Shape& s)
{
  Foot foot;
  const glm::mat3 axes = glm::mat3_cast(s.rotation);
  const glm::vec2 centre(s.centre);

  switch (s.kind)
  {
  case ShapeKind::Sphere:
    foot.a = centre;
    foot.b = centre;
    foot.radius = s.half.x;
    return foot;
  case ShapeKind::Capsule:
  {
    const glm::vec2 along = glm::vec2(axes[2]) * s.half.z;
    foot.a = centre - along;
    foot.b = centre + along;
    foot.radius = s.half.x;
    return foot;
  }
  case ShapeKind::Box:
    break;
  }

  // An upright box: a yawed rectangle, the usual case.
  if (std::abs(axes[2].z) > 0.99999f)
  {
    const glm::vec2 x(axes[0]);
    const float length = glm::length(x);
    foot.kind = Foot::Kind::Rectangle;
    foot.a = centre;
    foot.axis = length > 1e-6f ? x / length : glm::vec2(1.0f, 0.0f);
    foot.half = glm::vec2(s.half.x, s.half.y);
    return foot;
  }

  // A tipped box: the hull of its corners seen from above (Andrew's monotone
  // chain).
  std::array<glm::vec2, 8> points{};

  for (int i = 0; i < 8; ++i)
  {
    const glm::vec3 local((i & 1) ? s.half.x : -s.half.x,
                          (i & 2) ? s.half.y : -s.half.y,
                          (i & 4) ? s.half.z : -s.half.z);
    points[static_cast<std::size_t>(i)] = centre + glm::vec2(axes * local);
  }

  std::sort(points.begin(),
            points.end(),
            [](glm::vec2 u, glm::vec2 v)
            { return u.x < v.x || (u.x == v.x && u.y < v.y); });
  std::array<glm::vec2, 16> hull{};
  int k = 0;

  for (int i = 0; i < 8; ++i)
  {
    while (k >= 2 && cross(hull[static_cast<std::size_t>(k - 1)] -
                               hull[static_cast<std::size_t>(k - 2)],
                           points[static_cast<std::size_t>(i)] -
                               hull[static_cast<std::size_t>(k - 2)]) <= 0.0f)
      --k;

    hull[static_cast<std::size_t>(k++)] = points[static_cast<std::size_t>(i)];
  }

  for (int i = 6, lower = k + 1; i >= 0; --i)
  {
    while (k >= lower &&
           cross(hull[static_cast<std::size_t>(k - 1)] -
                     hull[static_cast<std::size_t>(k - 2)],
                 points[static_cast<std::size_t>(i)] -
                     hull[static_cast<std::size_t>(k - 2)]) <= 0.0f)
      --k;

    hull[static_cast<std::size_t>(k++)] = points[static_cast<std::size_t>(i)];
  }

  foot.kind = Foot::Kind::Polygon;
  foot.count = std::clamp(k - 1, 1, 8);

  for (int i = 0; i < foot.count; ++i)
    foot.corners[static_cast<std::size_t>(i)] =
        hull[static_cast<std::size_t>(i)];

  return foot;
}

/**
 * How far a point is from a footprint.
 * @param foot the footprint
 * @param p the point
 * @return metres; 0 on or in it
 */
float distanceTo(const Foot& foot, glm::vec2 p)
{
  switch (foot.kind)
  {
  case Foot::Kind::Rectangle:
  {
    const glm::vec2 d = p - foot.a;
    const glm::vec2 local(glm::dot(d, foot.axis), cross(foot.axis, d));
    return glm::length(glm::max(glm::abs(local) - foot.half, glm::vec2(0.0f)));
  }
  case Foot::Kind::Round:
    return std::max(segmentDistance(p, foot.a, foot.b) - foot.radius, 0.0f);
  case Foot::Kind::Polygon:
    break;
  }

  bool inside = foot.count >= 3;
  float best = std::numeric_limits<float>::infinity();

  for (int i = 0; i < foot.count; ++i)
  {
    const glm::vec2 a = foot.corners[static_cast<std::size_t>(i)];
    const glm::vec2 b =
        foot.corners[static_cast<std::size_t>((i + 1) % foot.count)];
    inside = inside && cross(b - a, p - a) >= 0.0f;
    best = std::min(best, segmentDistance(p, a, b));
  }

  return inside ? 0.0f : best;
}

/**
 * The box round a footprint.
 * @param foot the footprint
 * @return its bounds
 */
Rect boundsOf(const Foot& foot)
{
  switch (foot.kind)
  {
  case Foot::Kind::Rectangle:
  {
    const glm::vec2 left(-foot.axis.y, foot.axis.x);
    const glm::vec2 reach =
        glm::abs(foot.axis) * foot.half.x + glm::abs(left) * foot.half.y;
    return {foot.a - reach, foot.a + reach};
  }
  case Foot::Kind::Round:
    return {glm::min(foot.a, foot.b) - foot.radius,
            glm::max(foot.a, foot.b) + foot.radius};
  case Foot::Kind::Polygon:
    break;
  }

  Rect r{foot.corners[0], foot.corners[0]};

  for (int i = 1; i < foot.count; ++i)
  {
    r.lo = glm::min(r.lo, foot.corners[static_cast<std::size_t>(i)]);
    r.hi = glm::max(r.hi, foot.corners[static_cast<std::size_t>(i)]);
  }

  return r;
}

/**
 * How far a point is from a rectangle.
 * @param r the rectangle
 * @param p the point
 * @return metres; 0 in it
 */
float distanceTo(const Rect& r, glm::vec2 p)
{
  return glm::length(glm::max(glm::max(r.lo - p, p - r.hi), glm::vec2(0.0f)));
}

/**
 * Whether two rectangles meet.
 * @param a one
 * @param b the other
 * @return true when they overlap or touch
 */
bool meets(const Rect& a, const Rect& b)
{
  return a.lo.x <= b.hi.x && a.hi.x >= b.lo.x && a.lo.y <= b.hi.y &&
         a.hi.y >= b.lo.y;
}

/**
 * A rectangle grown all round.
 * @param r the rectangle
 * @param by metres
 * @return the grown rectangle
 */
Rect grown(const Rect& r, float by) { return {r.lo - by, r.hi + by}; }

/**
 * Two rectangles' bounds together.
 * @param a one; an empty one, lo above hi, for none
 * @param b the other
 * @return their bounds
 */
Rect joined(const Rect& a, const Rect& b)
{
  if (a.lo.x > a.hi.x)
    return b;

  return {glm::min(a.lo, b.lo), glm::max(a.hi, b.hi)};
}

/**
 * Whether two shapes are the same, field by field (their bytes have padding).
 * @param a one
 * @param b the other
 * @return true when every field is equal
 */
bool sameShape(const Shape& a, const Shape& b)
{
  return a.bottom == b.bottom && a.centre == b.centre && a.entity == b.entity &&
         a.half == b.half && a.kind == b.kind && a.part == b.part &&
         a.rotation == b.rotation && a.top == b.top;
}

/**
 * The order shapes are kept in: by entity, then part, then their fields, so
 * the same shapes in any order are kept the same.
 * @param a one
 * @param b the other
 * @return true when `a` comes first
 */
bool keptBefore(const Shape& a, const Shape& b)
{
  if (a.entity != b.entity)
    return a.entity < b.entity;

  if (a.part != b.part)
    return a.part < b.part;

  const std::array<float, 14> x{a.bottom,
                                a.centre.x,
                                a.centre.y,
                                a.centre.z,
                                a.half.x,
                                a.half.y,
                                a.half.z,
                                static_cast<float>(a.kind),
                                a.rotation.w,
                                a.rotation.x,
                                a.rotation.y,
                                a.rotation.z,
                                a.top,
                                0.0f};
  const std::array<float, 14> y{b.bottom,
                                b.centre.x,
                                b.centre.y,
                                b.centre.z,
                                b.half.x,
                                b.half.y,
                                b.half.z,
                                static_cast<float>(b.kind),
                                b.rotation.w,
                                b.rotation.x,
                                b.rotation.y,
                                b.rotation.z,
                                b.top,
                                0.0f};
  return x < y;
}

/**
 * Whether every number of a shape is finite, so it can be rastered.
 * @param s the shape
 * @return true when it is
 */
bool finite(const Shape& s)
{
  const std::array<float, 12> each{s.bottom,
                                   s.centre.x,
                                   s.centre.y,
                                   s.centre.z,
                                   s.half.x,
                                   s.half.y,
                                   s.half.z,
                                   s.rotation.w,
                                   s.rotation.x,
                                   s.rotation.y,
                                   s.rotation.z,
                                   s.top};
  return std::all_of(
      each.begin(), each.end(), [](float v) { return std::isfinite(v); });
}

/**
 * This thread's rebuild scratch.
 * @return it
 */
Scratch& scratch()
{
  thread_local Scratch kept;
  return kept;
}

} // namespace

CheckStats CheckStats::since(const CheckStats& before) const
{
  return {.broad = broad - before.broad,
          .costMs = costMs - before.costMs,
          .costs = costs - before.costs,
          .exact = exact - before.exact,
          .ms = ms - before.ms};
}

Overlay::Overlay(std::vector<Shape> shapes) : m_shapes(std::move(shapes))
{
  m_reach.reserve(m_shapes.size());
  Rect all = NOTHING;

  for (const Shape& s : m_shapes)
  {
    m_reach.push_back(boundsOf(footOf(s)));
    all = joined(all, m_reach.back());
  }

  if (m_shapes.size() < BUCKETS_FROM)
    return;

  m_bucketsAt = all.lo;
  m_bucketsW = std::max(
      1, static_cast<int>(std::ceil((all.hi.x - all.lo.x) / BUCKET)) + 1);
  m_bucketsH = std::max(
      1, static_cast<int>(std::ceil((all.hi.y - all.lo.y) / BUCKET)) + 1);
  const std::size_t buckets = static_cast<std::size_t>(m_bucketsW) *
                              static_cast<std::size_t>(m_bucketsH);
  m_starts.assign(buckets + 1, 0);

  const auto forBuckets = [&](const Rect& r, auto&& f)
  {
    const int x0 = std::clamp(
        static_cast<int>(std::floor((r.lo.x - m_bucketsAt.x) / BUCKET)),
        0,
        m_bucketsW - 1);
    const int y0 = std::clamp(
        static_cast<int>(std::floor((r.lo.y - m_bucketsAt.y) / BUCKET)),
        0,
        m_bucketsH - 1);
    const int x1 = std::clamp(
        static_cast<int>(std::floor((r.hi.x - m_bucketsAt.x) / BUCKET)),
        0,
        m_bucketsW - 1);
    const int y1 = std::clamp(
        static_cast<int>(std::floor((r.hi.y - m_bucketsAt.y) / BUCKET)),
        0,
        m_bucketsH - 1);

    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x)
        f(static_cast<std::size_t>(y) * static_cast<std::size_t>(m_bucketsW) +
          static_cast<std::size_t>(x));
  };

  for (const Rect& r : m_reach)
    forBuckets(r, [&](std::size_t b) { ++m_starts[b + 1]; });

  for (std::size_t b = 0; b < buckets; ++b)
    m_starts[b + 1] += m_starts[b];

  m_bucketShapes.resize(m_starts.back());
  std::vector<uint32_t> at(m_starts.begin(), m_starts.end() - 1);

  for (std::size_t i = 0; i < m_reach.size(); ++i)
    forBuckets(m_reach[i],
               [&](std::size_t b)
               { m_bucketShapes[at[b]++] = static_cast<uint32_t>(i); });
}

float Overlay::distance(glm::vec2 point, float most) const
{
  float best = most;
  const Rect around{point - most, point + most};

  forShapesIn(around,
              [&](uint32_t i, const Shape& s)
              {
                if (distanceTo(m_reach[i], point) >= best)
                  return;

                best = std::min(best, distanceTo(footOf(s), point));
              });

  return best;
}

std::shared_ptr<const CostmapSnapshot>
Costmap::build(std::vector<Shape> shapes,
               std::shared_ptr<const Ground> ground,
               const CostmapSettings& settings)
{
  // Grouped by entity, as changes to an empty costmap.
  std::sort(shapes.begin(), shapes.end(), keptBefore);
  std::vector<ObstacleChange> changes;

  for (Shape& s : shapes)
  {
    if (changes.empty() || changes.back().entity != s.entity)
      changes.push_back({.entity = s.entity});

    changes.back().shapes.push_back(s);
  }

  auto empty = std::make_shared<CostmapSnapshot>();
  empty->m_settings = settings;
  empty->m_bounds = NOTHING;
  return update(empty, changes, std::move(ground));
}

std::shared_ptr<const CostmapSnapshot>
Costmap::update(const std::shared_ptr<const CostmapSnapshot>& previous,
                std::span<const ObstacleChange> changes,
                std::shared_ptr<const Ground> ground)
{
  auto next = std::make_shared<CostmapSnapshot>();
  CostmapSettings settings =
      previous ? previous->m_settings : CostmapSettings{};

  if (!(settings.cell > 0.0f) || settings.tileCells < 8)
  {
    LOG_WARN("Costmap: a cell must be above 0 m and a tile at least 8 cells; "
             "the defaults are used");
    settings = {};
  }

  const int n = settings.tileCells;
  const float cell = settings.cell;
  const float tileSize = static_cast<float>(n) * cell;
  const float halfDiagonal = 0.5f * std::sqrt(2.0f) * cell;
  next->m_settings = settings;
  next->m_ground = std::move(ground);
  next->m_revision = previous ? previous->m_revision + 1 : 1;
  next->m_slack = std::sqrt(2.0f) * cell;
  next->m_tileSize = tileSize;

  // Each changed entity once, its last listing: the same changes in any
  // order give the same costmap.
  std::vector<const ObstacleChange*> changed;
  changed.reserve(changes.size());

  for (const ObstacleChange& c : changes)
    changed.push_back(&c);

  std::stable_sort(changed.begin(),
                   changed.end(),
                   [](const ObstacleChange* a, const ObstacleChange* b)
                   { return a->entity < b->entity; });

  for (std::size_t i = 0; i + 1 < changed.size();)
  {
    if (changed[i]->entity == changed[i + 1]->entity)
      changed.erase(changed.begin() + static_cast<std::ptrdiff_t>(i));
    else
      ++i;
  }

  const auto changeIndex = [&](uint64_t entity)
  {
    return static_cast<std::size_t>(
        std::lower_bound(changed.begin(),
                         changed.end(),
                         entity,
                         [](const ObstacleChange* c, uint64_t e)
                         { return c->entity < e; }) -
        changed.begin());
  };

  const auto isChanged = [&](uint64_t entity)
  {
    const std::size_t k = changeIndex(entity);
    return k < changed.size() && changed[k]->entity == entity;
  };

  // The shapes now, with their footprints' bounds: the earlier ones of
  // every entity that didn't change, already in order, merged with the
  // changed ones' new ones. Each changed entity's area is where its old
  // footprints and its new ones are.
  const uint32_t had = previous ? previous->m_shapeCount : 0;
  const uint32_t size = CostmapSnapshot::ShapeChunk::SIZE;
  std::vector<Shape> kept;
  std::vector<Rect> keptBounds;
  std::vector<std::pair<Shape, Rect>> added;
  std::vector<Rect> areaOf(changed.size(), NOTHING);
  kept.reserve(had);
  keptBounds.reserve(had);

  for (uint32_t i = 0; i < had; ++i)
  {
    const Shape& shape = previous->shape(i);
    const Rect& was = previous->m_shapeChunks[i / size]->bounds[i % size];

    if (!isChanged(shape.entity))
    {
      kept.push_back(shape);
      keptBounds.push_back(was);
      continue;
    }

    Rect& area = areaOf[changeIndex(shape.entity)];
    area = joined(area, was);
  }

  for (std::size_t k = 0; k < changed.size(); ++k)
  {
    for (const Shape& shape : changed[k]->shapes)
    {
      if (!finite(shape))
      {
        LOG_WARN("Costmap: a shape of entity " + std::to_string(shape.entity) +
                 " has a number that isn't finite; left out");
        continue;
      }

      added.emplace_back(shape, boundsOf(footOf(shape)));
      areaOf[k] = joined(areaOf[k], added.back().second);
    }
  }

  std::sort(added.begin(),
            added.end(),
            [](const std::pair<Shape, Rect>& a, const std::pair<Shape, Rect>& b)
            { return keptBefore(a.first, b.first); });
  std::vector<Shape> shapes;
  std::vector<Rect> bounds;
  shapes.reserve(kept.size() + added.size());
  bounds.reserve(kept.size() + added.size());

  for (std::size_t i = 0, j = 0; i < kept.size() || j < added.size();)
  {
    if (j == added.size() ||
        (i < kept.size() && !keptBefore(added[j].first, kept[i])))
    {
      shapes.push_back(kept[i]);
      bounds.push_back(keptBounds[i++]);
      continue;
    }

    shapes.push_back(added[j].first);
    bounds.push_back(added[j++].second);
  }

  Rect all = NOTHING;

  for (const Rect& b : bounds)
    all = joined(all, b);

  std::vector<Rect> dirty;
  std::vector<std::pair<uint64_t, Rect>> moved;

  for (std::size_t k = 0; k < changed.size(); ++k)
  {
    if (areaOf[k].lo.x > areaOf[k].hi.x)
      continue;

    dirty.push_back(grown(areaOf[k], DISTANCE_MOST + cell));
    moved.emplace_back(next->m_revision, areaOf[k]);
  }

  // The shapes in chunks, each shared with the previous costmap's where it's
  // the same.
  const uint32_t count = static_cast<uint32_t>(shapes.size());
  next->m_shapeCount = count;
  next->m_bounds = all;

  for (uint32_t first = 0; first < count; first += size)
  {
    const uint32_t last = std::min(first + size, count);
    const std::size_t c = first / size;

    if (previous && c < previous->m_shapeChunks.size())
    {
      const CostmapSnapshot::ShapeChunk& old = *previous->m_shapeChunks[c];

      if (old.shapes.size() == last - first &&
          std::equal(old.shapes.begin(),
                     old.shapes.end(),
                     shapes.begin() + first,
                     [](const Shape& a, const Shape& b)
                     { return sameShape(a, b); }))
      {
        next->m_shapeChunks.push_back(previous->m_shapeChunks[c]);
        continue;
      }
    }

    auto chunk = std::make_shared<CostmapSnapshot::ShapeChunk>();
    chunk->shapes.assign(shapes.begin() + first, shapes.begin() + last);
    chunk->bounds.assign(bounds.begin() + first, bounds.begin() + last);
    next->m_shapeChunks.push_back(std::move(chunk));
  }

  // The changes the last few revisions made, for changedSince().
  next->m_changesFrom = previous ? previous->m_changesFrom : next->m_revision;

  if (previous)
    next->m_changes = previous->m_changes;

  next->m_changes.insert(next->m_changes.end(), moved.begin(), moved.end());

  if (next->m_changes.size() > CHANGES_KEPT)
  {
    const std::size_t drop = next->m_changes.size() - CHANGES_KEPT;
    next->m_changesFrom =
        std::max(next->m_changesFrom, next->m_changes[drop - 1].first + 1);
    next->m_changes.erase(
        next->m_changes.begin(),
        next->m_changes.begin() + static_cast<std::ptrdiff_t>(drop));
  }

  if (count == 0)
    return next;

  // The tile grid: every tile within DISTANCE_MOST of a shape, aligned to
  // whole tiles from the world's origin, so a tile keeps its place from one
  // costmap to the next.
  const Rect reach = grown(all, DISTANCE_MOST + cell);
  const glm::ivec2 first(static_cast<int>(std::floor(reach.lo.x / tileSize)),
                         static_cast<int>(std::floor(reach.lo.y / tileSize)));
  const glm::ivec2 last(static_cast<int>(std::floor(reach.hi.x / tileSize)),
                        static_cast<int>(std::floor(reach.hi.y / tileSize)));
  const int w = last.x - first.x + 1;
  const int h = last.y - first.y + 1;
  next->m_tileFirst = first;
  next->m_tilesW = w;
  next->m_tilesH = h;
  const std::size_t tiles =
      static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  next->m_tiles.assign(tiles, nullptr);

  const auto tileRange = [&](const Rect& r, glm::ivec2& lo, glm::ivec2& hi)
  {
    lo = glm::clamp(
        glm::ivec2(static_cast<int>(std::floor(r.lo.x / tileSize)) - first.x,
                   static_cast<int>(std::floor(r.lo.y / tileSize)) - first.y),
        glm::ivec2(0),
        glm::ivec2(w - 1, h - 1));
    hi = glm::clamp(
        glm::ivec2(static_cast<int>(std::floor(r.hi.x / tileSize)) - first.x,
                   static_cast<int>(std::floor(r.hi.y / tileSize)) - first.y),
        glm::ivec2(0),
        glm::ivec2(w - 1, h - 1));
    return r.hi.x >= static_cast<float>(first.x) * tileSize &&
           r.hi.y >= static_cast<float>(first.y) * tileSize &&
           r.lo.x < static_cast<float>(last.x + 1) * tileSize &&
           r.lo.y < static_cast<float>(last.y + 1) * tileSize;
  };

  // Which tiles are built again: those a change reaches, and on a first
  // build every one; every other keeps the previous costmap's tile.
  std::vector<uint8_t> rebuild(tiles, 0);
  const bool full = !previous || previous->m_shapeCount == 0 ||
                    previous->m_settings != settings;

  if (full)
  {
    for (const Rect& b : bounds)
    {
      glm::ivec2 lo;
      glm::ivec2 hi;

      if (!tileRange(grown(b, DISTANCE_MOST + cell), lo, hi))
        continue;

      for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
          rebuild[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                  static_cast<std::size_t>(x)] = 1;
    }
  }
  else
  {
    for (int y = 0; y < h; ++y)
    {
      for (int x = 0; x < w; ++x)
      {
        const glm::ivec2 at = glm::ivec2(x, y) + first - previous->m_tileFirst;

        if (at.x < 0 || at.y < 0 || at.x >= previous->m_tilesW ||
            at.y >= previous->m_tilesH)
          continue;

        next->m_tiles[static_cast<std::size_t>(y) *
                          static_cast<std::size_t>(w) +
                      static_cast<std::size_t>(x)] =
            previous->m_tiles[static_cast<std::size_t>(at.y) *
                                  static_cast<std::size_t>(previous->m_tilesW) +
                              static_cast<std::size_t>(at.x)];
      }
    }

    for (const Rect& d : dirty)
    {
      glm::ivec2 lo;
      glm::ivec2 hi;

      if (!tileRange(d, lo, hi))
        continue;

      for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
          rebuild[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                  static_cast<std::size_t>(x)] = 1;
    }
  }

  // Each tile's shapes, CSR: those whose footprints meet it, in order.
  next->m_starts.assign(tiles + 1, 0);

  for (const Rect& b : bounds)
  {
    glm::ivec2 lo;
    glm::ivec2 hi;
    tileRange(b, lo, hi);

    for (int y = lo.y; y <= hi.y; ++y)
      for (int x = lo.x; x <= hi.x; ++x)
        ++next->m_starts[static_cast<std::size_t>(y) *
                             static_cast<std::size_t>(w) +
                         static_cast<std::size_t>(x) + 1];
  }

  for (std::size_t t = 0; t < tiles; ++t)
    next->m_starts[t + 1] += next->m_starts[t];

  next->m_tileShapes.resize(next->m_starts.back());
  {
    std::vector<uint32_t> at(next->m_starts.begin(), next->m_starts.end() - 1);

    for (uint32_t i = 0; i < count; ++i)
    {
      glm::ivec2 lo;
      glm::ivec2 hi;
      tileRange(bounds[i], lo, hi);

      for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
          next->m_tileShapes[at[static_cast<std::size_t>(y) *
                                    static_cast<std::size_t>(w) +
                                static_cast<std::size_t>(x)]++] = i;
    }
  }

  // The lowest underside of the overhead shapes that can reach a tile: a
  // rig no taller passes under all of them.
  const auto lowestUnderside = [&](glm::ivec2 tile)
  {
    const glm::vec2 at(static_cast<float>(tile.x + first.x) * tileSize,
                       static_cast<float>(tile.y + first.y) * tileSize);
    const Rect area = grown(Rect{at, at + tileSize}, DISTANCE_MOST + cell);
    uint8_t lowest = NO_UNDERSIDE;
    glm::ivec2 from;
    glm::ivec2 to;

    if (!tileRange(area, from, to))
      return lowest;

    for (int y = from.y; y <= to.y; ++y)
    {
      for (int x = from.x; x <= to.x; ++x)
      {
        const std::size_t t =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
            static_cast<std::size_t>(x);

        for (uint32_t k = next->m_starts[t]; k < next->m_starts[t + 1]; ++k)
        {
          const uint32_t i = next->m_tileShapes[k];

          if (shapes[i].bottom < settings.overheadAbove ||
              !meets(bounds[i], area))
            continue;

          const float steps = std::floor(shapes[i].bottom / UNDERSIDE_STEP);
          lowest = std::min(lowest,
                            static_cast<uint8_t>(
                                std::clamp(steps, 0.0f, NO_UNDERSIDE - 1.0f)));
        }
      }
    }

    return lowest;
  };

  // The tiles built again, a block of tiles at a time. Over the part of the
  // block a change reaches (all of it on a first build), and a margin of
  // DISTANCE_MOST round that, the shapes near are rastered and the distance
  // field worked out once (distanceField()); each tile to build is the
  // previous one with that part written over.
  Scratch& s = scratch();
  thread_local std::vector<std::shared_ptr<CostmapSnapshot::Tile>> built;
  const int margin = static_cast<int>(std::ceil(DISTANCE_MOST / cell)) + 2;
  const std::size_t tileArea =
      static_cast<std::size_t>(n) * static_cast<std::size_t>(n);

  if (full)
    dirty.assign(1, reach);

  for (int by = 0; by < h; by += BLOCK_TILES)
  {
    for (int bx = 0; bx < w; bx += BLOCK_TILES)
    {
      glm::ivec2 lo(w, h);
      glm::ivec2 hi(-1, -1);

      for (int y = by; y < std::min(by + BLOCK_TILES, h); ++y)
      {
        for (int x = bx; x < std::min(bx + BLOCK_TILES, w); ++x)
        {
          if (!rebuild[static_cast<std::size_t>(y) *
                           static_cast<std::size_t>(w) +
                       static_cast<std::size_t>(x)])
            continue;

          lo = glm::min(lo, glm::ivec2(x, y));
          hi = glm::max(hi, glm::ivec2(x, y));
        }
      }

      if (hi.x < 0)
        continue;

      // The cells to work out, counted from the block's lowest corner: the
      // changes' areas over it.
      const glm::vec2 corner(static_cast<float>(lo.x + first.x) * tileSize,
                             static_cast<float>(lo.y + first.y) * tileSize);
      const glm::ivec2 boxCells = (hi - lo + 1) * n;
      glm::ivec2 workLo = boxCells;
      glm::ivec2 workHi(-1, -1);

      for (const Rect& d : dirty)
      {
        const glm::ivec2 dlo(
            static_cast<int>(std::floor((d.lo.x - corner.x) / cell)),
            static_cast<int>(std::floor((d.lo.y - corner.y) / cell)));
        const glm::ivec2 dhi(
            static_cast<int>(std::floor((d.hi.x - corner.x) / cell)),
            static_cast<int>(std::floor((d.hi.y - corner.y) / cell)));

        if (dhi.x < 0 || dhi.y < 0 || dlo.x >= boxCells.x ||
            dlo.y >= boxCells.y)
          continue;

        workLo = glm::min(workLo, glm::max(dlo, glm::ivec2(0)));
        workHi = glm::max(workHi, glm::min(dhi, boxCells - 1));
      }

      if (workHi.x < 0)
        continue;

      // The raster: the work and the margin round it.
      const glm::ivec2 rasterLo = workLo - margin;
      const int rw = workHi.x - workLo.x + 1 + 2 * margin;
      const int rh = workHi.y - workLo.y + 1 + 2 * margin;
      const glm::ivec2 cellLo = (lo + first) * n + rasterLo;
      const glm::vec2 origin = glm::vec2(cellLo) * cell;
      const Rect region{
          origin,
          origin +
              glm::vec2(static_cast<float>(rw), static_cast<float>(rh)) * cell};
      const Rect reached = grown(region, halfDiagonal);

      // The shapes that can reach into it, each once, in order.
      s.near.clear();
      glm::ivec2 tlo;
      glm::ivec2 thi;

      if (tileRange(reached, tlo, thi))
      {
        for (int y = tlo.y; y <= thi.y; ++y)
        {
          for (int x = tlo.x; x <= thi.x; ++x)
          {
            const std::size_t t =
                static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                static_cast<std::size_t>(x);

            for (uint32_t k = next->m_starts[t]; k < next->m_starts[t + 1]; ++k)
              if (meets(bounds[next->m_tileShapes[k]], reached))
                s.near.push_back(next->m_tileShapes[k]);
          }
        }
      }

      std::sort(s.near.begin(), s.near.end());
      s.near.erase(std::unique(s.near.begin(), s.near.end()), s.near.end());

      // A cell is solid where its middle is within half a cell's diagonal of
      // a footprint, so a shape thinner than a cell still marks one and the
      // stored distance less the slack bounds the true one from below.
      const std::size_t cells =
          static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh);
      bool anyOverhead = false;

      for (const uint32_t i : s.near)
        anyOverhead = anyOverhead || shapes[i].bottom >= settings.overheadAbove;

      s.solid.assign(cells, 0);

      if (anyOverhead)
        s.overhead.assign(cells, 0);

      for (const uint32_t i : s.near)
      {
        const Foot foot = footOf(shapes[i]);
        std::vector<uint8_t>& layer =
            shapes[i].bottom >= settings.overheadAbove ? s.overhead : s.solid;
        const Rect b = grown(bounds[i], halfDiagonal);
        const int x0 = std::max(
            static_cast<int>(std::floor((b.lo.x - origin.x) / cell)), 0);
        const int y0 = std::max(
            static_cast<int>(std::floor((b.lo.y - origin.y) / cell)), 0);
        const int x1 = std::min(
            static_cast<int>(std::floor((b.hi.x - origin.x) / cell)), rw - 1);
        const int y1 = std::min(
            static_cast<int>(std::floor((b.hi.y - origin.y) / cell)), rh - 1);

        for (int y = y0; y <= y1; ++y)
        {
          for (int x = x0; x <= x1; ++x)
          {
            // From the cell's whole index in the world, so a cell's middle
            // is the same bits whichever raster it's worked out in.
            const glm::vec2 middle =
                (glm::vec2(static_cast<float>(cellLo.x + x),
                           static_cast<float>(cellLo.y + y)) +
                 0.5f) *
                cell;

            if (distanceTo(foot, middle) <= halfDiagonal)
              layer[static_cast<std::size_t>(y) * static_cast<std::size_t>(rw) +
                    static_cast<std::size_t>(x)] = 1;
          }
        }
      }

      // Each tile to build: the previous one's cells, the work's written
      // over from a field (none for far everywhere), and a layer left empty
      // when nothing in it is near.
      const auto writeLayer = [&](const std::vector<float>* field,
                                  std::vector<uint8_t>& out,
                                  glm::ivec2 tile)
      {
        const glm::ivec2 tileLo = (tile - lo) * n;
        const glm::ivec2 from = glm::max(workLo, tileLo);
        const glm::ivec2 to = glm::min(workHi, tileLo + n - 1);

        if (out.empty() && !field)
          return;

        if (out.empty())
          out.assign(tileArea, CostmapSnapshot::Tile::FAR);

        for (int y = from.y; y <= to.y; ++y)
        {
          for (int x = from.x; x <= to.x; ++x)
          {
            uint8_t v = CostmapSnapshot::Tile::FAR;

            if (field)
            {
              const float d =
                  (*field)[static_cast<std::size_t>(y - rasterLo.y) *
                               static_cast<std::size_t>(rw) +
                           static_cast<std::size_t>(x - rasterLo.x)];
              const float steps = std::min(std::floor(d / DISTANCE_STEP),
                                           CostmapSnapshot::Tile::FAR - 1.0f);
              v = d >= DISTANCE_MOST ? CostmapSnapshot::Tile::FAR
                                     : static_cast<uint8_t>(steps);
            }

            out[static_cast<std::size_t>(y - tileLo.y) *
                    static_cast<std::size_t>(n) +
                static_cast<std::size_t>(x - tileLo.x)] = v;
          }
        }

        if (std::all_of(out.begin(),
                        out.end(),
                        [](uint8_t b)
                        { return b == CostmapSnapshot::Tile::FAR; }))
          out.clear();
      };

      built.clear();

      for (int y = lo.y; y <= hi.y; ++y)
      {
        for (int x = lo.x; x <= hi.x; ++x)
        {
          const std::size_t t =
              static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
              static_cast<std::size_t>(x);

          if (!rebuild[t])
          {
            built.push_back(nullptr);
            continue;
          }

          built.push_back(
              next->m_tiles[t]
                  ? std::make_shared<CostmapSnapshot::Tile>(*next->m_tiles[t])
                  : std::make_shared<CostmapSnapshot::Tile>());
        }
      }

      const int bw = hi.x - lo.x + 1;
      distanceField(s.solid, rw, rh, cell, s.distances);

      for (int y = lo.y; y <= hi.y; ++y)
        for (int x = lo.x; x <= hi.x; ++x)
          if (const auto& tile =
                  built[static_cast<std::size_t>((y - lo.y) * bw + (x - lo.x))])
            writeLayer(&s.distances, tile->ground, {x, y});

      if (anyOverhead)
        distanceField(s.overhead, rw, rh, cell, s.distances);

      for (int y = lo.y; y <= hi.y; ++y)
      {
        for (int x = lo.x; x <= hi.x; ++x)
        {
          const std::size_t t =
              static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
              static_cast<std::size_t>(x);
          std::shared_ptr<CostmapSnapshot::Tile>& tile =
              built[static_cast<std::size_t>((y - lo.y) * bw + (x - lo.x))];

          // A tile in the block's box that isn't to be built keeps what it
          // has.
          if (!tile)
            continue;

          writeLayer(
              anyOverhead ? &s.distances : nullptr, tile->overhead, {x, y});
          tile->lowest =
              tile->overhead.empty() ? NO_UNDERSIDE : lowestUnderside({x, y});

          // One with nothing near is left out, far everywhere.
          if (tile->ground.empty() && tile->overhead.empty())
          {
            next->m_tiles[t] = nullptr;
            continue;
          }

          next->m_tiles[t] = std::move(tile);
        }
      }
    }
  }

  return next;
}

bool CostmapSnapshot::changedSince(uint64_t revision, const Rect& area) const
{
  if (revision >= m_revision)
    return false;

  if (revision + 1 < m_changesFrom)
    return true;

  return std::any_of(m_changes.begin(),
                     m_changes.end(),
                     [&](const std::pair<uint64_t, Rect>& c)
                     { return c.first > revision && meets(c.second, area); });
}

void CostmapSnapshot::shapesIn(const Rect& area, std::vector<Shape>& out) const
{
  forShapesIn(area, [&](uint32_t, const Shape& s) { out.push_back(s); });
}

bool CostmapSnapshot::sharesTile(const CostmapSnapshot& other,
                                 glm::vec2 point) const
{
  int cell = 0;
  const Tile* mine = tileAt(point, cell);
  return mine && mine == other.tileAt(point, cell);
}

CheckStats& checkStats()
{
  thread_local CheckStats stats;
  return stats;
}

HeightBand bandOf(std::span<const Box3> boxes)
{
  if (boxes.empty())
    return {};

  HeightBand band{.bottom = boxes.front().bottom, .top = boxes.front().top};

  for (const Box3& b : boxes)
  {
    band.bottom = std::min(band.bottom, b.bottom);
    band.top = std::max(band.top, b.top);
  }

  return band;
}

} // namespace sfs::nav
