#include "heuristic.h"

#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <queue>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * An 8-way chamfer distance over a raster, in place: each cell becomes the
 * least of its own value and its neighbours' plus the step to them, over two
 * passes, forward and back.
 * @param d the raster, row-major: 0 at what it measures from, large elsewhere
 * @param w cells across
 * @param h cells down
 * @param straight the step to a neighbour across or down
 * @param diagonal the step to a diagonal neighbour
 */
void chamfer(std::vector<float>& d,
             int w,
             int h,
             float straight,
             float diagonal)
{
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      float& v = d[static_cast<std::size_t>(y) * w + x];

      if (x > 0)
        v = std::min(v, d[static_cast<std::size_t>(y) * w + x - 1] + straight);

      if (y > 0)
      {
        const std::size_t up = static_cast<std::size_t>(y - 1) * w + x;
        v = std::min(v, d[up] + straight);

        if (x > 0)
          v = std::min(v, d[up - 1] + diagonal);

        if (x + 1 < w)
          v = std::min(v, d[up + 1] + diagonal);
      }
    }

  for (int y = h - 1; y >= 0; --y)
    for (int x = w - 1; x >= 0; --x)
    {
      float& v = d[static_cast<std::size_t>(y) * w + x];

      if (x + 1 < w)
        v = std::min(v, d[static_cast<std::size_t>(y) * w + x + 1] + straight);

      if (y + 1 < h)
      {
        const std::size_t dn = static_cast<std::size_t>(y + 1) * w + x;
        v = std::min(v, d[dn] + straight);

        if (x > 0)
          v = std::min(v, d[dn - 1] + diagonal);

        if (x + 1 < w)
          v = std::min(v, d[dn + 1] + diagonal);
      }
    }
}

} // namespace

void HeuristicGround::build(const Motions& rig, Rect area)
{
  frame(rig, area);
  const std::size_t n =
      static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  rig.space.raster(
      origin, cell, w, h, std::max(rig.inscribed - 0.71f * cell, 0.0f), solid);

  // The open is the cells with no solid within openClear, by a chamfer
  // distance from the solids.
  const float openClear = rig.q.tunables.openClear;
  std::vector<float> d(n, 1e9f);

  for (std::size_t i = 0; i < n; ++i)
    if (solid[i])
      d[i] = 0.0f;

  chamfer(d, w, h, cell, 1.41421356f * cell);
  const float reach =
      std::max(rig.reachX, rig.reachY) +
      (rig.q.vehicle.trailer ? rig.q.vehicle.trailer->hitchBehind +
                                   rig.q.vehicle.trailer->drawbar + rig.towX
                             : 0.0f);
  open.assign(n, 0);

  if (openClear > 0.0f)
    for (std::size_t i = 0; i < n; ++i)
      open[i] = d[i] > reach + openClear;

  if (!rig.cost)
  {
    factor.assign(n, 1.0f);
    return;
  }

  const Stopwatch t0;
  rig.cost->raster(origin, cell, w, h, rig.q.mode, factor);
  CheckStats& stats = checkStats();
  ++stats.costs;
  stats.costMs += t0.milliseconds();
}

void HeuristicGround::frame(const Motions& rig, Rect area)
{
  cell = rig.q.tunables.heuristicCell;
  origin = area.lo;
  w = std::max(1, static_cast<int>(std::ceil((area.hi.x - area.lo.x) / cell)));
  h = std::max(1, static_cast<int>(std::ceil((area.hi.y - area.lo.y) / cell)));
}

