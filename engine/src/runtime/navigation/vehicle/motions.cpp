#include "engine/runtime/navigation/vehicle/motions.h"

#include "engine/core/util/stopwatch.h"
#include "engine/core/util/threadSpares.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "planMemory.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The curvature bins of a room shape's stretch each way, an eighth of the
 * tightest turn's curvature apiece (Motions::sweptRoom()).
 */
constexpr int BEND_BINS = 8;

/**
 * Metres deeper into a let-off shape than where the way started that a step
 * may end and still count as no closer: the depth's rounding, so a way sliding
 * along what it stands against isn't refused for a hair. It's measured from
 * the start's depth, never added up step by step (Motions::escapeStep()).
 */
constexpr float DEEPER = 1e-3f;

/** Metres the probes are stretched to, either way along (Motions::probe()). */
constexpr float EXT[] =
    {0.0f, 0.05f, 0.1f, 0.15f, 0.2f, 0.3f, 0.45f, 0.65f, 0.9f, 1.2f};

/**
 * The curvature levels the paths are laid at, as fractions of full lock: full
 * lock and wider, as a wide bend at a higher speed is often quicker. Each has
 * the sharpness that lets the wheel keep up at that bend's own speed.
 */
constexpr float LEVELS[] = {1.0f, 0.5f, 0.25f};

/** Metres the probes are widened to, sideways (Motions::probe()). */
constexpr float WIDE[] =
    {0.0f, 0.01f, 0.02f, 0.04f, 0.07f, 0.1f, 0.14f, 0.2f, 0.3f};

/**
 * How many of a cost layer's cells a side of one of groundAt()'s tiles holds,
 * as a power of two (Motions::CellTiles).
 */
constexpr int TILE_SHIFT = 5;

/** How many of a cost layer's cells a side of a tile holds. */
constexpr int TILE = 1 << TILE_SHIFT;

/** The most tiles a side of groundAt()'s tile directory holds. */
constexpr int MOST_TILES = 4096;

/** The walks' scratches a thread keeps for its next Motions. */
constexpr std::size_t WALK_SPARES = 4;

} // namespace

Motions::Motions(const PlanRequest& request, bool search)
    : cost(request.cost.get()), request(request), space(*request.space),
      m_walk(ThreadSpares<WalkScratch, WALK_SPARES>::take())
{
  const VehicleModel& v = request.vehicle;

  if (request.mode > 0 && request.mode <= static_cast<int>(v.modes.size()))
  {
    const VehicleMode& m = v.modes[static_cast<std::size_t>(request.mode - 1)];
    boxes = m.boxes.empty() ? std::span<const Box3>(v.boxes)
                            : std::span<const Box3>(m.boxes);
    minRadius = m.minRadius;
    forwardOnly = m.forwardOnly || !v.mayReverse;
  }
  else
  {
    boxes = v.boxes;
    minRadius = v.minRadius;
    forwardOnly = !v.mayReverse;
  }

  const BoxBounds all = boundsOf(boxes);
  reachX = std::max({0.0f, -all.back, all.front});
  reachY = all.half;
  float nose = std::max(0.0f, all.front);
  float tail = std::max(0.0f, -all.back);

  if (v.trailer)
  {
    towX = std::max(-v.trailer->box.back, v.trailer->box.front);
    towY = v.trailer->box.half + std::abs(v.trailer->box.shift);
    tail = std::max(tail,
                    v.trailer->hitchBehind + v.trailer->drawbar -
                        std::min(v.trailer->box.back, 0.0f));
  }

  length = nose + tail;
  grow = request.tunables.gap;
  room = std::max(request.tunables.room, 0.0f);
  roomCost = std::max(request.tunables.roomCost, 0.0f);
  roomStep = std::max(request.tunables.roomStep, 0.0f);

  if (search)
  {
    const float kmax = 1.0f / std::max(minRadius, 0.01f);
    PlanMemory* memory = memoryOf(request);

    for (float level : LEVELS)
    {
      const float k = kmax * level;
      const float sigma = v.curvatureRate() / bendSpeed(v, k);

      if (memory)
        levels.emplace_back(k, sigma, memory->elementaryTurns(k, sigma));
      else
        levels.emplace_back(k, sigma);
    }
  }

  inscribed = 1e9f;

  for (const Box3& b : boxes)
  {
    if (b.back > 0.0f || b.front < 0.0f || std::abs(b.shift) > b.half)
      continue;

    inscribed =
        std::min({inscribed, -b.back, b.front, b.half - std::abs(b.shift)});
  }

  if (inscribed > 1e8f)
    inscribed = 0.0f;

  wayFrom = request.from;
  wayHitch = request.hitch;

  if (!cost)
    return;

  // The cost layer's cells are read under the footprint: its reference point
  // and every box's ground samples, an overhanging box's apart, and its
  // trailer's.
  m_cells = cost->costCells();
  floor = cost->floor() * (m_cells.cell > 0.0f ? m_cells.least : 1.0f);

  if (m_cells.cell <= 0.0f)
    return;

  readyTiles();

  if (!m_cells.barring)
    return;

  m_footprint.reserve(1 + boxes.size() * GROUND_SAMPLES);
  m_footprint.emplace_back(0.0f);

  for (std::size_t i = 0; i < boxes.size(); ++i)
  {
    const std::array<glm::vec2, GROUND_SAMPLES> samples =
        groundSamples(boxes[i]);
    const bool overhangs = i < 64 && ((request.overhangs >> i) & 1u) != 0;
    std::vector<glm::vec2>& into = overhangs ? m_overhangs : m_footprint;
    into.insert(into.end(), samples.begin(), samples.end());
  }

  if (v.trailer)
  {
    const std::array<glm::vec2, GROUND_SAMPLES> samples =
        groundSamples(v.trailer->box);
    m_towSamples.assign(samples.begin(), samples.end());
  }
}

Motions::~Motions()
{
  ThreadSpares<WalkScratch, WALK_SPARES>::give(std::move(m_walk));
}

bool Motions::clearBetween(Pose2 a,
                           Pose2 b,
                           float ha,
                           float hb,
                           float k,
                           std::span<const uint64_t> ignore,
                           int depth) const
{
  const auto [body, tow, hm] = sweepOf(a, b, ha, hb, k);
  bool ok = body.probe && fitsAt(body.probe, body.at, ignore);

  if (ok && request.vehicle.trailer)
    ok = tow.probe && fitsAt(tow.probe, tow.at, ignore);

  if (ok)
    return true;

  // Too much motion for one look, or a look that touched, is looked over in
  // halves, down to a couple of centimetres, where it's a touch.
  if (depth >= 4 || glm::length(b.position - a.position) < 0.02f)
    return false;

  return clearBetween(a, body.at, ha, hm, k, ignore, depth + 1) &&
         clearBetween(body.at, b, hm, hb, k, ignore, depth + 1);
}

