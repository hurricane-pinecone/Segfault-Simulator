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

CheckStats CheckStats::since(const CheckStats& before) const
{
  return {.broad = broad - before.broad,
          .costMs = costMs - before.costMs,
          .costs = costs - before.costs,
          .exact = exact - before.exact,
          .ms = ms - before.ms,
          .roomMs = roomMs - before.roomMs,
          .roomPoses = roomPoses - before.roomPoses,
          .rooms = rooms - before.rooms};
}

Clearance Space::clearance(const void*, glm::vec2) const { return {}; }

std::vector<SolidOutline> Space::outlines() const { return {}; }

std::shared_ptr<const void> Space::prepareClearance(std::span<const Box3>) const
{
  return nullptr;
}

SolidScan::SolidScan(std::span<const SolidOutline> solids) : m_solids(solids)
{
  m_axes.reserve(solids.size());
  m_reaches.reserve(solids.size());

  for (const SolidOutline& s : solids)
  {
    m_axes.push_back(math::directionOf(s.yaw));
    m_reaches.push_back(reachOf(s));
  }
}

bool SolidScan::anyWithin(glm::vec2 point, float r) const
{
  // Each one's circle first, which needs no trig, and its exact outline only
  // when the circle's within reach.
  for (std::size_t i = 0; i < m_solids.size(); ++i)
  {
    const glm::vec2 d = point - m_solids[i].centre;
    const float out = m_reaches[i] + r;

    if (glm::dot(d, d) > out * out)
      continue;

    if (distance(i, point) <= r)
      return true;
  }

  return false;
}

CheckStats& checkStats()
{
  thread_local CheckStats stats;
  return stats;
}

HeightBand bandOf(std::span<const Box3> boxes)
{
  const BoxBounds all = boundsOf(boxes);
  return {.bottom = all.bottom, .top = all.top};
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

Rect boundsOf(std::span<const SolidOutline> solids)
{
  Rect out{glm::vec2(std::numeric_limits<float>::max()),
           glm::vec2(std::numeric_limits<float>::lowest())};

  for (const SolidOutline& s : solids)
  {
    const float r = reachOf(s);
    out.lo = glm::min(out.lo, s.centre - r);
    out.hi = glm::max(out.hi, s.centre + r);
  }

  return out;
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
struct Prepared
{
  std::vector<Box3> boxes;
};

// A box placed at a pose, worked out once for a check against every solid:
// its footprint, its frame and its height band.
struct Placed
{
  HeightBand band;
  Footprint foot;
  Frame2 frame;
};

Placed placedAt(const Box3& box, Pose2 pose)
{
  return {.band = {box.bottom, box.top},
          .foot = footprintOf(box, pose),
          .frame = frameOf(pose.heading)};
}

// How far a placed box and a round solid overlap: its radius less how far its
// middle is outside the box, or its radius and how far its middle is inside.
// Nothing when they're apart.
std::optional<float> depthOfCircle(const Placed& a, const SolidOutline& s)
{
  const float r = s.half.x;
  const Footprint& f = a.foot;
  const glm::vec2 d = s.centre - f.centre;
  const glm::vec2 local{
      glm::dot(d, a.frame.forward), glm::dot(d, a.frame.left)};
  const float out = glm::length(local - glm::clamp(local, -f.half, f.half));

  if (out >= r)
    return std::nullopt;

  if (out > 0.0f)
    return r - out;

  return r +
         std::min(f.half.x - std::abs(local.x), f.half.y - std::abs(local.y));
}

// How far a placed box and a solid's outline, its frame given, overlap;
// nothing when they're apart.
std::optional<float>
depthOf(const Placed& a, const SolidOutline& s, const Frame2& frame)
{
  if (!a.band.meets(s))
    return std::nullopt;

  if (s.circle)
    return depthOfCircle(a, s);

  return overlapDepth(a.foot,
                      a.frame,
                      {.centre = s.centre, .half = s.half, .heading = s.yaw},
                      frame);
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
    : m_bounds(boundsOf(solids)), m_fields(std::make_shared<Fields>()),
      m_solids(std::move(solids))
{
  if (m_solids.empty())
    m_bounds = {glm::vec2(-1.0f), glm::vec2(1.0f)};

  m_frames.reserve(m_solids.size());

  for (const SolidOutline& s : m_solids)
    m_frames.push_back(frameOf(s.yaw));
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
  {
    const Placed a = placedAt(b, pose);

    for (std::size_t i = 0; i < m_solids.size(); ++i)
    {
      const SolidOutline& s = m_solids[i];

      if (std::find(ignore.begin(), ignore.end(), s.id) != ignore.end())
        continue;

      if (depthOf(a, s, m_frames[i]))
        return Hit{.id = s.id, .point = s.centre};
    }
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
    const Placed a = placedAt(b, pose);

    for (std::size_t i = 0; i < m_solids.size(); ++i)
    {
      const SolidOutline& s = m_solids[i];

      if (std::find(ignore.begin(), ignore.end(), s.id) != ignore.end())
        continue;

      const std::optional<float> depth = depthOf(a, s, m_frames[i]);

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
  return depthOf(placedAt(box, pose), solid, frameOf(solid.yaw));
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
  m_scan = SolidScan(m_solids.solids());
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

  // The nearest of its solids, then the nearest of another id.
  const std::vector<SolidOutline>& solids = m_solids.solids();
  const NearestSolid nearest = m_scan.nearest(
      point, [&](std::size_t i) { return !p->band.meets(solids[i]); });

  if (nearest.index == NearestSolid::NONE)
    return base;

  const float first = nearest.distance;
  const uint64_t id = solids[nearest.index].id;
  const float second =
      m_scan
          .nearest(point,
                   [&](std::size_t i)
                   { return !p->band.meets(solids[i]) || solids[i].id == id; })
          .distance;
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