void FlatHeuristic::build(const Motions& rig,
                          std::shared_ptr<const HeuristicGround> over,
                          const std::vector<Pose2>& goals,
                          const std::vector<glm::vec2>& corridor,
                          float corridorWidth)
{
  ground = std::move(over);
  const HeuristicGround& g = *ground;
  const std::size_t n =
      static_cast<std::size_t>(g.w) * static_cast<std::size_t>(g.h);
  inside.assign(n, 1);

  // A cell's in if any stretch of the corridor is within its width. Each
  // stretch looks only at the cells round its own box, never the whole area's.
  if (corridor.size() >= 2)
  {
    inside.assign(n, 0);

    for (std::size_t i = 1; i < corridor.size(); ++i)
    {
      const glm::vec2 a = corridor[i - 1], d = corridor[i] - a;
      const glm::vec2 lo =
          (glm::min(a, corridor[i]) - corridorWidth - g.origin) / g.cell - 1.0f;
      const glm::vec2 hi =
          (glm::max(a, corridor[i]) + corridorWidth - g.origin) / g.cell + 1.0f;
      const int x0 = std::max(0, static_cast<int>(std::floor(lo.x)));
      const int y0 = std::max(0, static_cast<int>(std::floor(lo.y)));
      const int x1 = std::min(g.w - 1, static_cast<int>(std::ceil(hi.x)));
      const int y1 = std::min(g.h - 1, static_cast<int>(std::ceil(hi.y)));

      for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
        {
          uint8_t& in = inside[static_cast<std::size_t>(y) * g.w + x];

          if (in)
            continue;

          const glm::vec2 c = g.origin + (glm::vec2(x, y) + 0.5f) * g.cell;
          const float t =
              glm::dot(d, d) > 0
                  ? std::clamp(glm::dot(c - a, d) / glm::dot(d, d), 0.0f, 1.0f)
                  : 0.0f;
          in = glm::length(a + t * d - c) <= corridorWidth;
        }
    }
  }

  if (goals.empty())
  {
    none = true;
    return;
  }

  factor = g.factor;

  if (rig.room > 0.0f)
    priceRoom(rig);

  spread(goals, std::max(rig.q.vehicle.topSpeed, 0.1f));
  buildTurning(rig, goals);
}

float FlatHeuristic::turningAt(Pose2 p) const
{
  if (tsecs.empty())
    return 0.0f;

  const glm::ivec2 c =
      glm::ivec2(glm::floor((p.position - torigin) / turnCell));

  if (c.x < 0 || c.y < 0 || c.x >= tw || c.y >= th)
    return 0.0f;

  // Between two direction bins it takes the lesser, so it stays optimistic.
  const std::size_t base =
      (static_cast<std::size_t>(c.y) * tw + c.x) * TURN_DIRS;
  const float u = math::wrapAnglePositive(p.heading) / (TWO_PI / TURN_DIRS);
  const int d0 = static_cast<int>(std::floor(u)) % TURN_DIRS;
  const int d1 = (d0 + 1) % TURN_DIRS;
  const float v = std::min(tsecs[base + d0], tsecs[base + d1]);
  return v >= UNKNOWN ? 0.0f : v;
}

void FlatHeuristic::buildTurning(const Motions& rig,
                                 const std::vector<Pose2>& goals)
{
  tsecs.clear();

  if (goals.empty())
    return;

  const HeuristicGround& g = *ground;
  const VehicleModel& v = rig.q.vehicle;
  const int r = std::max(1, static_cast<int>(std::lround(turnCell / g.cell)));
  turnCell = g.cell * static_cast<float>(r);
  torigin = g.origin;
  tw = (g.w + r - 1) / r;
  th = (g.h + r - 1) / r;
  const std::size_t cells = static_cast<std::size_t>(tw) * th;
  std::vector<uint8_t> free(cells, 0);
  std::vector<float> least(cells, INF);

  for (int y = 0; y < g.h; ++y)
    for (int x = 0; x < g.w; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * g.w + x;

      if (g.solid[i] || !inside[i])
        continue;

      const std::size_t j = static_cast<std::size_t>(y / r) * tw + x / r;
      free[j] = 1;

      if (std::isfinite(factor[i]))
        least[j] = std::min(least[j], factor[i]);
    }

  const float top = std::max(v.topSpeed, 0.1f);
  const float back = rig.forwardOnly ? 0.0f : std::max(v.reverseSpeed, 0.05f);
  const float lat = std::max(v.lateralAccel, 0.01f);
  const float perRadian =
      std::max(0.0f, std::sqrt(rig.minRadius / lat) - rig.minRadius / top);
  const float turnCost = perRadian * TWO_PI / TURN_DIRS;
  static const int ddx[TURN_DIRS] = {1, 1, 0, -1, -1, -1, 0, 1};
  static const int ddy[TURN_DIRS] = {0, 1, 1, 1, 0, -1, -1, -1};
  tsecs.assign(cells * TURN_DIRS, UNKNOWN);
  using Item = std::pair<float, uint32_t>;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> q;

  for (const Pose2& goal : goals)
  {
    const glm::ivec2 c =
        glm::ivec2(glm::floor((goal.position - torigin) / turnCell));

    if (c.x < 0 || c.y < 0 || c.x >= tw || c.y >= th)
      continue;

    const float u =
        math::wrapAnglePositive(goal.heading) / (TWO_PI / TURN_DIRS);
    const int d0 = static_cast<int>(std::floor(u)) % TURN_DIRS;

    for (int d : {d0, (d0 + 1) % TURN_DIRS})
    {
      const uint32_t i = static_cast<uint32_t>(
          (static_cast<std::size_t>(c.y) * tw + c.x) * TURN_DIRS + d);
      tsecs[i] = 0.0f;
      q.push({0.0f, i});
    }
  }

  // From the goal back: each cell and direction is relaxed from what reaches
  // it in one move.
  while (!q.empty())
  {
    const auto [t, i] = q.top();
    q.pop();

    if (t > tsecs[i])
      continue;

    const int d = static_cast<int>(i % TURN_DIRS);
    const std::size_t cellIndex = i / TURN_DIRS;
    const int x = static_cast<int>(cellIndex % tw);
    const int y = static_cast<int>(cellIndex / tw);
    const auto relax = [&](int nx, int ny, int nd, float cost)
    {
      if (nx < 0 || ny < 0 || nx >= tw || ny >= th)
        return;

      const std::size_t c = static_cast<std::size_t>(ny) * tw + nx;

      if (!free[c])
        return;

      const uint32_t j = static_cast<uint32_t>(c * TURN_DIRS + nd);

      if (t + cost < tsecs[j])
      {
        tsecs[j] = t + cost;
        q.push({t + cost, j});
      }
    };
    const float len = (d % 2 ? 1.41421356f : 1.0f) * turnCell;
    const float f = std::isfinite(least[cellIndex]) ? least[cellIndex] : 1.0f;

    // Driven forward from the cell behind, backing from the one ahead.
    relax(x - ddx[d], y - ddy[d], d, len * f / top);

    if (back > 0.0f)
      relax(x + ddx[d], y + ddy[d], d, len * f / back);

    relax(x, y, (d + 1) % TURN_DIRS, turnCost);
    relax(x, y, (d + TURN_DIRS - 1) % TURN_DIRS, turnCost);
  }
}