bool Motions::clearRange(const std::vector<Pose2>& p,
                         const std::vector<float>& h,
                         float kmax,
                         float ds,
                         std::size_t i0,
                         std::size_t i1,
                         std::span<const uint64_t> ignore) const
{
  if (i1 - i0 <= 1)
    return clearBetween(p[i0], p[i1], h[i0], h[i1], kmax, ignore);

  const std::size_t m = (i0 + i1) / 2;
  const float half = static_cast<float>(std::max(m - i0, i1 - m)) * ds;
  const float turn =
      std::max(std::abs(math::wrapAngle(p[m].heading - p[i0].heading)),
               std::abs(math::wrapAngle(p[i1].heading - p[m].heading)));
  const void* pb = probe(
      false, half + turn * reachY, turn * reachX + 0.5f * kmax * half * half);
  bool ok = pb && fitsAt(pb, p[m], ignore);

  if (ok && request.vehicle.trailer)
  {
    const Towed& t = *request.vehicle.trailer;
    const Pose2 ta = trailerPose(t, p[i0], h[i0]);
    const Pose2 tm = trailerPose(t, p[m], h[m]);
    const Pose2 tb = trailerPose(t, p[i1], h[i1]);
    const float th = std::max(glm::length(tm.position - ta.position),
                              glm::length(tb.position - tm.position));
    const float tt =
        std::max(std::abs(math::wrapAngle(tm.heading - ta.heading)),
                 std::abs(math::wrapAngle(tb.heading - tm.heading)));
    const void* pt = probe(true, th + tt * towY, tt * towX + 0.5f * th * tt);
    ok = pt && fitsAt(pt, tm, ignore);
  }

  if (ok)
    return true;

  return clearRange(p, h, kmax, ds, i0, m, ignore) &&
         clearRange(p, h, kmax, ds, m, i1, ignore);
}

Motions::Escape Motions::escapeStep(Pose2 a,
                                    Pose2 b,
                                    float ha,
                                    float hb,
                                    float k,
                                    std::span<const uint64_t> ignore,
                                    std::span<const Space::Overlap> startIn,
                                    uint64_t& cleared,
                                    std::optional<Space::Hit>* touched) const
{
  m_walk->swept.clear();

  if (!sweptOverlaps(
          a, b, ha, hb, k, ignore, startIn, cleared, m_walk->swept, 0, touched))
    return Escape::Touched;

  if (m_walk->swept.empty())
  {
    cleared = everyOf(startIn);
    return Escape::Out;
  }

  // Each shape it touches where the step ends is judged exactly there, by how
  // deep it stands in it against how deep it stood where the way started: the
  // look over the motion is stretched past both ends, deeper than either.
  m_walk->overlapsAt.clear();
  letOffAt(b, hb, ignore, m_walk->overlapsAt);

  for (const Space::Overlap& now : m_walk->overlapsAt)
  {
    const int i = letOffIndex(startIn, cleared, now);

    if (i < 0 ||
        now.depth > startIn[static_cast<std::size_t>(i)].depth + DEEPER)
    {
      if (touched)
        *touched = Space::Hit{.id = now.id, .point = now.point};

      return Escape::Touched;
    }
  }

  uint64_t still = 0;

  for (const Space::Overlap& shape : m_walk->swept)
    still |= uint64_t{1} << letOffIndex(startIn, cleared, shape);

  cleared |= everyOf(startIn) & ~still;
  return Escape::Within;
}

float Motions::estimate(std::span<const Segment> segs) const
{
  float c = 0.0f;
  int gear = 0;

  for (const Segment& s : segs)
  {
    const float dkds = s.length > 0 ? (s.k1 - s.k0) / s.length : 0.0f;
    const float dt =
        s.length /
        speedFor(s.gear, 0.5f * (std::abs(s.k0) + std::abs(s.k1)), dkds);

    if (gear != 0 && gear != s.gear)
      c += request.vehicle.cuspSeconds(request.tunables.turnSpeed) +
           std::max(request.vehicle.cuspPenalty, 0.0f);

    gear = s.gear;
    c += dt * gearCost(s.gear);
  }

  return c * floor;
}

Motions::Walk Motions::finalCheck(Pose2 from, float hitch) const
{
  Walk w = startWalk(from, hitch);
  w.priceRoom = false;
  return w;
}

float Motions::groundAt(Pose2 pose, std::optional<float> hitch) const
{
  if (!cost)
    return 1.0f;

  // One call in 8 is timed and counted for 8, as reading the clock twice a
  // call costs about as much as a cheap price.
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.costMs, stats.costs++);
  const float f = cost->factor(pose, request.mode);

  if (m_cells.cell <= 0.0f || !std::isfinite(f))
    return f;

  const float here = cellAt(pose.position);

  if (!m_cells.barring)
    return f * here;

  bool overhung = false;
  const int barred = barredUnder(pose, hitch, overhung);
  float extra = overhung ? m_cells.overhang : 0.0f;

  // A footprint over barred cells is let off them only getting off what it
  // started over: near where its way starts and over no more of them.
  if (barred > 0)
  {
    if (m_cells.escape <= 0.0f ||
        glm::length(pose.position - wayFrom.position) > ESCAPE_REACH ||
        barred > wayBarred())
      return INF;

    extra += m_cells.escape;
  }

  const float ground = std::isfinite(here) ? here : 1.0f;
  return f * ground + extra;
}

void Motions::groundBounds(glm::vec2 origin,
                           float cell,
                           int width,
                           int height,
                           std::vector<float>& out) const
{
  if (!cost)
  {
    out.assign(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
        1.0f);
    return;
  }

  cost->raster(origin, cell, width, height, request.mode, out);

  if (m_cells.cell <= 0.0f)
    return;

  if (!m_cells.barring)
  {
    for (float& bound : out)
      bound *= m_cells.least;

    return;
  }

  // The reference point anywhere in a raster cell is in one of the layer's
  // cells the raster cell overlaps, so it pays the least of them; it's barred
  // only where they all are, but by the escape rule.
  const float escapeReach =
      ESCAPE_REACH + 0.5f * cell * std::numbers::sqrt2_v<float>;

  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
    {
      const glm::vec2 lo = origin + cell * glm::vec2(static_cast<float>(x),
                                                     static_cast<float>(y));
      const glm::ivec2 a(glm::floor((lo - m_cells.origin) / m_cells.cell));
      const glm::ivec2 b(
          glm::floor((lo + cell - m_cells.origin) / m_cells.cell));
      float least = INF;

      for (int cy = a.y; cy <= b.y && least > m_cells.least; ++cy)
        for (int cx = a.x; cx <= b.x && least > m_cells.least; ++cx)
          least = std::min(least, cellAt(glm::ivec2(cx, cy)));

      float& bound =
          out[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
              static_cast<std::size_t>(x)];

      if (std::isfinite(least))
      {
        bound *= least;
        continue;
      }

      const glm::vec2 middle = lo + 0.5f * cell;
      const bool escapes =
          m_cells.escape > 0.0f &&
          glm::length(middle - wayFrom.position) <= escapeReach;
      bound = escapes ? bound + m_cells.escape : INF;
    }
}

