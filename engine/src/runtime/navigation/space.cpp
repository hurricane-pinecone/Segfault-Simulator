#include "engine/runtime/navigation/space.h"

#include "engine/runtime/navigation/clearanceField.h"
#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

Clearance Space::clearance(const void*, glm::vec2) const { return {}; }

std::vector<SolidOutline> Space::outlines() const { return {}; }

std::shared_ptr<const void> Space::prepareClearance(std::span<const Box3>) const
{
  return nullptr;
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

  HeightBand band{boxes.front().bottom, boxes.front().top};

  for (const Box3& b : boxes)
  {
    band.bottom = std::min(band.bottom, b.bottom);
    band.top = std::max(band.top, b.top);
  }

  return band;
}

Clearance nearerOf(const Clearance& a, const Clearance& b)
{
  const Clearance& near = a.solid <= b.solid ? a : b;
  const Clearance& far = a.solid <= b.solid ? b : a;
  return {near.solid, std::min(near.voronoi, 0.5f * (far.solid - near.solid))};
}

void rasterOf(std::span<const SolidOutline> solids,
              float low,
              float high,
              glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out)
{
  out.assign(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);

  for (const SolidOutline& s : solids)
  {
    if (s.top < low || s.bottom > high)
      continue;

    forCellsNear(s,
                 math::directionOf(s.yaw),
                 origin,
                 cell,
                 width,
                 height,
                 inflate,
                 [&](std::size_t i) { out[i] = 1; });
  }
}

float distanceTo(const SolidOutline& solid, glm::vec2 axis, glm::vec2 point)
{
  const glm::vec2 d = point - solid.centre;

  if (solid.circle)
    return glm::length(d) - solid.half.x;

  const glm::vec2 local{
      d.x * axis.x + d.y * axis.y, -d.x * axis.y + d.y * axis.x};
  return glm::length(local - glm::clamp(local, -solid.half, solid.half));
}

namespace
{
// A box placed on the ground: its middle, half sizes along and across its yaw,
// and its height band.
struct Obb
{
  float bottom;
  glm::vec2 c;
  glm::vec2 half;
  float top;
  float yaw;
};

struct Prepared
{
  std::vector<Box3> boxes;
};

// How far two placed boxes overlap, by the separating axis test on their four
// edge directions: the least overlap along any of them, the least distance
// that would part them. Nothing when they're apart.
std::optional<float> depthOf(const Obb& a, const Obb& b)
{
  if (a.top <= b.bottom || b.top <= a.bottom)
    return std::nullopt;

  const glm::vec2 fa = math::directionOf(a.yaw);
  const glm::vec2 fb = math::directionOf(b.yaw);
  const std::array<glm::vec2, 4> axes{
      fa, math::leftOf(fa), fb, math::leftOf(fb)};
  const glm::vec2 d = b.c - a.c;
  float least = std::numeric_limits<float>::infinity();

  for (const glm::vec2& ax : axes)
  {
    const float ra = a.half.x * std::abs(glm::dot(fa, ax)) +
                     a.half.y * std::abs(glm::dot(math::leftOf(fa), ax));
    const float rb = b.half.x * std::abs(glm::dot(fb, ax)) +
                     b.half.y * std::abs(glm::dot(math::leftOf(fb), ax));
    const float over = ra + rb - std::abs(glm::dot(d, ax));

    if (over < 0.0f)
      return std::nullopt;

    least = std::min(least, over);
  }

  return least;
}

// How far a placed box and a circle overlap: its radius less how far its
// middle is outside the box, or its radius and how far its middle is inside.
// Nothing when they're apart.
std::optional<float>
depthOfCircle(const Obb& a, glm::vec2 c, float r, float bottom, float top)
{
  if (a.top <= bottom || top <= a.bottom)
    return std::nullopt;

  const glm::vec2 f = math::directionOf(a.yaw);
  const glm::vec2 l = math::leftOf(f);
  const glm::vec2 d = c - a.c;
  const glm::vec2 local{glm::dot(d, f), glm::dot(d, l)};
  const float out = glm::length(local - glm::clamp(local, -a.half, a.half));

  if (out >= r)
    return std::nullopt;

  if (out > 0.0f)
    return r - out;

  return r +
         std::min(a.half.x - std::abs(local.x), a.half.y - std::abs(local.y));
}

// How far a placed box and a solid's outline overlap; nothing when they're
// apart.
std::optional<float> depthOf(const Obb& a, const SolidOutline& s)
{
  if (s.circle)
    return depthOfCircle(a, s.centre, s.half.x, s.bottom, s.top);

  return depthOf(a,
                 {.bottom = s.bottom,
                  .c = s.centre,
                  .half = s.half,
                  .top = s.top,
                  .yaw = s.yaw});
}

Obb place(const Box3& b, Pose2 pose)
{
  const glm::vec2 f = math::directionOf(pose.heading);
  const glm::vec2 mid = pose.position + f * (0.5f * (b.back + b.front)) +
                        math::leftOf(f) * b.shift;
  return {.bottom = b.bottom,
          .c = mid,
          .half = {0.5f * (b.front - b.back), b.half},
          .top = b.top,
          .yaw = pose.heading};
}
} // namespace

