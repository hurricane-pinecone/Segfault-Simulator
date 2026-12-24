#include "engine/runtime/navigation/vehicle/rig.h"

#include "engine/core/math/angles.h"
#include "engine/core/util/stopwatch.h"
#include "engine/core/util/threadSpares.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_int4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * Metres deeper into a let-off shape than where the way started that a step
 * may end and still count as no closer: the depth's rounding, so a way sliding
 * along what it stands against isn't refused for a hair. It's measured from
 * the start's depth, never added up step by step (RigCheck::escapeStep()).
 */
constexpr float DEEPER = 1e-3f;

/** Metres a step getting out of a touch is at most, as its depths are judged at
 * its end. */
constexpr float ESCAPE_STEP = 0.3f;

/**
 * Metres a cost layer's cell is shrunk by each side when a footprint is laid
 * over it, so a side along the cell's edge doesn't count as over it.
 */
constexpr float CELL_EDGE = 1e-4f;

/** Metres of motion below which a look that touches is a touch. */
constexpr float FINEST = 0.02f;

/** How many times a look over a motion is halved, at most. */
constexpr int MOST_HALVINGS = 6;

/** The most tiles a side of groundAt()'s tile directory holds. */
constexpr int MOST_TILES = 4096;

/** The ground's price never reached: barred. */
constexpr float NEVER = std::numeric_limits<float>::infinity();

/** The scratches a thread keeps for its next RigCheck. */
constexpr std::size_t SCRATCH_SPARES = 4;

/**
 * How many of a cost layer's cells a side of one of groundAt()'s tiles holds,
 * as a power of two.
 */
constexpr int TILE_SHIFT = 5;

/** How many of a cost layer's cells a side of a tile holds. */
constexpr int TILE = 1 << TILE_SHIFT;

/** A tile's barred cells' bounds when none is barred: the least past the most.
 */
constexpr glm::ivec4 NONE_BARRED{std::numeric_limits<int>::max(),
                                 std::numeric_limits<int>::max(),
                                 std::numeric_limits<int>::min(),
                                 std::numeric_limits<int>::min()};

} // namespace

RigCheck::RigCheck(const PlanRequest& request)
    : cost(request.cost.get()), map(request.map.get()),
      overlay(request.overlay.get()), request(request),
      m_scratch(ThreadSpares<Scratch, SCRATCH_SPARES>::take())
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

  costs = searchCosts(v, request.tunables);
  m_body = checkBodyOf(boxes, CONTACT_TOLERANCE);

  if (v.wheels)
  {
    m_body.span.back = v.wheels->back;
    m_body.span.front = v.wheels->front;
    m_body.span.half = v.wheels->half;
  }

  circumscribed = m_body.reach;
  top = m_body.top;

  const BoxBounds all = boundsOf(boxes);
  reachX = std::max({0.0f, -all.back, all.front});
  reachY = all.half;
  const float nose = std::max(0.0f, all.front);
  float tail = std::max(0.0f, -all.back);

  if (v.trailer)
  {
    const Towed& t = *v.trailer;
    const BoxBounds towed = boundsOf(t.boxes);
    m_trailer = checkBodyOf(t.boxes, CONTACT_TOLERANCE);
    m_towX = std::max(-towed.back, towed.front);
    m_towY = towed.half;
    tail =
        std::max(tail, t.hitchBehind + t.drawbar - std::min(towed.back, 0.0f));
    top = std::max(top, m_trailer->top);
  }

  length = nose + tail;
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
  m_priceStep = std::clamp(request.tunables.cell, 0.1f, 1.0f);
  m_room = std::max(request.tunables.room, 0.0f);

  // The inflation by clearance, 1 at contact and falling off exponentially
  // to the room's edge (Nav2's cost look-up table).
  const float scaling = std::max(request.tunables.costScaling, 0.0f);

  for (std::size_t i = 0; i < m_inflation.size(); ++i)
  {
    const float c = m_room * static_cast<float>(i) /
                    static_cast<float>(m_inflation.size() - 1);
    m_inflation[i] = std::exp(-scaling * c);
  }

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
    for (const Box3& box : v.trailer->boxes)
    {
      const std::array<glm::vec2, GROUND_SAMPLES> samples = groundSamples(box);
      m_towSamples.insert(m_towSamples.end(), samples.begin(), samples.end());
    }
}

RigCheck::~RigCheck()
{
  ThreadSpares<Scratch, SCRATCH_SPARES>::give(std::move(m_scratch));
}

