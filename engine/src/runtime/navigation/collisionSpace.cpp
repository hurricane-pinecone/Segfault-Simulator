#include "engine/runtime/navigation/collisionSpace.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/clearanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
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
// What prepare() hands back: the boxes as grown, whose outlines overlaps()
// measures depths by, the probe, its shapes, which the broad phase puts its
// circles round, and the span it stands on.
struct Prepared
{
  std::vector<Box3> boxes;
  CollisionWorld3D::Probe probe;
  std::vector<CollisionShape3D> shapes;
  Span span;
};

// A hair more than the broad phase needs clear: Jolt's least half size of a
// shape, CollisionShape3D::MIN_HALF, and rounding.
constexpr float HAIR = 0.02f;

// A world's clearance field: the broad phase's of every collider with no
// band, or the room's of those in `band`, their heights over the space's
// ground. It is kept while the world lives, by its layers, ignored ids and
// band, and a room's by its ground's key too, so a static world's is made once
// however many spaces are made over it, one per change of what stands parked,
// and made again over a new ground.
std::shared_ptr<const ClearanceField>
clearanceOf(const std::shared_ptr<const CollisionWorld3D>& world,
            const CollisionSpace::Options& options,
            std::optional<HeightBand> band)
{
  struct Kept
  {
    std::optional<HeightBand> band;
    std::shared_ptr<const ClearanceField> clearance;
    uint64_t groundKey = 0;
    std::vector<uint64_t> ignore;
    uint32_t layers = 0;
    const CollisionWorld3D* raw = nullptr;
    std::weak_ptr<const CollisionWorld3D> world;
  };
  static std::mutex mutex;
  static std::vector<Kept> kept;
  const std::lock_guard lock(mutex);
  std::erase_if(kept, [](const Kept& k) { return k.world.expired(); });
  const auto sameBand = [&](const std::optional<HeightBand>& other)
  {
    return band.has_value() == other.has_value() &&
           (!band ||
            (band->bottom == other->bottom && band->top == other->top));
  };

  // The broad phase's field doesn't depend on the ground.
  const uint64_t groundKey = band ? options.groundKey : 0;

  for (const Kept& k : kept)
    if (k.raw == world.get() && k.layers == options.layers &&
        k.ignore == options.ignore && sameBand(k.band) &&
        k.groundKey == groundKey)
      return k.clearance;

  std::vector<SolidOutline> foot;

  if (band)
  {
    foot =
        nav::footprints(*world, options.layers, options.ignore, options.ground);
    std::erase_if(foot, [&](const SolidOutline& f) { return !band->meets(f); });
  }
  else
    foot = nav::footprints(*world, options.layers, options.ignore);

  auto made = std::make_shared<const ClearanceField>(
      std::move(foot),
      band ? ClearanceField::Kind::Room : ClearanceField::Kind::Bound);
  kept.push_back({.band = band,
                  .clearance = made,
                  .groundKey = groundKey,
                  .ignore = options.ignore,
                  .layers = options.layers,
                  .raw = world.get(),
                  .world = world});
  return made;
}

// Testing: every pose the broad phase settles is asked of Jolt too, and a
// miss is logged as an error. SFS_BROAD_CHECK, development builds only.
bool broadCheck()
{
  static const bool on = debugFeatures::flag("SFS_BROAD_CHECK");
  return on;
}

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

// Whether a probe standing `at` is clear of a world by its clearance. Each
// shape is covered by circles along its length, a long box by a few so that
// one beside a fence isn't taken as near it for its whole length. Each circle
// is round its stretch of the shape as it stands tilted: its radius is the
// reach over the ground of that stretch's half and the other two half axes,
// so every point of the stretch is within it. The probe is clear when every
// circle is clear of the world by more than a hair.
bool clearBy(const ClearanceField& clear, const Prepared& p, const Stance& at)
{
  for (const CollisionShape3D& s : p.shapes)
  {
    const glm::quat turn = at.rotation * s.rotation;
    const glm::mat3 axes = glm::mat3_cast(turn);
    const glm::vec3 half =
        glm::max(0.5f * s.size, glm::vec3(CollisionShape3D::MIN_HALF));
    const glm::vec2 along = glm::vec2(axes[0]) * half.x;
    const float side = half.y * glm::length(glm::vec2(axes[1])) +
                       half.z * glm::length(glm::vec2(axes[2]));
    const int n = std::clamp(
        static_cast<int>(std::ceil(half.x / std::max(half.y, 0.5f))), 1, 6);
    const float reach = glm::length(along) / static_cast<float>(n) + side;
    const glm::vec2 centre = glm::vec2(at.position + at.rotation * s.offset);

    for (int k = 0; k < n; ++k)
    {
      // The middle of the k-th of n equal stretches along its length.
      const float t =
          (2.0f * static_cast<float>(k) + 1.0f) / static_cast<float>(n) - 1.0f;

      if (!clear.clear(centre + along * t, reach + HAIR))
        return false;
    }
  }

  return true;
}
} // namespace