void Motions::hitchesBack(int gear,
                          float k,
                          float length,
                          int samples,
                          float most,
                          float spacing,
                          std::vector<float>& out) const
{
  const int each = std::max(samples, 1);
  const float part = length / static_cast<float>(each);
  const int steps = std::max(
      1,
      static_cast<int>(
          std::ceil(part / std::max(request.tunables.checkStep, 0.01f))));
  const float step = part / static_cast<float>(steps);
  const auto laid =
      static_cast<std::size_t>(std::ceil(2.0f * most / spacing)) + 1;
  const std::size_t first = out.size();
  out.resize(first + laid * static_cast<std::size_t>(each),
             std::numeric_limits<float>::quiet_NaN());

  for (std::size_t i = 0; i < laid; ++i)
  {
    float hitch = -most + static_cast<float>(i) * spacing;

    for (int sm = 0; sm < each; ++sm)
    {
      bool kept = true;

      for (int st = 0; kept && st < steps; ++st)
      {
        const float was =
            hitchAfter(hitch, -static_cast<float>(gear) * step, k);
        kept = hitchKept(was, hitch, gear);
        hitch = was;
      }

      if (!kept)
        break;

      out[first + i * static_cast<std::size_t>(each) +
          static_cast<std::size_t>(sm)] = hitch;
    }
  }
}

float Motions::leastTime(std::span<const Segment> segs) const
{
  return wordSeconds(segs) * std::min(floor, 1.0f);
}

float Motions::leastTime(glm::vec2 a, glm::vec2 b) const
{
  return leastTime(a, b, floor);
}

float Motions::leastTime(glm::vec2 a, glm::vec2 b, float factor) const
{
  const float top = std::max(speedFor(1, 0.0f, 0.0f) / gearCost(1),
                             speedFor(-1, 0.0f, 0.0f) / gearCost(-1));
  return glm::length(b - a) / top * factor;
}

void Motions::letOffAt(Pose2 p,
                       float hitch,
                       std::span<const uint64_t> ignore,
                       std::vector<Space::Overlap>& out) const
{
  out.clear();
  space.overlaps(probe(false, 0.0f, 0.0f), p, ignore, out);

  if (request.vehicle.trailer)
    space.overlaps(probe(true, 0.0f, 0.0f),
                   trailerPose(*request.vehicle.trailer, p, hitch),
                   ignore,
                   out);

  onceEach(out);
}

bool Motions::priceSteps(std::span<const Pose2> poses,
                         std::span<const float> hitches,
                         std::span<const float> dts,
                         std::span<const float> lengths,
                         bool withRoom,
                         Walk& w) const
{
  const bool roomy = withRoom && room > 0.0f;
  // Backing up is priced dearer than its time, its changes of speed too.
  const float geared = gearCost(w.gear);

  for (std::size_t i = 0; i < dts.size(); ++i)
  {
    const float factor = geared * groundAt(poses[i + 1], hitches[i + 1]);

    if (!std::isfinite(factor))
      return false;

    if (dts[i] > 0.0f)
      w.cost += geared * request.vehicle.speedChangeSeconds(
                             lengths[i] / dts[i], lengths[i], w.speed);

    if (!roomy)
    {
      w.cost += dts[i] * factor;
      continue;
    }

    if (w.roomRun <= 0.0f)
    {
      w.roomFrom = poses[i];
      w.roomFromHitch = hitches[i];
    }

    w.roomHeld += dts[i] * factor;
    w.roomRun += lengths[i];

    if (w.roomRun >= roomStep - 1e-4f)
      settleRoom(poses[i + 1], hitches[i + 1], w);
  }

  return true;
}

const void* Motions::probe(bool trailer, float ext, float wide) const
{
  static_assert(std::size(EXT) == EXTS && std::size(WIDE) == WIDES,
                "the probes' counts must be the EXT and WIDE arrays' own");
  int e = 0;

  while (e < EXTS && EXT[e] < ext - 1e-5f)
    ++e;

  int w = 0;

  while (w < WIDES && WIDE[w] < wide - 1e-5f)
    ++w;

  if (e >= EXTS || w >= WIDES)
    return nullptr;

  std::shared_ptr<const void>& slot =
      (trailer ? m_towProbes
               : m_bodyProbes)[static_cast<std::size_t>(e * WIDES + w)];

  if (!slot)
    slot = trailer ? space.prepare(std::span(&request.vehicle.trailer->box, 1),
                                   grow,
                                   EXT[e],
                                   WIDE[w])
                   : space.prepare(boxes, grow, EXT[e], WIDE[w]);

  return slot.get();
}

float Motions::roomAround(glm::vec2 point, bool trailer, float slack) const
{
  readyRoom();
  ++checkStats().rooms;
  const bool towed = trailer && request.vehicle.trailer;
  const void* band = towed ? m_towBand.get() : m_bodyBand.get();
  const float radius = towed ? request.vehicle.trailer->box.half : inscribed;
  Clearance c = space.clearance(band, point);
  c.solid += slack;
  c.voronoi = std::max(c.voronoi - slack, 0.0f);
  return 1.0f + roomCost * roomShort(c, radius);
}

float Motions::roomAt(Pose2 from,
                      float fromHitch,
                      Pose2 at,
                      float hitch,
                      int gear) const
{
  readyRoom();
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.roomMs, stats.roomPoses++);
  float rho = roomOf(sweptRoom(false, from, at, gear), m_bodyBand.get(), at);

  if (request.vehicle.trailer)
  {
    const Towed& t = *request.vehicle.trailer;
    const Pose2 towAt = trailerPose(t, at, hitch);
    const RoomShape& tow =
        sweptRoom(true, trailerPose(t, from, fromHitch), towAt, gear);

    if (!tow.discs.empty())
      rho = std::max(rho, roomOf(tow, m_towBand.get(), towAt));
  }

  return rho;
}

void Motions::roomDiscs(bool trailer, std::vector<glm::vec2>& out) const
{
  out.clear();
  const bool towed = trailer && request.vehicle.trailer;
  const std::span<const Box3> laid =
      towed ? std::span(&request.vehicle.trailer->box, 1)
            : std::span<const Box3>(boxes);
  const float least = towed ? request.vehicle.trailer->box.half : inscribed;
  const Pose2 here{};
  RoomShape shape;
  roomShapeOf(laid, std::span(&here, 1), room, shape);

  for (const RoomDisc& d : shape.discs)
    if (d.radius >= least - 1e-4f)
      out.push_back(d.at);
}