float RigCheck::clearance(Pose2 pose, float hitch) const
{
  const Obstacles obstacles = obstaclesOf({});
  const Ground* ground = map ? map->ground() : nullptr;
  const float body =
      broadClearance(m_body,
                     pose,
                     leanOf(m_body, stanceOf(pose, m_body.span, ground)),
                     0.0f,
                     obstacles);

  if (!m_trailer)
    return body;

  const Pose2 at = trailerPose(*towed(), pose, hitch);
  return std::min(
      body,
      broadClearance(*m_trailer,
                     at,
                     leanOf(*m_trailer, stanceOf(at, m_trailer->span, ground)),
                     0.0f,
                     obstacles));
}

bool RigCheck::clearBetween(Pose2 a,
                            Pose2 b,
                            float ha,
                            float hb,
                            float k,
                            std::span<const uint64_t> ignore) const
{
  return !sweptHit(a, b, ha, hb, k, ignore, 0);
}

RigCheck::Escape RigCheck::escapeStep(Pose2 a,
                                      Pose2 b,
                                      float ha,
                                      float hb,
                                      float k,
                                      std::span<const uint64_t> ignore,
                                      std::span<const Overlap> startIn,
                                      uint64_t& cleared,
                                      std::optional<Hit>* touched) const
{
  std::vector<Overlap>& swept = m_scratch->swept;
  swept.clear();

  if (!sweptOverlaps(
          a, b, ha, hb, k, ignore, startIn, cleared, swept, 0, touched))
    return Escape::Touched;

  if (swept.empty())
  {
    cleared = everyOf(startIn);
    return Escape::Out;
  }

  // Each shape it touches where the step ends is judged exactly there, by how
  // deep it stands in it against how deep it stood where the way started: the
  // look over the motion is grown past both ends, deeper than either.
  std::vector<Overlap>& at = m_scratch->overlapsAt;
  letOffAt(b, hb, ignore, at);

  for (const Overlap& now : at)
  {
    const int i = letOffIndex(startIn, cleared, now);

    if (i < 0 ||
        now.depth > startIn[static_cast<std::size_t>(i)].depth + DEEPER)
    {
      if (touched)
        *touched = Hit{.id = now.id, .part = now.part, .point = now.point};

      return Escape::Touched;
    }
  }

  uint64_t still = 0;

  for (const Overlap& shape : swept)
  {
    const int i = letOffIndex(startIn, cleared, shape);

    if (i >= 0)
      still |= uint64_t{1} << i;
  }

  cleared |= everyOf(startIn) & ~still;
  return Escape::Within;
}

float RigCheck::groundAt(Pose2 pose, std::optional<float> hitch) const
{
  return groundOver(pose, pose, hitch, hitch, 0.0f);
}

void RigCheck::groundBounds(glm::vec2 origin,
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
      float least = NEVER;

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
      bound = escapes ? bound + m_cells.escape : NEVER;
    }
}

float RigCheck::inflationAt(Pose2 pose, float hitch) const
{
  if (m_room <= 0.0f || (!map && (!overlay || overlay->empty())))
    return 0.0f;

  const float body = inflationOf(m_body, pose);

  if (!m_trailer)
    return body;

  return std::max(
      body, inflationOf(*m_trailer, trailerPose(*towed(), pose, hitch)));
}

void RigCheck::letOffAt(Pose2 p,
                        float hitch,
                        std::span<const uint64_t> ignore,
                        std::vector<Overlap>& out) const
{
  out.clear();
  const Obstacles obstacles = obstaclesOf(ignore);
  const Ground* ground = map ? map->ground() : nullptr;
  const auto overlapsOf = [&](const CheckBody& body, Pose2 at)
  {
    const Stance stance = stanceOf(at, body.span, ground);
    const uint64_t near =
        nearBoxes(body, at, leanOf(body, stance), 0.0f, obstacles);

    if (near != 0)
      exactOverlaps(body, near, stance, glm::vec2(0.0f), obstacles, out);
  };
  overlapsOf(m_body, p);

  if (m_trailer)
    overlapsOf(*m_trailer, trailerPose(*towed(), p, hitch));
}

std::shared_ptr<const std::vector<Overlap>>
RigCheck::startOf(Pose2 from,
                  float hitch,
                  std::span<const uint64_t> ignore) const
{
  if (m_startKnown && m_startFrom == from && m_startHitch == hitch &&
      std::ranges::equal(m_startIgnore, ignore))
    return m_startIn;

  std::vector<Overlap>& at = m_scratch->overlapsAt;
  letOffAt(from, hitch, ignore, at);

  // A replan of a way out from where an earlier plan of it was held keeps
  // the earlier depths, so restarts never add their rounding up.
  if (request.startIn && from == request.from && hitch == request.hitch)
    for (Overlap& now : at)
      for (const Overlap& held : *request.startIn)
        if (held.id == now.id && held.part == now.part &&
            now.depth <= held.depth + DEEPER)
          now.depth = std::min(now.depth, held.depth);

  m_startFrom = from;
  m_startHitch = hitch;
  m_startIgnore.assign(ignore.begin(), ignore.end());
  m_startKnown = true;
  m_startIn =
      at.empty() ? nullptr : std::make_shared<const std::vector<Overlap>>(at);
  return m_startIn;
}