// A BoxSpace's clearance fields, one per band, kept while it or a copy lives.
struct BoxSpace::Fields
{
  std::mutex mutex;
  std::vector<std::pair<HeightBand, std::shared_ptr<const ClearanceField>>>
      kept;
};

BoxSpace::BoxSpace(std::vector<SolidOutline> solids)
    : m_fields(std::make_shared<Fields>()), m_solids(std::move(solids))
{
  m_bounds = {glm::vec2(1e9f), glm::vec2(-1e9f)};

  for (const SolidOutline& s : m_solids)
  {
    const float r = reachOf(s);
    m_bounds.lo = glm::min(m_bounds.lo, s.centre - r);
    m_bounds.hi = glm::max(m_bounds.hi, s.centre + r);
  }

  if (m_solids.empty())
    m_bounds = {glm::vec2(-1.0f), glm::vec2(1.0f)};
}

Clearance BoxSpace::clearance(const void* prepared, glm::vec2 point) const
{
  return prepared ? static_cast<const ClearanceField*>(prepared)->room(point)
                  : Clearance{};
}

bool BoxSpace::fits(const void* prepared, Pose2 pose) const
{
  return !hit(prepared, pose);
}

std::optional<Space::Hit> BoxSpace::hit(const void* prepared, Pose2 pose) const
{
  return hitExcept(prepared, pose, {});
}

std::optional<Space::Hit>
BoxSpace::hitExcept(const void* prepared,
                    Pose2 pose,
                    std::span<const uint64_t> ignore) const
{
  const auto* p = static_cast<const Prepared*>(prepared);

  for (const Box3& b : p->boxes)
    for (const SolidOutline& s : m_solids)
    {
      if (std::find(ignore.begin(), ignore.end(), s.id) != ignore.end())
        continue;

      if (depthIn(b, pose, s))
        return Hit{.id = s.id, .point = s.centre};
    }

  return std::nullopt;
}

void BoxSpace::overlaps(const void* prepared,
                        Pose2 pose,
                        std::span<const uint64_t> ignore,
                        std::vector<Overlap>& out) const
{
  const auto* p = static_cast<const Prepared*>(prepared);
  const std::size_t first = out.size();

  for (const Box3& b : p->boxes)
  {
    for (std::size_t i = 0; i < m_solids.size(); ++i)
    {
      const SolidOutline& s = m_solids[i];

      if (std::find(ignore.begin(), ignore.end(), s.id) != ignore.end())
        continue;

      const std::optional<float> depth = depthIn(b, pose, s);

      if (!depth)
        continue;

      const auto part = static_cast<uint32_t>(i);
      const auto same = std::find_if(
          out.begin() + static_cast<std::ptrdiff_t>(first),
          out.end(),
          [&](const Overlap& o) { return o.id == s.id && o.part == part; });

      if (same == out.end())
        out.push_back(
            {.depth = *depth, .id = s.id, .part = part, .point = s.centre});
      else
        same->depth = std::max(same->depth, *depth);
    }
  }
}

std::shared_ptr<const void> BoxSpace::prepare(std::span<const Box3> boxes,
                                              float grow,
                                              float extend,
                                              float widen) const
{
  auto p = std::make_shared<Prepared>();
  p->boxes.reserve(boxes.size());

  for (Box3 b : boxes)
  {
    b.back -= grow + extend;
    b.front += grow + extend;
    b.half += grow + widen;
    p->boxes.push_back(b);
  }

  return p;
}

std::shared_ptr<const void>
BoxSpace::prepareClearance(std::span<const Box3> boxes) const
{
  const HeightBand band = bandOf(boxes);
  const std::lock_guard lock(m_fields->mutex);

  for (const auto& [kept, field] : m_fields->kept)
    if (kept.bottom == band.bottom && kept.top == band.top)
      return field;

  std::vector<SolidOutline> foot;
  foot.reserve(m_solids.size());

  for (const SolidOutline& s : m_solids)
    if (band.meets(s))
      foot.push_back(s);

  auto field = std::make_shared<const ClearanceField>(
      std::move(foot), ClearanceField::Kind::Room);
  m_fields->kept.emplace_back(band, field);
  return field;
}

void BoxSpace::raster(glm::vec2 origin,
                      float cell,
                      int width,
                      int height,
                      float inflate,
                      std::vector<uint8_t>& out) const
{
  rasterOf(m_solids,
           std::numeric_limits<float>::lowest(),
           std::numeric_limits<float>::max(),
           origin,
           cell,
           width,
           height,
           inflate,
           out);
}

std::optional<float>
depthIn(const Box3& box, Pose2 pose, const SolidOutline& solid)
{
  return depthOf(place(box, pose), solid);
}

namespace
{
// What SpaceWithSolids::prepare() hands back: its base's shapes and its own.
struct BothPrepared
{
  std::shared_ptr<const void> base;
  std::shared_ptr<const void> solids;
};

// What SpaceWithSolids::prepareClearance() hands back: its base's band and
// its own solids' band.
struct RoomPrepared
{
  std::shared_ptr<const void> base;
  HeightBand band;
};
} // namespace