void FlatHeuristic::priceRoom(const Motions& rig)
{
  const HeuristicGround& g = *ground;
  const Stopwatch t0;
  std::vector<uint8_t> near;
  rig.space.raster(g.origin,
                   g.cell,
                   g.w,
                   g.h,
                   rig.inscribed + rig.room + 0.71f * g.cell,
                   near);

  for (int y = 0; y < g.h; ++y)
    for (int x = 0; x < g.w; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * g.w + x;

      if (!near[i] || g.solid[i] || !inside[i] || !std::isfinite(factor[i]))
        continue;

      factor[i] *= rig.roomAround(g.origin + (glm::vec2(x, y) + 0.5f) * g.cell);
    }

  checkStats().roomMs += t0.milliseconds();
}

void FlatHeuristic::spread(const std::vector<Pose2>& goals, float speed)
{
  const HeuristicGround& g = *ground;
  const std::size_t n = static_cast<std::size_t>(g.w) * g.h;
  secs.assign(n, UNKNOWN);
  metres.assign(n, UNKNOWN);
  using Item = std::pair<float, uint32_t>;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> open;

  for (const Pose2& goal : goals)
  {
    const glm::ivec2 c =
        glm::ivec2(glm::floor((goal.position - g.origin) / g.cell));

    if (c.x < 0 || c.y < 0 || c.x >= g.w || c.y >= g.h)
      continue;

    const uint32_t i = static_cast<uint32_t>(c.y * g.w + c.x);
    secs[i] = 0.0f;
    metres[i] = 0.0f;
    open.push({0.0f, i});
  }

  static const int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
  static const int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};

  while (!open.empty())
  {
    const auto [d, i] = open.top();
    open.pop();

    if (d > secs[i])
      continue;

    const int x = static_cast<int>(i) % g.w, y = static_cast<int>(i) / g.w;

    for (int k = 0; k < 8; ++k)
    {
      const int nx = x + dx[k], ny = y + dy[k];

      if (nx < 0 || ny < 0 || nx >= g.w || ny >= g.h)
        continue;

      const uint32_t j = static_cast<uint32_t>(ny * g.w + nx);

      if (g.solid[j] || !inside[j])
        continue;

      const float len = (k < 4 ? 1.0f : 1.41421356f) * g.cell;
      const float f = std::min(factor[i], factor[j]);
      const float nd = d + len * (std::isfinite(f) ? f : 1.0f) / speed;

      if (nd < secs[j])
      {
        secs[j] = nd;
        metres[j] = metres[i] + len;
        open.push({nd, j});
      }
    }
  }
}

float Heuristic::at(glm::vec2 p) const
{
  if (flat && flat->none)
    return 0.0f;

  const int64_t i = indexOf(p);
  return i < 0 ? UNKNOWN : flat->secs[static_cast<std::size_t>(i)];
}