RigCheck::Walk RigCheck::startWalk(Pose2 from, float hitch) const
{
  Walk w;
  w.end = from;
  w.hitch = hitch;
  w.escape = touches(from, hitch) ? ESCAPE_REACH : 0.0f;
  return w;
}

float RigCheck::sweptWidth(float k) const
{
  const float radius = 1.0f / std::max(std::abs(k), 1e-4f);
  const Towed* t = towed();
  float widest = 0.0f;

  // Each body's boxes in its own frame, the turn's centre `centre` metres to
  // its left: the rig's about its reference point, the trailer's about its
  // axle, which, settled, runs round a circle the drawbar is tangent to.
  for (const float side : {1.0f, -1.0f})
  {
    float nearest = FOREVER;
    float furthest = 0.0f;
    const auto sweep = [&](const Box3& box, float centre)
    {
      const float lo = side * box.shift - box.half;
      const float hi = side * box.shift + box.half;
      const float along = std::max({box.back, -box.front, 0.0f});
      const float across =
          std::max(centre - hi, 0.0f) + std::max(lo - centre, 0.0f);
      nearest = std::min(nearest, std::hypot(along, across));

      for (const float x : {box.back, box.front})
        for (const float y : {lo, hi})
          furthest = std::max(furthest, std::hypot(x, centre - y));
    };

    for (const Box3& box : boxes)
      sweep(box, radius);

    if (t)
    {
      const float hitch = std::hypot(radius, t->hitchBehind);
      const float axle =
          std::sqrt(std::max(hitch * hitch - t->drawbar * t->drawbar, 0.0f));

      for (const Box3& box : t->boxes)
        sweep(box, axle);
    }

    widest = std::max(widest, furthest - nearest);
  }

  return widest;
}

std::optional<Hit> RigCheck::touches(Pose2 p,
                                     std::optional<float> hitch,
                                     std::span<const uint64_t> ignore) const
{
  const Obstacles obstacles = obstaclesOf(ignore);
  const Ground* ground = map ? map->ground() : nullptr;

  if (std::optional<Hit> hit =
          hitAt(m_body, p, ground, glm::vec2(0.0f), obstacles))
    return hit;

  if (!m_trailer || !hitch)
    return std::nullopt;

  return hitAt(*m_trailer,
               trailerPose(*towed(), p, *hitch),
               ground,
               glm::vec2(0.0f),
               obstacles);
}

const Towed* RigCheck::towed() const
{
  return request.vehicle.trailer ? &*request.vehicle.trailer : nullptr;
}