CollisionSpace::CollisionSpace(
    std::vector<std::shared_ptr<const CollisionWorld3D>> worlds,
    Options options)
    : m_options(std::move(options)), m_worlds(std::move(worlds))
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
  // One query in 8 is timed and counted for 8: reading the clock twice a
  // query costs about as much as a broad-phase answer.
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.ms, stats.exact + stats.broad);
  const auto& p = *static_cast<const Prepared*>(prepared);
  const Stance at = stanceOf(pose, p.span, m_options.ground);
  const std::size_t broad = m_options.broadPhase ? clearances().size() : 0;
  bool exact = false;

  for (std::size_t k = 0; k < m_worlds.size(); ++k)
  {
    if (k < broad && clearBy(*m_clear[k], p, at))
    {
      if (broadCheck() && m_worlds[k]->overlaps(p.probe,
                                                at.position,
                                                at.rotation,
                                                m_options.layers,
                                                m_options.ignore))
        broadMissed(pose);

      continue;
    }

    exact = true;

    if (m_worlds[k]->overlaps(p.probe,
                              at.position,
                              at.rotation,
                              m_options.layers,
                              m_options.ignore))
    {
      ++stats.exact;
      return false;
    }
  }

  ++(exact ? stats.exact : stats.broad);
  return true;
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
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.ms, stats.exact + stats.broad);
  const auto& p = *static_cast<const Prepared*>(prepared);
  const Stance at = stanceOf(pose, p.span, m_options.ground);
  const std::size_t broad = m_options.broadPhase ? clearances().size() : 0;
  bool exact = false;

  for (std::size_t k = 0; k < m_worlds.size(); ++k)
  {
    if (k < broad && clearBy(*m_clear[k], p, at))
    {
      if (broadCheck() &&
          m_worlds[k]->overlaps(
              p.probe, at.position, at.rotation, m_options.layers, left))
        broadMissed(pose);

      continue;
    }

    exact = true;

    if (const auto h = m_worlds[k]->overlap(
            p.probe, at.position, at.rotation, m_options.layers, left))
    {
      ++stats.exact;
      return Hit{.id = h->id, .point = {h->point.x, h->point.y}};
    }
  }

  ++(exact ? stats.exact : stats.broad);
  return std::nullopt;
}

void CollisionSpace::overlaps(const void* prepared,
                              Pose2 pose,
                              std::span<const uint64_t> ignore,
                              std::vector<Overlap>& out) const
{
  const std::span<const uint64_t> left = leftOut(ignore);
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.ms, stats.exact + stats.broad);
  const auto& p = *static_cast<const Prepared*>(prepared);
  const Stance at = stanceOf(pose, p.span, m_options.ground);
  const std::size_t broad = m_options.broadPhase ? clearances().size() : 0;
  thread_local std::vector<CollisionWorld3D::Hit> hits;
  bool exact = false;

  for (std::size_t k = 0; k < m_worlds.size(); ++k)
  {
    if (k < broad && clearBy(*m_clear[k], p, at))
      continue;

    exact = true;
    m_worlds[k]->overlapAll(
        p.probe, at.position, at.rotation, m_options.layers, left, hits);

    // Jolt says which shapes overlap. How deep is the ground-plane depth of
    // the boxes in each shape's outline, as every Space measures it; a shape
    // Jolt finds only through the stance's tilt overlaps by nothing on the
    // ground.
    for (const CollisionWorld3D::Hit& h : hits)
    {
      const SolidOutline* outline = outlineOf(h.id, h.part);
      float depth = 0.0f;

      if (outline)
        for (const Box3& box : p.boxes)
          depth = std::max(depth, depthIn(box, pose, *outline).value_or(0.0f));

      out.push_back({.depth = depth,
                     .id = h.id,
                     .part = h.part,
                     .point = {h.point.x, h.point.y}});
    }
  }

  ++(exact ? stats.exact : stats.broad);
}