void Motions::settleRoom(Pose2 at, float hitch, Walk& w) const
{
  if (w.roomRun <= 0.0f && w.roomHeld <= 0.0f)
    return;

  w.cost += w.roomHeld *
            (1.0f +
             roomCost * roomAt(w.roomFrom, w.roomFromHitch, at, hitch, w.gear));
  w.roomHeld = 0.0f;
  w.roomRun = 0.0f;
}

std::shared_ptr<const std::vector<Space::Overlap>>
Motions::startOf(Pose2 from,
                 float hitch,
                 std::span<const uint64_t> ignore) const
{
  if (m_startKnown && m_startFrom == from && m_startHitch == hitch &&
      std::ranges::equal(m_startIgnore, ignore))
    return m_startIn;

  m_walk->overlapsAt.clear();
  letOffAt(from, hitch, ignore, m_walk->overlapsAt);

  // A replan of a way out from where an earlier plan of it was held keeps
  // the earlier depths, so restarts never add their rounding up.
  if (request.startIn && from == request.from && hitch == request.hitch)
    for (Space::Overlap& now : m_walk->overlapsAt)
      for (const Space::Overlap& held : *request.startIn)
        if (held.id == now.id && held.part == now.part &&
            now.depth <= held.depth + DEEPER)
          now.depth = std::min(now.depth, held.depth);

  m_startFrom = from;
  m_startHitch = hitch;
  m_startIgnore.assign(ignore.begin(), ignore.end());
  m_startKnown = true;
  m_startIn = m_walk->overlapsAt.empty()
                  ? nullptr
                  : std::make_shared<const std::vector<Space::Overlap>>(
                        m_walk->overlapsAt);
  return m_startIn;
}

Motions::Walk Motions::startWalk(Pose2 from, float hitch) const
{
  Walk w;
  w.hitch = hitch;
  w.escape = standsClear(from, hitch) ? 0.0f : ESCAPE_REACH;
  return w;
}

std::optional<Space::Hit>
Motions::touches(Pose2 p,
                 std::optional<float> hitch,
                 std::span<const uint64_t> ignore) const
{
  const auto hitAt = [&](const void* prepared, Pose2 at)
  {
    return ignore.empty() ? space.hit(prepared, at)
                          : space.hitExcept(prepared, at, ignore);
  };

  if (std::optional<Space::Hit> hit = hitAt(probe(false, 0.0f, 0.0f), p))
    return hit;

  if (!request.vehicle.trailer || !hitch)
    return std::nullopt;

  return hitAt(probe(true, 0.0f, 0.0f),
               trailerPose(*request.vehicle.trailer, p, *hitch));
}

bool Motions::walk(Pose2 from,
                   std::span<const Segment> segs,
                   float step,
                   bool check,
                   Walk& w,
                   bool wantHit) const
{
  const bool priced = cost || (room > 0.0f && w.priceRoom);
  Pose2 at = from;

  // Getting out of a touch, the shapes it stands touching where it starts are
  // let off, by escapeStep()'s rule, unless it was given the way's own.
  if (check && w.escape > 0.0f && !w.startIn)
  {
    w.startIn = startOf(from, w.hitch, w.ignore);
    w.cleared = 0;

    if (!w.startIn)
      w.escape = 0.0f;
  }

  for (const Segment& seg : segs)
  {
    if (seg.length <= 0.0f)
      continue;

    if (!mayDrive(seg.gear) || !gearChangeKept(w.gear, seg.gear, w.hitch))
      return false;

    // A stretch ends where the gear changes: its room is read over the way it
    // came.
    if (w.gear != 0 && seg.gear != w.gear)
      settleRoom(at, w.hitch, w);

    startOn(seg, w);
    // Clear of a touch already, the stretch's samples are gathered and looked
    // over at once (clearRange()); getting out of one, pose by pose.
    const bool together = check && w.escape <= 0.0f;
    // Getting out of a touch, depths are judged at each step's end, so it
    // steps at the final check's spacing whatever it was asked: the search
    // judges each step as the final check will.
    const float stride = check && w.escape > 0.0f
                             ? std::min(step, request.tunables.checkStep)
                             : step;
    // Priced once it's found clear, in the same order, a way that touches is
    // never priced. Where it touches is asked for as it goes.
    const bool defer = together && !wantHit && priced;
    const float bend = std::max(std::abs(seg.k0), std::abs(seg.k1));
    TrailerAlong along(towed(), seg, w.hitch);
    const auto kept = [&](float was, float now)
    { return hitchKept(was, now, seg.gear); };
    float ds = 0.0f;
    m_walk->poses.clear();
    m_walk->hitches.clear();
    m_walk->dts.clear();
    m_walk->lengths.clear();

    if (together)
    {
      m_walk->poses.push_back(at);
      m_walk->hitches.push_back(w.hitch);
    }

    const bool stepped = steps(
        at,
        seg,
        stride,
        [&](const Step& s)
        {
          const Pose2 was = at;
          const float hitchWas = w.hitch;
          const std::optional<float> swung = along.to(s.part, s.parts, kept);

          if (!swung)
            return false;

          const float hitchAt = *swung;
          at = s.at;
          ds = s.ds;
          const std::array<Pose2, 2> ends{was, at};
          const std::array<float, 2> hitches{hitchWas, hitchAt};

          if (!defer && !priceSteps(ends,
                                    hitches,
                                    std::span(&s.dt, 1),
                                    std::span(&s.ds, 1),
                                    w.priceRoom,
                                    w))
            return false;

          w.hitch = hitchAt;

          if (together)
          {
            m_walk->poses.push_back(at);
            m_walk->hitches.push_back(w.hitch);
            m_walk->dts.push_back(s.dt);
            m_walk->lengths.push_back(s.ds);
            return true;
          }

          if (!check)
            return true;

          // Out of the touch, or out of reach of the way out, what it
          // touches is named whatever it is, the shapes it started
          // touching among them.
          if (w.escape <= 0.0f)
            return clearBetween(was, at, hitchWas, w.hitch, s.km, w.ignore) ||
                   failed(w, at, wantHit);

          const Escape out = escapeStep(was,
                                        at,
                                        hitchWas,
                                        w.hitch,
                                        s.km,
                                        w.ignore,
                                        *w.startIn,
                                        w.cleared,
                                        wantHit ? &w.hit : nullptr);

          if (out == Escape::Touched)
          {
            w.end = at;
            return false;
          }

          w.escape = out == Escape::Out ? 0.0f : w.escape - s.ds;
          return true;
        });

    if (!stepped)
      return false;

    if (together && !clearRange(m_walk->poses,
                                m_walk->hitches,
                                bend,
                                ds,
                                0,
                                m_walk->poses.size() - 1,
                                w.ignore))
    {
      // Where it touches is the first sample that does, for the debug marker.
      if (!wantHit)
        return false;

      for (std::size_t i = 1; i < m_walk->poses.size(); ++i)
        if (!clearBetween(m_walk->poses[i - 1],
                          m_walk->poses[i],
                          m_walk->hitches[i - 1],
                          m_walk->hitches[i],
                          bend,
                          w.ignore))
          return failed(w, m_walk->poses[i], true);

      return false;
    }

    if (defer && !priceSteps(m_walk->poses,
                             m_walk->hitches,
                             m_walk->dts,
                             m_walk->lengths,
                             w.priceRoom,
                             w))
      return false;
  }

  settleRoom(at, w.hitch, w);
  w.end = at;
  return true;
}