bool RigCheck::walk(Pose2 from,
                    std::span<const Segment> segs,
                    bool check,
                    Walk& w,
                    bool wantHit) const
{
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

  // Metres any point of the rig may still travel before the broad phase must
  // look again: the conservative step past the last look's clearance.
  float open = 0.0f;

  for (const Segment& seg : segs)
  {
    if (seg.length <= 0.0f)
      continue;

    if (!mayDrive(seg.gear) || !gearChangeKept(w.gear, seg.gear, w.hitch))
    {
      w.end = at;
      return false;
    }

    // A change of direction costs its shuttle, as does setting off the other
    // way from a roll.
    const bool rollingBack = w.gear == 0 && request.startSpeed != 0.0f &&
                             (request.startSpeed > 0.0f) != (seg.gear > 0);

    if ((w.gear != 0 && seg.gear != w.gear) || rollingBack)
      w.cost += costs.cuspMetres;

    w.gear = seg.gear;
    const float bend = std::max(std::abs(seg.k0), std::abs(seg.k1));
    // How fast the trailer's angle can change a metre (hitchStep()), so how
    // far off straight it can swing within a step.
    const float swingRate =
        towed()
            ? bend * (1.0f + towed()->hitchBehind /
                                 std::max(towed()->drawbar, LEAST_DRAWBAR)) +
                  1.0f / std::max(towed()->drawbar, LEAST_DRAWBAR)
            : 0.0f;
    const float stride = check && w.escape > 0.0f
                             ? std::min(m_priceStep, ESCAPE_STEP)
                             : m_priceStep;
    TrailerAlong along(towed(), seg, w.hitch);
    const auto kept = [&](float was, float now)
    { return hitchKept(was, now, seg.gear); };
    const Pose2 segStart = at;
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
          {
            w.end = s.at;
            return false;
          }

          at = s.at;
          w.hitch = *swung;

          if (check && w.escape > 0.0f)
          {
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
          }
          else if (check)
          {
            // Off straight within the step, the trailer swings at most half
            // its rate's reach past the mean of its two ends.
            const float swing = 0.5f * (std::abs(hitchWas) + std::abs(w.hitch) +
                                        swingRate * s.ds);
            open -= s.ds * travelPerMetre(bend, swing);

            // Out of the touch, or out of reach of the way
            // out, what it touches is named whatever it is,
            // the shapes it started touching among them.
            if (open < 0.0f)
            {
              if (!clearBetween(was, at, hitchWas, w.hitch, s.km, w.ignore))
                return failed(w, was, at, hitchWas, s.km, wantHit);

              open = openAround(at, w.hitch);
            }
          }

          const float ground = groundOver(was, at, hitchWas, w.hitch, s.km);

          if (!std::isfinite(ground))
          {
            w.end = at;
            return false;
          }

          const float inflation = inflationAt(at, w.hitch);
          w.cost += stepCost(s.ds, s.km, seg.gear, ground, inflation);
          w.room += s.ds * inflation;
          return true;
        });

    if (!stepped)
      return false;

    // Its end exactly where the segment ends (endOf()), as the path is laid:
    // step after step, a float's rounding drifts millimetres over a long
    // straight, and the next segment is laid from the exact end.
    at = advance(segStart, seg, seg.length);
  }

  w.end = at;
  return true;
}

bool RigCheck::barredIn(const Footprint& f) const
{
  const Frame2 frame = frameOf(f.heading);
  const glm::vec2 reach =
      glm::abs(frame.forward) * f.half.x + glm::abs(frame.left) * f.half.y;
  const float cell = m_cells.cell;
  const glm::ivec2 lo(glm::floor((f.centre - reach - m_cells.origin) / cell));
  const glm::ivec2 hi(glm::floor((f.centre + reach - m_cells.origin) / cell));

  // The cells in range meet the footprint's bounds, so only its own two axes
  // can part one from it (the separating axis test).
  const float half = 0.5f * cell - CELL_EDGE;
  const float along =
      f.half.x + half * (std::abs(frame.forward.x) + std::abs(frame.forward.y));
  const float side =
      f.half.y + half * (std::abs(frame.left.x) + std::abs(frame.left.y));
  const auto meets = [&](glm::ivec2 c)
  {
    const glm::vec2 d =
        m_cells.origin + (glm::vec2(c) + 0.5f) * cell - f.centre;
    return std::abs(glm::dot(d, frame.forward)) < along &&
           std::abs(glm::dot(d, frame.left)) < side;
  };
  const CellTiles& tiles = m_scratch->cells;

  for (int ty = lo.y >> TILE_SHIFT; ty <= hi.y >> TILE_SHIFT; ++ty)
    for (int tx = lo.x >> TILE_SHIFT; tx <= hi.x >> TILE_SHIFT; ++tx)
    {
      const glm::ivec2 tile(tx, ty);
      glm::ivec2 from = glm::max(lo, tile * TILE);
      glm::ivec2 to = glm::min(hi, (tile + 1) * TILE - 1);
      const int32_t slot = tileAt(tile);

      // A cell outside the plan's area, which only a check far off it
      // reads, is read on its own.
      if (slot < 0)
      {
        for (int y = from.y; y <= to.y; ++y)
          for (int x = from.x; x <= to.x; ++x)
            if (!std::isfinite(cellAt(glm::ivec2(x, y))) && meets({x, y}))
              return true;

        continue;
      }

      // Only the cells within the bounds of the tile's barred ones are
      // looked at, read straight from the tile.
      const std::size_t s = static_cast<std::size_t>(slot);
      const glm::ivec4 barred = tiles.barred[s];
      from = glm::max(from, glm::ivec2(barred.x, barred.y));
      to = glm::min(to, glm::ivec2(barred.z, barred.w));
      const float* cells =
          tiles.factors.data() + static_cast<std::size_t>(tiles.at[s]);

      for (int y = from.y; y <= to.y; ++y)
        for (int x = from.x; x <= to.x; ++x)
        {
          const glm::ivec2 in = glm::ivec2(x, y) - tile * TILE;

          if (!std::isfinite(cells[in.y * TILE + in.x]) && meets({x, y}))
            return true;
        }
    }

  return false;
}