std::shared_ptr<const void> CollisionSpace::prepare(std::span<const Box3> boxes,
                                                    float grow,
                                                    float extend,
                                                    float widen) const
{
  std::vector<Box3> grown;
  std::vector<CollisionShape3D> shapes;
  grown.reserve(boxes.size());
  shapes.reserve(boxes.size());

  for (Box3 b : boxes)
  {
    b.back -= grow + extend;
    b.front += grow + extend;
    b.half += grow + widen;
    grown.push_back(b);
    shapes.push_back(
        {.kind = CollisionShape3D::Kind::Box,
         .size = {b.front - b.back,
                  2.0f * b.half,
                  std::max(b.top - b.bottom, 0.01f)},
         .offset = {
             0.5f * (b.back + b.front), b.shift, 0.5f * (b.bottom + b.top)}});
  }

  CollisionWorld3D::Probe probe(shapes);
  return std::make_shared<const Prepared>(Prepared{.boxes = std::move(grown),
                                                   .probe = std::move(probe),
                                                   .shapes = std::move(shapes),
                                                   .span = spanOf(boxes)});
}

std::shared_ptr<const void>
CollisionSpace::prepareClearance(std::span<const Box3> boxes) const
{
  const HeightBand band = bandOf(boxes);
  auto each =
      std::make_shared<std::vector<std::shared_ptr<const ClearanceField>>>();
  each->reserve(m_worlds.size());

  for (const auto& w : m_worlds)
    each->push_back(clearanceOf(w, m_options, band));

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
              *w, m_options.layers, m_options.ignore, m_options.ground);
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

  std::call_once(m_clearOnce,
                 [this]
                 {
                   for (const auto& w : m_worlds)
                     m_clear.push_back(clearanceOf(w, m_options, std::nullopt));

                   m_clearMade.store(true, std::memory_order_release);
                 });
  return m_clear;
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

std::vector<SolidOutline>
footprints(const CollisionWorld3D& world,
           uint32_t layers,
           std::span<const uint64_t> ignore,
           const std::function<float(glm::vec2)>& ground)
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

      const float under = ground ? ground(f.centre) : 0.0f;
      f.bottom = centre.z - up - under;
      f.top = centre.z + up - under;
      out.push_back(f);
    }
  }

  return out;
}

Span spanOf(std::span<const Box3> boxes)
{
  Span s;
  bool any = false;

  for (const Box3& b : boxes)
  {
    s.back = any ? std::min(s.back, b.back) : b.back;
    s.front = any ? std::max(s.front, b.front) : b.front;
    s.half = std::max(s.half, std::abs(b.shift) + b.half);
    any = true;
  }

  return s;
}

Stance stanceOf(Pose2 pose,
                const Span& span,
                const std::function<float(glm::vec2)>& ground)
{
  const glm::quat yaw = yawRotation(pose.heading);

  if (!ground)
    return {.position = {pose.position, 0.0f}, .rotation = yaw};

  const glm::vec2 f = math::directionOf(pose.heading);
  const glm::vec2 l = math::leftOf(f);
  const float z = ground(pose.position);
  const float length = span.front - span.back;
  const float width = 2.0f * span.half;

  if (length < 0.01f || width < 0.01f)
    return {.position = {pose.position, z}, .rotation = yaw};

  const glm::vec2 mid = pose.position + f * (0.5f * (span.back + span.front));
  const float zBack = ground(pose.position + f * span.back);
  const float zFront = ground(pose.position + f * span.front);
  const float zLeft = ground(mid + l * span.half);
  const float zRight = ground(mid - l * span.half);
  // Nose up turns +x towards +z, a negative turn about +y. Left side up turns
  // +y towards +z, a positive turn about +x.
  const float pitch = -std::atan2(zFront - zBack, length);
  const float roll = std::atan2(zLeft - zRight, width);
  return {.position = {pose.position, z},
          .rotation = yaw * glm::angleAxis(pitch, glm::vec3(0.0f, 1.0f, 0.0f)) *
                      glm::angleAxis(roll, glm::vec3(1.0f, 0.0f, 0.0f))};
}

} // namespace sfs::nav