std::vector<std::vector<Segment>>
Motions::words(Pose2 a, Pose2 b, bool cusps) const
{
  WordList list;
  wordsInto(a, b, cusps, list);
  std::vector<std::vector<Segment>> out;
  out.reserve(list.size());

  for (std::size_t i = 0; i < list.size(); ++i)
    out.emplace_back(list.at(i).begin(), list.at(i).end());

  return out;
}

float Motions::wordSeconds(std::span<const Segment> segs) const
{
  const VehicleModel& v = request.vehicle;
  const float cusp =
      std::max(v.shuttleSeconds, 0.0f) + std::max(v.cuspPenalty, 0.0f);
  float c = 0.0f;
  int gear = 0;
  // The least it can be going at the end of the segment before: however it
  // came onto it, a walk's speed only rises there, at the rate it gets up to
  // speed, and drops to no less than the segment's slowest point allows.
  float least = 0.0f;

  for (const Segment& s : segs)
  {
    if (s.length <= 0.0f)
      continue;

    const float dkds = (s.k1 - s.k0) / s.length;
    const float k =
        s.k0 * s.k1 <= 0.0f ? 0.0f : std::min(std::abs(s.k0), std::abs(s.k1));
    const float top = speedFor(s.gear, k, dkds);
    float seconds = s.length / top;

    // At a cusp it brakes to a stand from at least `least`, stands, and gets
    // up to speed again along this segment from the stand.
    if (gear != 0 && gear != s.gear)
    {
      c += cusp + v.standSeconds(least);
      seconds += v.speedUpSeconds(0.0f, s.length, top);
    }

    c += seconds * gearCost(s.gear);
    gear = s.gear;
    const float slowest = std::min(speedFor(s.gear, std::abs(s.k0), dkds),
                                   speedFor(s.gear, std::abs(s.k1), dkds));
    least = std::min(slowest, v.speedAfter(0.0f, s.length));
  }

  return c;
}

void Motions::wordsInto(Pose2 a, Pose2 b, bool cusps, WordList& out) const
{
  out.segs.clear();
  out.order.clear();

  for (std::size_t i = 0; i < levels.size(); ++i)
  {
    Steering::Words w;
    w.forward = mayDrive(1);
    w.reverse = mayDrive(-1);
    w.cusps = cusps && !forwardOnly && i == 0;
    levels[i].paths(a,
                    b,
                    w,
                    [&](std::span<const Segment> p)
                    {
                      out.order.push_back(
                          {.count = static_cast<uint32_t>(p.size()),
                           .estimate = estimate(p),
                           .first = static_cast<uint32_t>(out.segs.size())});
                      out.segs.insert(out.segs.end(), p.begin(), p.end());
                    });
  }

  std::stable_sort(out.order.begin(),
                   out.order.end(),
                   [](const WordList::Entry& x, const WordList::Entry& y)
                   { return x.estimate < y.estimate; });
}

int Motions::barredUnder(Pose2 pose,
                         std::optional<float> hitch,
                         bool& overhung) const
{
  const Frame2 frame = frameOf(pose.heading);
  int barred = 0;

  for (const glm::vec2 p : m_footprint)
    if (!std::isfinite(cellAt(toWorld(pose.position, frame, p))))
      ++barred;

  if (m_cells.overhang > 0.0f)
    for (const glm::vec2 p : m_overhangs)
      if (!std::isfinite(cellAt(toWorld(pose.position, frame, p))))
      {
        overhung = true;
        break;
      }

  if (!hitch || !request.vehicle.trailer)
    return barred;

  const Pose2 towed = trailerPose(*request.vehicle.trailer, pose, *hitch);
  const Frame2 towedFrame = frameOf(towed.heading);

  for (const glm::vec2 p : m_towSamples)
    if (!std::isfinite(cellAt(toWorld(towed.position, towedFrame, p))))
      ++barred;

  return barred;
}

float Motions::cellAt(glm::vec2 point) const
{
  return cellAt(
      glm::ivec2(glm::floor((point - m_cells.origin) / m_cells.cell)));
}

float Motions::cellAt(glm::ivec2 c) const
{
  CellTiles& tiles = m_walk->cells;
  const glm::ivec2 tile =
      glm::ivec2(c.x >> TILE_SHIFT, c.y >> TILE_SHIFT) - tiles.first;

  // A cell outside the plan's area, which only a check far off it reads, is
  // filled on its own.
  if (tile.x < 0 || tile.y < 0 || tile.x >= tiles.across.x ||
      tile.y >= tiles.across.y)
  {
    float f = 1.0f;
    cost->fillCells(c, 1, 1, request.mode, std::span<float>(&f, 1));
    return f;
  }

  int32_t& at = tiles.at[static_cast<std::size_t>(tile.y) *
                             static_cast<std::size_t>(tiles.across.x) +
                         static_cast<std::size_t>(tile.x)];

  if (at < 0)
  {
    at = static_cast<int32_t>(tiles.factors.size());
    tiles.factors.resize(tiles.factors.size() + TILE * TILE, 1.0f);
    cost->fillCells((tile + tiles.first) * TILE,
                    TILE,
                    TILE,
                    request.mode,
                    std::span<float>(tiles.factors.data() + at, TILE * TILE));
  }

  const glm::ivec2 in = c - (tile + tiles.first) * TILE;
  return tiles.factors[static_cast<std::size_t>(at) +
                       static_cast<std::size_t>(in.y * TILE + in.x)];
}

float Motions::discSpacing(float radius, float room)
{
  const float sag = std::min(0.1f * room, radius);
  return std::max(
      2.0f * std::sqrt(radius * radius - (radius - sag) * (radius - sag)),
      0.05f);
}