int RigCheck::barredUnder(Pose2 pose, std::optional<float> hitch) const
{
  const Frame2 frame = frameOf(pose.heading);
  int barred = 0;

  for (const glm::vec2 p : m_footprint)
    if (!std::isfinite(cellAt(toWorld(pose.position, frame, p))))
      ++barred;

  if (!hitch || !towed())
    return barred;

  const Pose2 trailer = trailerPose(*towed(), pose, *hitch);
  const Frame2 trailerFrame = frameOf(trailer.heading);

  for (const glm::vec2 p : m_towSamples)
    if (!std::isfinite(cellAt(toWorld(trailer.position, trailerFrame, p))))
      ++barred;

  return barred;
}

float RigCheck::cellAt(glm::vec2 point) const
{
  return cellAt(
      glm::ivec2(glm::floor((point - m_cells.origin) / m_cells.cell)));
}

float RigCheck::cellAt(glm::ivec2 c) const
{
  const CellTiles& tiles = m_scratch->cells;
  const glm::ivec2 tile(c.x >> TILE_SHIFT, c.y >> TILE_SHIFT);
  const int32_t slot = tileAt(tile);

  // A cell outside the plan's area, which only a check far off it reads, is
  // filled on its own.
  if (slot < 0)
  {
    float f = 1.0f;
    cost->fillCells(c, 1, 1, request.mode, std::span<float>(&f, 1));
    return f;
  }

  const glm::ivec2 in = c - tile * TILE;
  return tiles.factors[static_cast<std::size_t>(
                           tiles.at[static_cast<std::size_t>(slot)]) +
                       static_cast<std::size_t>(in.y * TILE + in.x)];
}

uint64_t RigCheck::everyOf(std::span<const Overlap> startIn)
{
  return startIn.size() >= 64 ? ~uint64_t{0}
                              : (uint64_t{1} << startIn.size()) - 1;
}

bool RigCheck::failed(Walk& w,
                      Pose2 was,
                      Pose2 at,
                      float hitchWas,
                      float k,
                      bool wantHit) const
{
  w.end = at;

  if (!wantHit)
    return false;

  // Where it touches: at the step's end, or, touched only on the way there,
  // somewhere over the step.
  w.hit = touches(at, w.hitch, w.ignore);

  if (!w.hit)
    w.hit = sweptHit(was, at, hitchWas, w.hitch, k, w.ignore, 0);

  return false;
}

float RigCheck::groundOver(Pose2 a,
                           Pose2 b,
                           std::optional<float> ha,
                           std::optional<float> hb,
                           float k) const
{
  if (!cost)
    return 1.0f;

  // One call in 8 is timed and counted for 8, as reading the clock twice a
  // call costs about as much as a cheap price.
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.costMs, stats.costs++);
  const float f = cost->factor(b, request.mode);

  if (m_cells.cell <= 0.0f || !std::isfinite(f))
    return f;

  const float here = cellAt(b.position);

  if (!m_cells.barring)
    return f * here;

  float extra = overhangsOver(b) ? m_cells.overhang : 0.0f;
  const bool escaping =
      m_cells.escape > 0.0f &&
      glm::length(b.position - wayFrom.position) <= ESCAPE_REACH && wayOver();

  // Away from a start over barred cells, the whole footprint swept over the
  // motion keeps off them, as the check keeps it off solids.
  if (!escaping)
  {
    if (!std::isfinite(here) || sweptBarred(a, b, ha, hb, k, 0))
      return NEVER;

    return f * here + extra;
  }

  // A footprint over barred cells is let off them only getting off what it
  // started over: near where its way starts and over no more of them, paying
  // the escape price while it's over any still.
  const int barred = barredUnder(b, hb);

  if (barred > wayBarred())
    return NEVER;

  if (barred > 0 || sweptBarred(b, b, hb, hb, 0.0f, 0))
    extra += m_cells.escape;

  const float ground = std::isfinite(here) ? here : 1.0f;
  return f * ground + extra;
}

float RigCheck::inflationOf(const CheckBody& body, Pose2 pose) const
{
  const Frame2 frame = frameOf(pose.heading);
  const bool others = overlay && !overlay->empty();
  const auto distanceAt = [&](glm::vec2 at, float most)
  {
    float d = map ? map->distance(at) : DISTANCE_MOST;

    if (others)
      d = std::min(d, overlay->distance(at, std::min(d, most)));

    return d;
  };

  // A body whose whole circle has room enough pays nothing.
  const float round = body.coverRadius + m_room;

  if (distanceAt(toWorld(pose.position, frame, body.coverCentre), round) >=
      round)
    return 0.0f;

  float most = 0.0f;
  const float last = static_cast<float>(m_inflation.size() - 1);

  for (const CoverDisc& disc : body.discs)
  {
    const float c = distanceAt(toWorld(pose.position, frame, disc.centre),
                               disc.radius + m_room) -
                    disc.radius;

    if (c >= m_room)
      continue;

    if (c <= 0.0f)
      return 1.0f;

    most = std::max(
        most, m_inflation[static_cast<std::size_t>(c / m_room * last)]);
  }

  return most;
}