SpaceWithSolids::SpaceWithSolids(std::shared_ptr<const Space> base,
                                 std::vector<SolidOutline> solids)
    : m_base(std::move(base)), m_none(solids.empty()),
      m_solids(std::move(solids))
{
  m_axes.reserve(m_solids.solids().size());

  for (const SolidOutline& s : m_solids.solids())
    m_axes.push_back(math::directionOf(s.yaw));
}

Rect SpaceWithSolids::bounds() const
{
  Rect a = m_base->bounds();

  if (m_none)
    return a;

  const Rect b = m_solids.bounds();
  return {glm::min(a.lo, b.lo), glm::max(a.hi, b.hi)};
}

Clearance SpaceWithSolids::clearance(const void* prepared,
                                     glm::vec2 point) const
{
  if (!prepared)
    return {};

  const auto* p = static_cast<const RoomPrepared*>(prepared);
  const Clearance base = m_base->clearance(p->base.get(), point);

  if (m_none)
    return base;

  // The nearest of its solids, then the nearest of another id. A solid whose
  // reach can't bring it nearer than the nearest so far is skipped before its
  // exact distance is worked out.
  const std::vector<SolidOutline>& solids = m_solids.solids();
  const auto nearest = [&](std::optional<uint64_t> other)
  {
    std::pair<float, uint64_t> best{std::numeric_limits<float>::infinity(), 0};

    for (std::size_t i = 0; i < solids.size(); ++i)
    {
      const SolidOutline& s = solids[i];

      if (!p->band.meets(s) || (other && s.id == *other))
        continue;

      const glm::vec2 d = point - s.centre;
      const float out = best.first + reachOf(s);

      if (glm::dot(d, d) > out * out)
        continue;

      const float at = distanceTo(s, m_axes[i], point);

      if (at < best.first)
        best = {at, s.id};
    }

    return best;
  };
  const auto [first, id] = nearest(std::nullopt);

  if (std::isinf(first))
    return base;

  const float second = nearest(id).first;
  const Clearance own{std::max(first, 0.0f),
                      std::isinf(second) ? second : 0.5f * (second - first)};
  return nearerOf(base, own);
}

bool SpaceWithSolids::fits(const void* prepared, Pose2 pose) const
{
  const auto* p = static_cast<const BothPrepared*>(prepared);
  return m_solids.fits(p->solids.get(), pose) &&
         m_base->fits(p->base.get(), pose);
}

std::optional<Space::Hit> SpaceWithSolids::hit(const void* prepared,
                                               Pose2 pose) const
{
  return hitExcept(prepared, pose, {});
}

std::optional<Space::Hit>
SpaceWithSolids::hitExcept(const void* prepared,
                           Pose2 pose,
                           std::span<const uint64_t> ignore) const
{
  const auto* p = static_cast<const BothPrepared*>(prepared);

  if (auto h = m_solids.hitExcept(p->solids.get(), pose, ignore))
    return h;

  return m_base->hitExcept(p->base.get(), pose, ignore);
}

std::vector<SolidOutline> SpaceWithSolids::outlines() const
{
  std::vector<SolidOutline> all = m_base->outlines();
  const std::vector<SolidOutline>& own = m_solids.solids();
  all.insert(all.end(), own.begin(), own.end());
  return all;
}

void SpaceWithSolids::overlaps(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore,
                               std::vector<Overlap>& out) const
{
  const auto* p = static_cast<const BothPrepared*>(prepared);
  const std::size_t first = out.size();
  m_solids.overlaps(p->solids.get(), pose, ignore, out);

  for (std::size_t i = first; i < out.size(); ++i)
    out[i].part |= OWN_PART;

  m_base->overlaps(p->base.get(), pose, ignore, out);
}

std::shared_ptr<const void>
SpaceWithSolids::prepare(std::span<const Box3> boxes,
                         float grow,
                         float extend,
                         float widen) const
{
  auto p = std::make_shared<BothPrepared>();
  p->base = m_base->prepare(boxes, grow, extend, widen);
  p->solids = m_solids.prepare(boxes, grow, extend, widen);
  return p;
}

std::shared_ptr<const void>
SpaceWithSolids::prepareClearance(std::span<const Box3> boxes) const
{
  return std::make_shared<const RoomPrepared>(
      RoomPrepared{m_base->prepareClearance(boxes), bandOf(boxes)});
}

void SpaceWithSolids::raster(glm::vec2 origin,
                             float cell,
                             int width,
                             int height,
                             float inflate,
                             std::vector<uint8_t>& out) const
{
  m_base->raster(origin, cell, width, height, inflate, out);
  thread_local std::vector<uint8_t> more;
  m_solids.raster(origin, cell, width, height, inflate, more);

  for (std::size_t i = 0; i < out.size() && i < more.size(); ++i)
    out[i] |= more[i];
}

} // namespace sfs::nav