uint64_t Motions::everyOf(std::span<const Space::Overlap> startIn)
{
  return startIn.size() >= 64 ? ~uint64_t{0}
                              : (uint64_t{1} << startIn.size()) - 1;
}

bool Motions::failed(Walk& w, Pose2 at, bool wantHit) const
{
  w.end = at;

  if (!wantHit)
    return false;

  w.hit = space.hitExcept(probe(false, 0.0f, 0.0f), at, w.ignore);

  if (!w.hit && request.vehicle.trailer)
    w.hit = space.hitExcept(probe(true, 0.0f, 0.0f),
                            trailerPose(*request.vehicle.trailer, at, w.hitch),
                            w.ignore);

  return false;
}

int Motions::letOffIndex(std::span<const Space::Overlap> startIn,
                         uint64_t cleared,
                         const Space::Overlap& shape)
{
  const std::size_t n = std::min<std::size_t>(startIn.size(), 64);

  for (std::size_t i = 0; i < n; ++i)
    if (startIn[i].id == shape.id && startIn[i].part == shape.part)
      return (cleared >> i & 1u) != 0 ? -1 : static_cast<int>(i);

  return -1;
}

void Motions::onceEach(std::vector<Space::Overlap>& overlaps)
{
  std::size_t kept = 0;

  for (std::size_t i = 0; i < overlaps.size(); ++i)
  {
    const Space::Overlap& o = overlaps[i];
    const auto end = overlaps.begin() + static_cast<std::ptrdiff_t>(kept);
    const auto same = std::find_if(overlaps.begin(),
                                   end,
                                   [&](const Space::Overlap& k) {
                                     return k.id == o.id && k.part == o.part;
                                   });

    if (same == end)
      overlaps[kept++] = o;
    else
      same->depth = std::max(same->depth, o.depth);
  }

  overlaps.resize(kept);
}

void Motions::readyRoom() const
{
  // A heading map made on a planning worker reads the room beside the
  // search's own thread.
  std::call_once(m_roomReady,
                 [this]
                 {
                   m_bodyBand = space.prepareClearance(boxes);

                   if (request.vehicle.trailer)
                     m_towBand = space.prepareClearance(
                         std::span(&request.vehicle.trailer->box, 1));

                   // A stretch is settled once it's roomStep long, so it's at
                   // most that and a step: lengths 0 .. that in cells, for each
                   // gear and bend.
                   const float cell = std::max(request.tunables.cell, 0.05f);
                   const auto lengths =
                       static_cast<std::size_t>(std::ceil(
                           (roomStep + request.tunables.checkStep) / cell)) +
                       1;
                   const std::size_t shapes = 2 * lengths * (2 * BEND_BINS + 1);
                   m_sweptBody.resize(shapes);

                   if (request.vehicle.trailer)
                     m_sweptTow.resize(shapes);
                 });
}

void Motions::readyTiles() const
{
  // The tiles cover the plan's area, which no window goes beyond: the space,
  // its start, goals and route, and a grown window's margin round them.
  const float pad =
      (std::max(request.margin, 0.0f) + 2.0f * minRadius + length) *
      std::max(request.tunables.windowGrowth, 1.0f);
  Rect area{request.from.position, request.from.position};

  if (request.space)
    area = request.space->bounds();

  const auto takeIn = [&](glm::vec2 p)
  {
    area.lo = glm::min(area.lo, p);
    area.hi = glm::max(area.hi, p);
  };
  takeIn(request.from.position);

  for (const Goal& g : request.goals)
    takeIn(g.pose.position);

  for (const glm::vec2 p : request.corridor)
    takeIn(p);

  area.lo -= pad;
  area.hi += pad;
  const glm::ivec2 lo(glm::floor((area.lo - m_cells.origin) / m_cells.cell));
  const glm::ivec2 hi(glm::floor((area.hi - m_cells.origin) / m_cells.cell));
  const glm::ivec2 first(lo.x >> TILE_SHIFT, lo.y >> TILE_SHIFT);
  const glm::ivec2 across =
      glm::clamp(glm::ivec2(hi.x >> TILE_SHIFT, hi.y >> TILE_SHIFT) - first + 1,
                 glm::ivec2(0),
                 glm::ivec2(MOST_TILES));
  CellTiles& tiles = m_walk->cells;
  const bool sameLayer = !tiles.layer.expired() &&
                         !tiles.layer.owner_before(request.cost) &&
                         !request.cost.owner_before(tiles.layer);

  // The thread's last tiles are kept when they're of this layer and cover
  // this plan's area too.
  if (sameLayer && tiles.mode == request.mode &&
      glm::all(glm::greaterThanEqual(first, tiles.first)) &&
      glm::all(glm::lessThanEqual(first + across, tiles.first + tiles.across)))
    return;

  tiles.across = across;
  tiles.at.assign(
      static_cast<std::size_t>(across.x) * static_cast<std::size_t>(across.y),
      -1);
  tiles.factors.clear();
  tiles.first = first;
  tiles.layer = request.cost;
  tiles.mode = request.mode;
}

float Motions::roomOf(const RoomShape& shape, const void* band, Pose2 at) const
{
  const Frame2 frame = frameOf(at.heading);
  CheckStats& stats = checkStats();
  ++stats.rooms;
  const float middle =
      space.clearance(band, toWorld(at.position, frame, shape.middle)).solid;

  if (middle - shape.reach >= room)
    return 0.0f;

  // Each disc's and corner's gap is taken to be at least a clearance read
  // anywhere less how far it is from there: one that can't come within the
  // room, or can't be shorter of it than the most found so far, isn't read.
  // That holds where the field is a true distance field, as the middle's
  // early-out above assumes too. A Room field's read may overstate the
  // distance by up to a cell's diagonal, so a member left unread could have
  // read up to that much nearer than its bound: the answer is the one reading
  // every member would give, to the field's own precision.
  const std::size_t discs = shape.discs.size();
  const std::size_t n = discs + shape.corners.size();
  m_walk->roomGaps.resize(n);

  for (std::size_t j = 0; j < n; ++j)
    m_walk->roomGaps[j] = middle - shape.fromMiddle[j];

  m_walk->roomReads.assign(discs, Clearance{.solid = -1.0f});
  float rho = 0.0f;
  const auto read = [&](std::size_t member, glm::vec2 point, std::size_t next)
  {
    ++stats.rooms;
    const Clearance c =
        space.clearance(band, toWorld(at.position, frame, point));
    const float* apart = shape.apart.data() + member * n;

    for (std::size_t k = next; k < n; ++k)
      m_walk->roomGaps[k] = std::max(m_walk->roomGaps[k], c.solid - apart[k]);

    return c;
  };

  for (std::size_t j = 0; j < n; ++j)
  {
    const float least = std::max(m_walk->roomGaps[j], 0.0f);
    const float most = (room - least) / room;

    if (least >= room || most * most <= rho)
      continue;

    if (j < discs)
    {
      m_walk->roomReads[j] = read(j, shape.discs[j].at, j + 1);
      rho =
          std::max(rho, roomShort(m_walk->roomReads[j], shape.discs[j].radius));
      continue;
    }

    // A corner is read with its disc's Voronoi edge.
    const RoomCorner& c = shape.corners[j - discs];
    Clearance& disc = m_walk->roomReads[c.disc];

    if (disc.solid < 0.0f)
    {
      disc = read(c.disc, shape.discs[c.disc].at, j);
      rho = std::max(rho, roomShort(disc, shape.discs[c.disc].radius));
    }

    rho = std::max(rho,
                   roomShort({.solid = read(j, c.at, j + 1).solid,
                              .voronoi = disc.voronoi},
                             0.0f));
  }

  return rho;
}