int RigCheck::letOffIndex(std::span<const Overlap> startIn,
                          uint64_t cleared,
                          const Overlap& shape)
{
  const std::size_t n = std::min<std::size_t>(startIn.size(), 64);

  for (std::size_t i = 0; i < n; ++i)
    if (startIn[i].id == shape.id && startIn[i].part == shape.part)
      return (cleared >> i & 1u) != 0 ? -1 : static_cast<int>(i);

  return -1;
}

RigCheck::Look
RigCheck::lookOf(Pose2 a, Pose2 b, float ha, float hb, float k) const
{
  Look look;
  look.ds = glm::length(b.position - a.position);
  look.middle = {0.5f * (a.position + b.position),
                 a.heading + 0.5f * math::wrapAngle(b.heading - a.heading)};
  look.hitch = ha + 0.5f * math::wrapAngle(hb - ha);
  // Every point of a body is within half the most it moves of where it stands
  // at the motion's middle: along it by half the motion and the turn's swing,
  // and sideways by the turn's swing and the arc's bow off its chord.
  look.swell =
      swellOf(a, b, reachX, reachY, 0.125f * look.ds * look.ds * std::abs(k));

  if (!m_trailer)
    return look;

  const Towed& t = *towed();
  const Pose2 ta = trailerPose(t, a, ha);
  const Pose2 tb = trailerPose(t, b, hb);
  const float tds = glm::length(tb.position - ta.position);
  const float tturn = std::abs(math::wrapAngle(tb.heading - ta.heading));
  look.trailer = trailerPose(t, look.middle, look.hitch);
  look.trailerSwell = swellOf(ta, tb, m_towX, m_towY, 0.125f * tds * tturn);
  return look;
}

Obstacles RigCheck::obstaclesOf(std::span<const uint64_t> ignore) const
{
  return {.ignore = ignore, .map = map, .overlay = overlay};
}

float RigCheck::openAround(Pose2 pose, float hitch) const
{
  const Ground* ground = map ? map->ground() : nullptr;
  const bool others = overlay && !overlay->empty();

  if (!map && !others)
    return std::numeric_limits<float>::infinity();

  const auto openOf = [&](const CheckBody& body, Pose2 at)
  {
    // The ground's tilt over everywhere the run could take it: the most it
    // could lean the body anywhere along it.
    Stance leaning;

    if (ground)
    {
      const float reach = stanceReach(body.span) + DISTANCE_MOST;
      const Tilt tilt =
          tiltIn(ground->reliefIn({at.position - reach, at.position + reach}),
                 body.span);
      leaning.pitch = tilt.pitch;
      leaning.roll = tilt.roll;
    }

    const glm::vec2 middle =
        toWorld(at.position, frameOf(at.heading), body.coverCentre);
    const float lean = leanOf(body, leaning);
    float d = map ? std::min(map->clearance(middle),
                             map->overheadClearance(middle, body.top + lean))
                  : DISTANCE_MOST;

    if (others)
      d = std::min(d, overlay->distance(middle, std::max(d, 0.0f)));

    return d - body.coverRadius - lean;
  };
  const float body = openOf(m_body, pose);

  if (!m_trailer)
    return body;

  return std::min(body, openOf(*m_trailer, trailerPose(*towed(), pose, hitch)));
}

bool RigCheck::overhangsOver(Pose2 pose) const
{
  if (m_cells.overhang <= 0.0f)
    return false;

  const Frame2 frame = frameOf(pose.heading);
  return std::ranges::any_of(
      m_overhangs,
      [&](glm::vec2 p)
      { return !std::isfinite(cellAt(toWorld(pose.position, frame, p))); });
}