bool Heuristic::blocked(glm::vec2 p) const
{
  if (!flat || flat->ground->solid.empty())
    return false;

  const int64_t i = indexOf(p);
  return i >= 0 && flat->ground->solid[static_cast<std::size_t>(i)];
}

void Heuristic::buildHeading(const Motions& rig,
                             const std::vector<Pose2>& goals,
                             Pose2 start,
                             const std::atomic<bool>* stop)
{
  dsecs.clear();

  if (goals.empty())
    return;

  const HeuristicGround& ground = *flat->ground;
  const glm::vec2 origin = ground.origin;
  const float cell = ground.cell;
  const int w = ground.w, h = ground.h;
  const std::vector<uint8_t>& inside = flat->inside;
  const std::vector<uint8_t>& solid = ground.solid;
  const std::vector<float>& factor = flat->factor;
  const VehicleModel& v = rig.q.vehicle;
  const int r = std::max(1, static_cast<int>(std::lround(dirCell / cell)));
  dirCell = cell * static_cast<float>(r);
  dorigin = origin;
  dw = (w + r - 1) / r;
  dh = (h + r - 1) / r;
  const std::size_t cells = static_cast<std::size_t>(dw) * dh;
  std::vector<float> least(cells, INF);
  // A cell is 1 where the body may be, and 2 where the reference point may be
  // too: ground the cost layer bars to it, at an infinite factor, the search
  // never goes on.
  std::vector<uint8_t> free(static_cast<std::size_t>(w) * h, 0);

  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * w + x;

      if (solid[i] || !inside[i])
        continue;

      free[i] = 1;

      if (!std::isfinite(factor[i]))
        continue;

      free[i] = 2;
      const std::size_t j = static_cast<std::size_t>(y / r) * dw + x / r;
      least[j] = std::min(least[j], factor[i]);
    }

  // Most of the map's time is spent here. A point off the low side is off the
  // raster, so a plain truncation does for the floor.
  const auto cellOf = [&](glm::vec2 p, float size, int cw, int ch)
  {
    const float fx = (p.x - origin.x) / size, fy = (p.y - origin.y) / size;

    if (!(fx >= 0.0f && fy >= 0.0f))
      return int64_t{-1};

    const int x = static_cast<int>(fx), y = static_cast<int>(fy);
    return x >= cw || y >= ch ? int64_t{-1} : static_cast<int64_t>(y) * cw + x;
  };
  const float dirWidth = TWO_PI / DIRS;
  const auto binOf = [&](Pose2 p) -> int64_t
  {
    const int64_t c = cellOf(p.position, dirCell, dw, dh);

    if (c < 0)
      return -1;

    const int d = static_cast<int>(std::floor(
                      math::wrapAnglePositive(p.heading) / dirWidth)) %
                  DIRS;
    return c * DIRS + d;
  };

  // The motions are driven backwards from where they end, to find what reaches
  // a pose by each: straight a little longer than a bin's diagonal, so each
  // leaves its bin, and turning either way. Each is laid out once in its end's
  // frame: its samples and its start. They turn at the search's own rate: its
  // turn primitives straighten out at each end, so a run of them turns no
  // tighter than one does on average over its length, not at full lock.
  float kmax = 1.0f / std::max(rig.minRadius, 0.01f);

  if (!rig.levels.empty())
  {
    const Steering& st = rig.levels[0];
    const float arc = std::max(0.0f, 2.0f - 2.0f * st.clothoidLength());
    const float length = 2.0f * st.clothoidLength() + arc;

    if (length > 0.0f)
      kmax = std::min(
          kmax, (2.0f * st.clothoidTurn() + arc * st.kappa()) / length);
  }

  // A motion, laid out in its end's frame.
  struct Move
  {
    // Its samples; the last is its start.
    std::vector<glm::vec2> at;
    // The heading at each sample.
    std::vector<glm::vec2> dir;
    int gear = 1;
    float length = 0.0f;
    // Its discs' furthest from where it's driven to.
    float reach = 0.0f;
    // Seconds on ground of factor 1.
    float secs = 0.0f;
    // Its start's heading, from its end's.
    float turn = 0.0f;
  };

  // The rig's body as discs of the inscribed radius along it, at its reference
  // point and as far ahead and behind as the boxes reach: none of them may be
  // on what's solid either. A box off to one side leaves them on the middle
  // line.
  std::vector<float> discs{0.0f};

  for (const Box3& b : rig.boxes)
  {
    if (std::abs(b.shift) > b.half - rig.inscribed + 1e-3f)
      continue;

    if (b.front - rig.inscribed > 0.5f * cell)
      discs.push_back(b.front - rig.inscribed);

    if (b.back + rig.inscribed < -0.5f * cell)
      discs.push_back(b.back + rig.inscribed);
  }

  // And its outline: the boxes' edges, a point at most a cell apart, shrunk by
  // half a cell's diagonal, over a raster of the cells anything solid touches,
  // thin fences too. A point in one may be about that far clear, so it stays
  // about as optimistic. A trailer's is in its own frame, held at the angle it
  // settles to on the move's turn, in line on a straight: it covers the corners
  // the discs miss, and what the trailer sweeps.
  const float shrink = 0.71f * cell;
  const auto outline = [&](const Box3& b, std::vector<glm::vec2>& out)
  {
    const float x0 = b.back + shrink, x1 = std::max(x0, b.front - shrink);
    const float y0 = b.shift - b.half + shrink,
                y1 = std::max(y0, b.shift + b.half - shrink);
    const int nx = std::max(1, static_cast<int>(std::ceil((x1 - x0) / cell)));
    const int ny = std::max(1, static_cast<int>(std::ceil((y1 - y0) / cell)));

    for (int i = 0; i <= nx; ++i)
    {
      const float x = x0 + (x1 - x0) * static_cast<float>(i) / nx;
      out.push_back({x, y0});
      out.push_back({x, y1});
    }

    for (int i = 1; i < ny; ++i)
    {
      const float y = y0 + (y1 - y0) * static_cast<float>(i) / ny;
      out.push_back({x0, y});
      out.push_back({x1, y});
    }
  };
  std::vector<glm::vec2> body, towed;

  for (const Box3& b : rig.boxes)
    outline(b, body);

  const Trailer* tr = v.trailer ? &*v.trailer : nullptr;

  if (tr)
    outline(tr->box, towed);

  const auto stopped = [&]
  {
    if (!stop || !stop->load(std::memory_order_relaxed))
      return false;

    dsecs.clear();
    return true;
  };
  // The cells anything solid touches.
  std::vector<uint8_t> edge;
  rig.space.raster(origin, cell, w, h, shrink, edge);

  if (stopped())
    return;

  // How far each cell is from the nearest one the outline could be stopped by,
  // solid or with ground barred under it, in metres, kept on the low side: an
  // 8-way chamfer overstates by up to 8.3%, and by a cell's width either end.
  // Where an outline's whole circle is further off than that, none of its
  // points can be, so they aren't looked at. Open ground, most of a map, is
  // passed at a glance with the same answer.
  std::vector<float> room(static_cast<std::size_t>(w) * h, 1e9f);

  for (std::size_t i = 0; i < room.size(); ++i)
    if (edge[i] || !std::isfinite(factor[i]))
      room[i] = 0.0f;

  chamfer(room, w, h, 1.0f, 1.41421356f);

  for (float& rm : room)
    rm = rm * cell / 1.0824f - 2.0f * cell;

  if (stopped())
    return;

  const auto roomAt = [&](glm::vec2 at)
  {
    const int64_t c = cellOf(at, cell, w, h);
    return c < 0 ? -1.0f : room[static_cast<std::size_t>(c)];
  };

  // Likewise how far each cell is from the nearest one a disc can't be on, not
  // free or with ground barred to the reference point, or from the raster's
  // edge, kept on the low side: a move whose discs all stay within that of
  // where it starts can't meet one, so they aren't looked at one by one.
  std::vector<float> discRoom(static_cast<std::size_t>(w) * h, 1e9f);

  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * w + x;
      float& rm = discRoom[i];

      if (free[i] < 2)
        rm = 0.0f;

      rm = std::min(rm,
                    static_cast<float>(std::min(
                        std::min(x, w - 1 - x), std::min(y, h - 1 - y))));
    }

  chamfer(discRoom, w, h, 1.0f, 1.41421356f);

  for (float& rm : discRoom)
    rm = rm * cell / 1.0824f - 2.0f * cell;

  const auto discRoomAt = [&](glm::vec2 at)
  {
    const int64_t c = cellOf(at, cell, w, h);
    return c < 0 ? -1.0f : discRoom[static_cast<std::size_t>(c)];
  };
  // Each outline's circle: its centre in its own frame, and its radius.
  const auto circle = [](const std::vector<glm::vec2>& pts)
  {
    glm::vec2 lo(1e9f), hi(-1e9f);

    for (const glm::vec2 p : pts)
    {
      lo = glm::min(lo, p);
      hi = glm::max(hi, p);
    }

    const glm::vec2 c = pts.empty() ? glm::vec2(0.0f) : 0.5f * (lo + hi);
    float rad = 0.0f;

    for (const glm::vec2 p : pts)
      rad = std::max(rad, glm::length(p - c));

    return std::array<float, 3>{c.x, c.y, rad};
  };
  const std::array<float, 3> bodyRing = circle(body), towRing = circle(towed);
  const auto settled = [&](float k, float length)
  {
    float a = 0.0f;

    if (tr && k != 0.0f)
      a = hitchStep(*tr, 0.0f, length, k);

    return tr ? std::clamp(a, -tr->forwardLimit, tr->forwardLimit) : 0.0f;
  };
  std::vector<Move> moves;
  // The cosine and sine of the angle the trailer settles to, by move.
  std::vector<glm::vec2> hitchTurn;

  for (int gear : {1, -1})
  {
    if (gear < 0 && rig.forwardOnly)
      continue;

    for (float k : {0.0f, kmax, -kmax})
    {
      float speed = gear > 0 ? v.topSpeed : v.reverseSpeed;

      if (k != 0.0f)
        speed = std::min(speed, bendSpeed(v, kmax));

      // An arc turns a whole direction bin: a smaller turn would lose, bin by
      // bin, to the straighter ways into the same bins.
      const float step = k != 0.0f ? std::max(1.5f * dirCell, dirWidth / kmax)
                                   : 1.5f * dirCell;
      const int samples = std::max(1, static_cast<int>(std::ceil(step / cell)));
      Move m{.gear = gear, .secs = step / std::max(speed, 0.05f)};
      const Segment back{-gear, step, k, k};

      for (int s = 1; s <= samples; ++s)
      {
        const Pose2 a =
            advance({},
                    back,
                    step * static_cast<float>(s) / static_cast<float>(samples));
        m.at.push_back(a.position);
        m.dir.push_back(math::directionOf(a.heading));
      }

      m.turn = advance({}, back, step).heading;
      m.length = step;

      for (std::size_t s = 0; s < m.at.size(); ++s)
        for (const float along : discs)
          m.reach = std::max(m.reach, glm::length(m.at[s] + m.dir[s] * along));

      moves.push_back(std::move(m));
      const float a = settled(k, step);
      hitchTurn.push_back({std::cos(a), std::sin(a)});
    }
  }

  cusp = rig.forwardOnly ? 0.0f : v.cuspSeconds(rig.q.tunables.turnSpeed);
  dsecs.assign(cells * DIRS * 2, UNKNOWN);
  std::vector<Pose2> at(cells * DIRS * 2);
  // Metres driven to the goal from each bin. A trailer is checked only once
  // it's as far out as it reaches back, its angle near the goal being whatever
  // the way in made it.
  std::vector<float> run(tr ? cells * DIRS * 2 : 0, 0.0f);
  const float towReach =
      tr ? tr->hitchBehind + tr->drawbar - std::min(tr->box.back, 0.0f) : 0.0f;
  using Item = std::pair<float, uint32_t>;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> q;

  for (std::size_t gi = 0; gi < goals.size(); ++gi)
  {
    const Pose2& g = goals[gi];
    const int64_t b = binOf(g);

    if (b < 0)
      continue;

    // A goal to be come to in one gear has only that gear's bins seeded.
    const int arrive = gi < rig.q.goals.size() ? rig.q.goals[gi].arriveGear : 0;

    for (int k = 0; k < 2; ++k)
    {
      if (arrive != 0 && (k == 1) != (arrive < 0))
        continue;

      const std::size_t i = static_cast<std::size_t>(b) * 2 + k;
      dsecs[i] = 0.0f;
      at[i] = g;
      q.push({0.0f, static_cast<uint32_t>(i)});
    }
  }

  // It stops well past the start, once the start is reached facing its way in
  // the two direction bins headingAt() reads there; a bin not reached by then
  // is at least that far. When the start is never reached, everything the area
  // holds was, and a bin not reached has no way in it.
  const int64_t startCell = cellOf(start.position, dirCell, dw, dh);
  const float su = math::wrapAnglePositive(start.heading) / dirWidth - 0.5f;
  const int sd0 = (static_cast<int>(std::floor(su)) + DIRS) % DIRS;
  const int sd1 = (sd0 + 1) % DIRS;
  float reach = INF, furthest = 0.0f;
  beyond = 0.0f;
  reachedStart = false;
  nearStart = false;
  metEdge = false;
  const float near = 2.0f * rig.minRadius + dirCell;
  uint32_t pops = 0;

  while (!q.empty())
  {
    if ((++pops & 1023u) == 0 && stopped())
      return;

    const auto [t, i] = q.top();
    q.pop();

    if (t > dsecs[i])
      continue;

    if (t > reach)
    {
      beyond = reach;
      break;
    }

    furthest = t;
    const int dir = static_cast<int>(i / 2 % DIRS);

    if (!reachedStart && static_cast<int64_t>(i / 2 / DIRS) == startCell &&
        (dir == sd0 || dir == sd1))
    {
      reachedStart = true;
      reach = 1.5f * t + 10.0f;
    }

    const Pose2 p = at[i];
    nearStart = nearStart || glm::length(p.position - start.position) <= near;
    const glm::vec2 f = math::directionOf(p.heading), l{-f.y, f.x};
    const float fp = least[i / 2 / DIRS];
    // The gear it drives on from p in.
    const int gear = i % 2 ? -1 : 1;
    const float spare = discRoomAt(p.position);
    const auto hits = [&](glm::vec2 point)
    {
      const int64_t c = cellOf(point, cell, w, h);
      return c >= 0 && edge[static_cast<std::size_t>(c)];
    };

    for (std::size_t mi = 0; mi < moves.size(); ++mi)
    {
      const Move& m = moves[mi];
      bool clear = true;

      for (std::size_t k = 0; k < m.at.size() && clear; ++k)
      {
        const glm::vec2 o = m.at[k];
        const glm::vec2 a = p.position + f * o.x + l * o.y;
        const glm::vec2 d = f * m.dir[k].x + l * m.dir[k].y;
        const glm::vec2 n{-d.y, d.x};
        // The outline is looked at only at the move's end, its start as it's
        // driven; the discs, at every sample, catch what it would pass over.
        // barredUnder is ground under the outline barred to the reference
        // point.
        const bool ends = k + 1 == m.at.size();
        bool barredUnder = false;
        const bool lookBody = ends && roomAt(a + d * bodyRing[0] +
                                             n * bodyRing[1]) <= bodyRing[2];

        for (const glm::vec2 b : lookBody ? std::span<const glm::vec2>(body)
                                          : std::span<const glm::vec2>())
        {
          const int64_t c = cellOf(a + d * b.x + n * b.y, cell, w, h);

          if (c < 0)
            continue;

          if (edge[static_cast<std::size_t>(c)])
          {
            clear = false;
            break;
          }

          barredUnder = barredUnder ||
                        !std::isfinite(factor[static_cast<std::size_t>(c)]);
        }

        // The cost layer may bar a whole pose for the body over it, such as a
        // body kept off a flowerbed; it says so for this pose.
        if (clear && barredUnder && rig.cost &&
            !std::isfinite(
                groundAt(*rig.cost, {a, std::atan2(d.y, d.x)}, rig.q.mode)))
          clear = false;

        if (clear && ends && tr && run[i] >= towReach)
        {
          const glm::vec2 hc = hitchTurn[mi];
          const glm::vec2 td{d.x * hc.x + d.y * hc.y, d.y * hc.x - d.x * hc.y};
          const glm::vec2 tn{-td.y, td.x};
          const glm::vec2 axle = a - d * tr->hitchBehind - td * tr->drawbar;
          const bool lookTow =
              roomAt(axle + td * towRing[0] + tn * towRing[1]) <= towRing[2];

          for (const glm::vec2 b : lookTow ? std::span<const glm::vec2>(towed)
                                           : std::span<const glm::vec2>())
            if (hits(axle + td * b.x + tn * b.y))
            {
              clear = false;
              break;
            }
        }

        if (!clear)
          break;

        // Every disc of it is in the open.
        if (spare > m.reach)
          continue;

        for (const float along : discs)
        {
          const int64_t c = cellOf(a + d * along, cell, w, h);

          if (c < 0 ||
              free[static_cast<std::size_t>(c)] < (along == 0.0f ? 2 : 1))
          {
            metEdge = metEdge || c < 0 || !inside[static_cast<std::size_t>(c)];
            clear = false;
            break;
          }
        }
      }

      if (!clear)
        continue;

      const glm::vec2 e = m.at.back();
      const Pose2 from{p.position + f * e.x + l * e.y, p.heading + m.turn};
      const int64_t b = binOf(from);

      if (b < 0)
        continue;

      const std::size_t j = static_cast<std::size_t>(b) * 2 + (m.gear < 0);
      const float fc = std::min(fp, least[static_cast<std::size_t>(b) / DIRS]);
      const float nt = t + m.secs * (std::isfinite(fc) ? fc : 1.0f) +
                       (m.gear != gear ? cusp : 0.0f);

      if (nt < dsecs[j])
      {
        dsecs[j] = nt;
        at[j] = from;

        if (tr)
          run[j] = run[i] + m.length;

        q.push({nt, static_cast<uint32_t>(j)});
      }
    }
  }

  // All of it was searched.
  if (beyond == 0.0f)
    beyond = furthest + 10.0f;
}