void Motions::roomShapeOf(std::span<const Box3> boxes,
                          std::span<const Pose2> places,
                          float room,
                          RoomShape& out)
{
  out.discs.clear();
  out.corners.clear();
  out.apart.clear();
  out.fromMiddle.clear();
  out.middle = glm::vec2(0.0f);
  out.reach = 0.0f;
  const auto countOf = [&](const Box3& b)
  {
    const float r = std::max(b.half, 0.0f);
    const float span = b.front - b.back - 2.0f * r;
    return span > 0.0f
               ? static_cast<int>(std::ceil(span / discSpacing(r, room))) + 1
               : 1;
  };
  // Whether a disc, or a point at a radius of 0, lies within a box laid at a
  // pose, `by` metres to spare.
  const auto within =
      [&](Pose2 place, const Box3& b, glm::vec2 p, float r, float by)
  {
    const glm::vec2 c = toLocal(place, p);
    return c.x - r > b.back - by && c.x + r < b.front + by &&
           std::abs(c.y - b.shift) + r < b.half + by;
  };
  std::size_t most = 0;

  for (const Box3& b : boxes)
    most += static_cast<std::size_t>(countOf(b));

  out.discs.reserve(most * places.size());
  out.corners.reserve(4 * boxes.size() * places.size());
  // Each corner's end disc's middle until the discs are all laid.
  std::vector<glm::vec2> ends;
  ends.reserve(out.corners.capacity());
  const float spare = 0.1f * room;

  for (std::size_t pi = 0; pi < places.size(); ++pi)
  {
    const Pose2 place = places[pi];

    for (std::size_t i = 0; i < boxes.size(); ++i)
    {
      const Box3& b = boxes[i];
      const float r = std::max(b.half, 0.0f);
      const int n = countOf(b);

      // A disc within a box laid at a pose before this one, which the shape
      // stands for already, isn't laid again.
      for (int k = 0; k < n; ++k)
      {
        const float x = n == 1 ? 0.5f * (b.back + b.front)
                               : b.back + r +
                                     (b.front - b.back - 2.0f * r) *
                                         static_cast<float>(k) /
                                         static_cast<float>(n - 1);
        const glm::vec2 at = toWorld(place, {x, b.shift});
        bool laid = false;

        for (std::size_t pj = 0; pj < pi && !laid; ++pj)
          for (const Box3& other : boxes)
            laid = laid || within(places[pj], other, at, r, spare);

        if (!laid)
          out.discs.push_back({.at = at, .radius = r});
      }

      // A corner within another of the boxes at this pose, or on or within
      // one at another pose, is left out.
      for (const float side : {-1.0f, 1.0f})
        for (const float x : {b.back, b.front})
        {
          const glm::vec2 at = toWorld(place, {x, b.shift + side * b.half});
          bool inside = false;

          for (std::size_t pj = 0; pj < places.size() && !inside; ++pj)
            for (std::size_t j = 0; j < boxes.size() && !inside; ++j)
              inside =
                  pj == pi
                      ? j != i && within(places[pj], boxes[j], at, 0.0f, -1e-3f)
                      : within(places[pj], boxes[j], at, 0.0f, 1e-3f);

          if (inside)
            continue;

          const float end = x == b.back ? b.back + r : b.front - r;
          const float endDisc = n == 1 ? 0.5f * (b.back + b.front) : end;
          out.corners.push_back({.at = at});
          ends.push_back(toWorld(place, {endDisc, b.shift}));
        }
    }
  }

  if (out.discs.empty())
  {
    out.corners.clear();
    out.apart.clear();
    out.fromMiddle.clear();
    return;
  }

  // Each corner's middle is the laid disc nearest its end disc's.
  for (std::size_t c = 0; c < out.corners.size(); ++c)
  {
    float nearest = INF;

    for (std::size_t d = 0; d < out.discs.size(); ++d)
    {
      const float gap = glm::length(out.discs[d].at - ends[c]);

      if (gap >= nearest)
        continue;

      nearest = gap;
      out.corners[c].disc = static_cast<uint32_t>(d);
    }
  }

  glm::vec2 lo = out.discs.front().at;
  glm::vec2 hi = lo;

  for (const RoomDisc& d : out.discs)
  {
    lo = glm::min(lo, d.at);
    hi = glm::max(hi, d.at);
  }

  out.middle = 0.5f * (lo + hi);

  for (const RoomDisc& d : out.discs)
    out.reach = std::max(out.reach, glm::length(d.at - out.middle) + d.radius);

  for (const RoomCorner& c : out.corners)
    out.reach = std::max(out.reach, glm::length(c.at - out.middle));

  // Each disc and corner's place and radius, for how far apart they are.
  const std::size_t n = out.discs.size() + out.corners.size();
  const auto member = [&](std::size_t j)
  {
    return j < out.discs.size()
               ? out.discs[j]
               : RoomDisc{.at = out.corners[j - out.discs.size()].at};
  };
  out.fromMiddle.resize(n);
  out.apart.resize(n * n);

  for (std::size_t i = 0; i < n; ++i)
  {
    const RoomDisc a = member(i);
    out.fromMiddle[i] = glm::length(a.at - out.middle) + a.radius;

    for (std::size_t j = 0; j < n; ++j)
    {
      const RoomDisc b = member(j);
      out.apart[i * n + j] = glm::length(a.at - b.at) + b.radius;
    }
  }
}

float Motions::roomShort(const Clearance& c, float radius) const
{
  const float gap = std::max(c.solid - radius, 0.0f);

  if (!(gap < room))
    return 0.0f;

  const float edge = std::max(c.voronoi, 0.0f);
  const float offMiddle =
      std::isinf(edge) ? 1.0f : edge / std::max(gap + edge, 1e-6f);
  const float shortfall = (room - gap) / room;
  return offMiddle * shortfall * shortfall;
}