void RigCheck::readyTiles() const
{
  // The tiles cover the plan's area, which no search goes beyond: the
  // costmap, its start and goals, and four turning radii and the rig round
  // them.
  const float pad = 4.0f * minRadius + length;
  Rect area{request.from.position, request.from.position};
  const auto takeIn = [&](glm::vec2 p)
  {
    area.lo = glm::min(area.lo, p);
    area.hi = glm::max(area.hi, p);
  };

  if (map && map->bounds().lo.x <= map->bounds().hi.x)
  {
    takeIn(map->bounds().lo);
    takeIn(map->bounds().hi);
  }

  for (const Goal& g : request.goals)
    takeIn(g.pose.position);

  area.lo -= pad;
  area.hi += pad;
  const glm::ivec2 lo(glm::floor((area.lo - m_cells.origin) / m_cells.cell));
  const glm::ivec2 hi(glm::floor((area.hi - m_cells.origin) / m_cells.cell));
  const glm::ivec2 first(lo.x >> TILE_SHIFT, lo.y >> TILE_SHIFT);
  const glm::ivec2 across =
      glm::clamp(glm::ivec2(hi.x >> TILE_SHIFT, hi.y >> TILE_SHIFT) - first + 1,
                 glm::ivec2(0),
                 glm::ivec2(MOST_TILES));
  CellTiles& tiles = m_scratch->cells;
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
  const std::size_t count =
      static_cast<std::size_t>(across.x) * static_cast<std::size_t>(across.y);
  tiles.at.assign(count, -1);
  tiles.barred.assign(count, NONE_BARRED);
  tiles.factors.clear();
  tiles.first = first;
  tiles.layer = request.cost;
  tiles.mode = request.mode;
}

glm::vec2
RigCheck::swellOf(Pose2 a, Pose2 b, float reachX, float reachY, float bow)
{
  const float turn = std::abs(math::wrapAngle(b.heading - a.heading));
  const float mid = a.heading + 0.5f * math::wrapAngle(b.heading - a.heading);
  const glm::vec2 along{std::cos(mid), std::sin(mid)};
  const glm::vec2 d = b.position - a.position;
  return {0.5f * std::abs(glm::dot(d, along)) + 0.5f * turn * reachY,
          0.5f * std::abs(along.x * d.y - along.y * d.x) +
              0.5f * turn * reachX + bow};
}

bool RigCheck::sweptBarred(Pose2 a,
                           Pose2 b,
                           std::optional<float> ha,
                           std::optional<float> hb,
                           float k,
                           int depth) const
{
  const bool trailer = m_trailer && ha && hb;
  const Look look = lookOf(a, b, ha.value_or(0.0f), hb.value_or(0.0f), k);
  bool over = false;

  // An overhanging box reaches over barred cells at its price
  // (overhangsOver()).
  for (std::size_t i = 0; i < boxes.size() && !over; ++i)
  {
    if (i < 64 && ((request.overhangs >> i) & 1u) != 0)
      continue;

    Footprint f = footprintOf(boxes[i], look.middle);
    f.half += look.swell;
    over = barredIn(f);
  }

  if (trailer)
    for (std::size_t i = 0; i < towed()->boxes.size() && !over; ++i)
    {
      Footprint f = footprintOf(towed()->boxes[i], look.trailer);
      f.half += look.trailerSwell;
      over = barredIn(f);
    }

  if (!over || depth >= MOST_HALVINGS || look.ds < FINEST)
    return over;

  // As clearBetween() looks, a look over barred cells is looked over in
  // halves, down to a couple of centimetres, where it's over them.
  const std::optional<float> hm =
      trailer ? std::optional<float>(look.hitch) : std::nullopt;
  return sweptBarred(a, look.middle, ha, hm, k, depth + 1) ||
         sweptBarred(look.middle, b, hm, hb, k, depth + 1);
}

std::optional<Hit> RigCheck::sweptHit(Pose2 a,
                                      Pose2 b,
                                      float ha,
                                      float hb,
                                      float k,
                                      std::span<const uint64_t> ignore,
                                      int depth) const
{
  const Look look = lookOf(a, b, ha, hb, k);
  const Obstacles obstacles = obstaclesOf(ignore);
  const Ground* ground = map ? map->ground() : nullptr;
  std::optional<Hit> hit =
      hitAt(m_body, look.middle, ground, look.swell, obstacles);

  if (!hit && m_trailer)
    hit = hitAt(*m_trailer, look.trailer, ground, look.trailerSwell, obstacles);

  if (!hit || depth >= MOST_HALVINGS || look.ds < FINEST)
    return hit;

  // A look that touched is looked over in halves, down to a couple of
  // centimetres, where it's a touch.
  if (std::optional<Hit> first =
          sweptHit(a, look.middle, ha, look.hitch, k, ignore, depth + 1))
    return first;

  return sweptHit(look.middle, b, look.hitch, hb, k, ignore, depth + 1);
}