bool Heuristic::contains(glm::vec2 p) const
{
  const int64_t i = indexOf(p);
  return i >= 0 && flat->inside[static_cast<std::size_t>(i)];
}

float Heuristic::headingAt(Pose2 p, int gear) const
{
  if (dsecs.empty())
    return turningAt(p);

  const glm::ivec2 c = glm::ivec2(glm::floor((p.position - dorigin) / dirCell));

  if (c.x < 0 || c.y < 0 || c.x >= dw || c.y >= dh)
    return 0.0f;

  // Between two direction bins it takes the lesser, so it stays optimistic.
  const std::size_t base = (static_cast<std::size_t>(c.y) * dw + c.x) * DIRS;
  const float u = math::wrapAnglePositive(p.heading) / (TWO_PI / DIRS) - 0.5f;
  const int d0 = (static_cast<int>(std::floor(u)) + DIRS) % DIRS;
  const int d1 = (d0 + 1) % DIRS;
  float v = UNKNOWN;

  for (const int d : {d0, d1})
    for (int g = 0; g < 2; ++g)
    {
      const bool change = gear != 0 && (gear > 0) != (g == 0);
      v = std::min(v, dsecs[(base + d) * 2 + g] + (change ? cusp : 0.0f));
    }

  return v >= UNKNOWN ? beyond : v;
}