float Motions::startSeconds(const Segment& seg) const
{
  const VehicleModel& v = request.vehicle;
  const float rolling = request.startSpeed;

  if (rolling == 0.0f || (rolling > 0.0f) == (seg.gear > 0))
    return 0.0f;

  return v.reverseSeconds(std::abs(rolling), 0.0f) +
         std::max(v.cuspPenalty, 0.0f);
}

std::tuple<Motions::Look, Motions::Look, float>
Motions::sweepOf(Pose2 a, Pose2 b, float ha, float hb, float k) const
{
  const float ds = glm::length(b.position - a.position);
  const float turn = std::abs(math::wrapAngle(b.heading - a.heading));
  const Pose2 m{0.5f * (a.position + b.position),
                a.heading + 0.5f * math::wrapAngle(b.heading - a.heading)};
  const float hm = ha + 0.5f * math::wrapAngle(hb - ha);
  const float bow = 0.125f * ds * ds * std::abs(k);
  const Look body{
      .at = m,
      .probe = probe(
          false, 0.5f * ds + 0.5f * turn * reachY, 0.5f * turn * reachX + bow)};

  if (!request.vehicle.trailer)
    return {body, Look{}, hm};

  const Towed& t = *request.vehicle.trailer;
  const Pose2 ta = trailerPose(t, a, ha);
  const Pose2 tb = trailerPose(t, b, hb);
  const float tds = glm::length(tb.position - ta.position);
  const float tturn = std::abs(math::wrapAngle(tb.heading - ta.heading));
  const Look tow{.at = trailerPose(t, m, hm),
                 .probe = probe(true,
                                0.5f * tds + 0.5f * tturn * towY,
                                0.5f * tturn * towX + 0.125f * tds * tturn)};
  return {body, tow, hm};
}

bool Motions::sweptOverlaps(Pose2 a,
                            Pose2 b,
                            float ha,
                            float hb,
                            float k,
                            std::span<const uint64_t> ignore,
                            std::span<const Space::Overlap> startIn,
                            uint64_t cleared,
                            std::vector<Space::Overlap>& out,
                            int depth,
                            std::optional<Space::Hit>* touched) const
{
  const auto [body, tow, hm] = sweepOf(a, b, ha, hb, k);
  const bool covered = body.probe && (!request.vehicle.trailer || tow.probe);
  const bool finest =
      depth >= 4 || glm::length(b.position - a.position) < 0.02f;
  const std::size_t first = out.size();

  if (covered)
  {
    space.overlaps(body.probe, body.at, ignore, out);

    if (request.vehicle.trailer)
      space.overlaps(tow.probe, tow.at, ignore, out);

    const auto stranger =
        std::find_if(out.begin() + static_cast<std::ptrdiff_t>(first),
                     out.end(),
                     [&](const Space::Overlap& o)
                     { return letOffIndex(startIn, cleared, o) < 0; });

    if (stranger == out.end())
      return true;

    if (finest)
    {
      if (touched)
        *touched = Space::Hit{.id = stranger->id, .point = stranger->point};

      return false;
    }
  }
  else if (finest)
    return false;

  // As clearBetween() looks, a look that touched what isn't let off is looked
  // over in halves, down to a couple of centimetres, where its touches stand.
  out.resize(first);
  return sweptOverlaps(a,
                       body.at,
                       ha,
                       hm,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched) &&
         sweptOverlaps(body.at,
                       b,
                       hm,
                       hb,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched);
}

const Motions::RoomShape&
Motions::sweptRoom(bool trailer, Pose2 from, Pose2 to, int gear) const
{
  const float cell = std::max(request.tunables.cell, 0.05f);
  const float bin = 1.0f / (std::max(minRadius, 0.01f) * BEND_BINS);
  const float chord = glm::length(from.position - to.position);
  const float turn = math::wrapAngle(from.heading - to.heading);
  const float half = 0.5f * std::abs(turn);
  const float run = half > 1e-4f ? chord * half / std::sin(half) : chord;
  // Back from its end along the arc, in the other gear, its heading turns by
  // -gear k run.
  const float k = run > 1e-4f ? -turn / (static_cast<float>(gear) * run) : 0.0f;
  const int bend =
      std::clamp(static_cast<int>(std::lround(k / bin)), -BEND_BINS, BEND_BINS);
  std::vector<std::optional<RoomShape>>& shapes =
      trailer ? m_sweptTow : m_sweptBody;
  const std::size_t bends = 2 * BEND_BINS + 1;
  const std::size_t lengths = shapes.size() / (2 * bends);
  const std::size_t n = std::min(
      static_cast<std::size_t>(std::max(std::ceil(run / cell - 1e-3f), 0.0f)),
      lengths - 1);
  std::optional<RoomShape>& shape =
      shapes[((gear < 0 ? lengths : 0) + n) * bends +
             static_cast<std::size_t>(bend + BEND_BINS)];

  if (shape)
    return *shape;

  // The poses laid back along the arc, so close that no point of the boxes
  // moves further between two than the discs are apart.
  const std::span<const Box3> laid =
      trailer ? std::span(&request.vehicle.trailer->box, 1) : boxes;
  const float by = cell * static_cast<float>(n);
  const float kb = bin * static_cast<float>(bend);
  float reach = 0.0f;
  float spacing = INF;

  for (const Box3& b : laid)
  {
    reach = std::max(reach,
                     glm::length(glm::vec2(std::max(-b.back, b.front),
                                           b.half + std::abs(b.shift))));
    spacing = std::min(spacing, discSpacing(std::max(b.half, 0.0f), room));
  }

  const float stepBy =
      std::isfinite(spacing) ? spacing / (1.0f + std::abs(kb) * reach) : by;
  const int steps =
      by > 0.0f ? std::max(1, static_cast<int>(std::ceil(by / stepBy - 1e-4f)))
                : 0;
  std::vector<Pose2> places;
  places.reserve(static_cast<std::size_t>(steps) + 1);

  for (int i = 0; i <= steps; ++i)
  {
    const float s = steps > 0
                        ? by * static_cast<float>(i) / static_cast<float>(steps)
                        : 0.0f;
    places.push_back(advance(Pose2{}, {-gear, s, kb, kb}, s));
  }

  shape.emplace();
  roomShapeOf(laid, places, room, *shape);
  m_walk->roomReads.reserve(shape->discs.size());
  m_walk->roomGaps.reserve(shape->discs.size() + shape->corners.size());
  return *shape;
}

int Motions::wayBarred() const
{
  if (!m_wayBarred)
  {
    bool overhung = false;
    m_wayBarred = barredUnder(wayFrom, wayHitch, overhung);
  }

  return *m_wayBarred;
}

} // namespace sfs::nav::vehicle