bool RigCheck::sweptOverlaps(Pose2 a,
                             Pose2 b,
                             float ha,
                             float hb,
                             float k,
                             std::span<const uint64_t> ignore,
                             std::span<const Overlap> startIn,
                             uint64_t cleared,
                             std::vector<Overlap>& out,
                             int depth,
                             std::optional<Hit>* touched) const
{
  const Look look = lookOf(a, b, ha, hb, k);
  const bool finest = depth >= MOST_HALVINGS || look.ds < FINEST;
  const Obstacles obstacles = obstaclesOf(ignore);
  const Ground* ground = map ? map->ground() : nullptr;
  const std::size_t first = out.size();
  const auto lookAt = [&](const CheckBody& body, Pose2 at, glm::vec2 swell)
  {
    const Stance stance = stanceOf(at, body.span, ground);
    const uint64_t near = nearBoxes(
        body, at, leanOf(body, stance), std::max(swell.x, swell.y), obstacles);

    if (near != 0)
      exactOverlaps(body, near, stance, swell, obstacles, out);
  };
  lookAt(m_body, look.middle, look.swell);

  if (m_trailer)
    lookAt(*m_trailer, look.trailer, look.trailerSwell);

  const auto stranger = std::find_if(
      out.begin() + static_cast<std::ptrdiff_t>(first),
      out.end(),
      [&](const Overlap& o) { return letOffIndex(startIn, cleared, o) < 0; });

  if (stranger == out.end())
    return true;

  if (finest)
  {
    if (touched)
      *touched = Hit{
          .id = stranger->id, .part = stranger->part, .point = stranger->point};

    return false;
  }

  // As clearBetween() looks, a look that touched what isn't let off is looked
  // over in halves, down to a couple of centimetres, where its touches stand.
  out.resize(first);
  return sweptOverlaps(a,
                       look.middle,
                       ha,
                       look.hitch,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched) &&
         sweptOverlaps(look.middle,
                       b,
                       look.hitch,
                       hb,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched);
}

int32_t RigCheck::tileAt(glm::ivec2 tile) const
{
  CellTiles& tiles = m_scratch->cells;
  const glm::ivec2 t = tile - tiles.first;

  if (t.x < 0 || t.y < 0 || t.x >= tiles.across.x || t.y >= tiles.across.y)
    return -1;

  const std::size_t slot =
      static_cast<std::size_t>(t.y) * static_cast<std::size_t>(tiles.across.x) +
      static_cast<std::size_t>(t.x);
  int32_t& at = tiles.at[slot];

  if (at >= 0)
    return static_cast<int32_t>(slot);

  at = static_cast<int32_t>(tiles.factors.size());
  tiles.factors.resize(tiles.factors.size() + TILE * TILE, 1.0f);
  const std::span<float> cells(tiles.factors.data() + at, TILE * TILE);
  cost->fillCells(tile * TILE, TILE, TILE, request.mode, cells);
  glm::ivec4& barred = tiles.barred[slot];
  barred = NONE_BARRED;

  for (int y = 0; y < TILE; ++y)
    for (int x = 0; x < TILE; ++x)
    {
      if (std::isfinite(cells[static_cast<std::size_t>(y * TILE + x)]))
        continue;

      const glm::ivec2 c = tile * TILE + glm::ivec2(x, y);
      barred = {std::min(barred.x, c.x),
                std::min(barred.y, c.y),
                std::max(barred.z, c.x),
                std::max(barred.w, c.y)};
    }

  return static_cast<int32_t>(slot);
}

float RigCheck::travelPerMetre(float k, float swing) const
{
  const float body = 1.0f + std::abs(k) * m_body.reach;

  if (!m_trailer)
    return body;

  // The hitch moves at most 1 + k hitchBehind a metre. The trailer's axle
  // moves no faster, and by THE hitch model (hitchStep()) the trailer turns
  // (sin(angle) - k hitchBehind cos(angle)) / drawbar a metre, so at most
  // (sin(swing) + k hitchBehind) / drawbar; its points move with both.
  const Towed& t = *towed();
  const float hitch = 1.0f + std::abs(k) * t.hitchBehind;
  const float turn =
      (std::sin(std::min(swing, 0.5f * std::numbers::pi_v<float>)) +
       std::abs(k) * t.hitchBehind) /
      std::max(t.drawbar, LEAST_DRAWBAR);
  return std::max(body, hitch + m_trailer->reach * turn);
}

int RigCheck::wayBarred() const
{
  if (!m_wayBarred)
    m_wayBarred = barredUnder(wayFrom, wayHitch);

  return *m_wayBarred;
}

bool RigCheck::wayOver() const
{
  if (!m_wayOver)
    m_wayOver = wayBarred() > 0 ||
                sweptBarred(wayFrom, wayFrom, wayHitch, wayHitch, 0.0f, 0);

  return *m_wayOver;
}

} // namespace sfs::nav::vehicle