Heuristic Heuristic::headingInputs() const
{
  Heuristic h;
  h.flat = flat;
  return h;
}

int64_t Heuristic::indexOf(glm::vec2 p) const
{
  if (!flat)
    return -1;

  const HeuristicGround& g = *flat->ground;
  const glm::ivec2 c = glm::ivec2(glm::floor((p - g.origin) / g.cell));

  if (c.x < 0 || c.y < 0 || c.x >= g.w || c.y >= g.h)
    return -1;

  return static_cast<int64_t>(c.y) * g.w + c.x;
}

bool Heuristic::isOpen(glm::vec2 p) const
{
  if (!flat || flat->ground->open.empty())
    return false;

  const int64_t i = indexOf(p);
  return i >= 0 && flat->ground->open[static_cast<std::size_t>(i)];
}

float Heuristic::metresAt(glm::vec2 p) const
{
  if (flat && flat->none)
    return 0.0f;

  const int64_t i = indexOf(p);
  return i < 0 ? UNKNOWN : flat->metres[static_cast<std::size_t>(i)];
}

void Heuristic::takeHeading(Heuristic&& from)
{
  dirCell = from.dirCell;
  dw = from.dw;
  dh = from.dh;
  dorigin = from.dorigin;
  dsecs = std::move(from.dsecs);
  cusp = from.cusp;
  beyond = from.beyond;
  nearStart = from.nearStart;
  metEdge = from.metEdge;
  reachedStart = from.reachedStart;
}

std::shared_ptr<const FlatHeuristic>
flatFor(const Motions& rig,
        Rect area,
        const std::vector<Pose2>& goals,
        const std::vector<glm::vec2>& corridor,
        float width,
        HeuristicCache* cache)
{
  if (cache)
    for (const HeuristicCache::Flat& f : cache->flats)
      if (f.area == area && f.width == width && f.corridor == corridor &&
          f.goals == goals)
        return f.map;

  std::shared_ptr<const HeuristicGround> ground;

  if (cache)
    for (const HeuristicCache::Ground& g : cache->grounds)
      if (g.area == area)
        ground = g.ground;

  if (!ground)
  {
    auto made = std::make_shared<HeuristicGround>();

    if (goals.empty())
      made->frame(rig, area);
    else
      made->build(rig, area);

    ground = std::move(made);

    if (cache && !goals.empty())
      cache->grounds.push_back({.area = area, .ground = ground});
  }

  auto map = std::make_shared<FlatHeuristic>();
  map->build(rig, std::move(ground), goals, corridor, width);

  if (cache)
    cache->flats.push_back({.area = area,
                            .corridor = corridor,
                            .goals = goals,
                            .map = map,
                            .width = width});

  return map;
}

} // namespace sfs::nav::vehicle
