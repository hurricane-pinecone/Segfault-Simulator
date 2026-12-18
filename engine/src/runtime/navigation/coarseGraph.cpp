#include "engine/runtime/navigation/coarseGraph.h"

#include "engine/core/util/flatHashMap.h"
#include "engine/core/util/minHeap.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/threadSpares.h"
#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{

/** The cost standing for a cell not reached. */
constexpr float FAR = 1.0e12f;
/** Metres either side across a narrow its middle is looked for over. */
constexpr float GAP_REACH = 1.5f;
/** Metres between the places across a narrow its clearance is looked at. */
constexpr float GAP_STEP = 0.05f;
/**
 * Metres apart two places as clear as the clearest are taken as one stretch:
 * one step, and a little over for rounding.
 */
constexpr float GAP_JOIN = 0.051f;
/** Metres between the poses a long narrow is threaded by. */
constexpr float NARROW_EVERY = 5.0f;
/** Metres either side along a way its direction at a narrow is taken over. */
constexpr float NARROW_SPAN = 1.5f;
/**
 * In cells, how much less than an agent's half width a corridor's cells may
 * keep from a solid: the grid tells clearance to within half a diagonal, and
 * a corridor is a guide, never the check, so it's a little optimistic.
 */
constexpr float SLACK = 0.35f;
/**
 * Metres from a corridor's end an open cell is looked for, as for a start
 * beside a wall.
 */
constexpr float SNAP_REACH = 4.0f;

/** A cell the coarse search has reached. */
struct Reached
{
  /** The cheapest cost to it so far. */
  float g = FAR;
  /** The cell it was reached from; -1 for none. */
  int parent = -1;
};

/** An open cell: its f and its index. */
using OpenCell = std::pair<float, int>;

} // namespace

void CoarseGraph::addEdge(glm::vec2 a, glm::vec2 b, float factor, float width)
{
  const Edge e{.a = a, .b = b, .factor = factor, .width = width};
  m_edges.push_back(e);
  paint(e);
}

std::shared_ptr<CoarseGraph>
CoarseGraph::build(const Space& space, Rect area, Options options)
{
  SFS_PROFILE_SCOPE("navigation/coarse graph");
  auto g = std::make_shared<CoarseGraph>();
  g->m_options = options;
  g->m_area = area;
  const float c = std::max(options.cell, 0.05f);
  g->m_grid = {
      .cell = options.cell,
      .h =
          std::max(1, static_cast<int>(std::ceil((area.hi.y - area.lo.y) / c))),
      .origin = area.lo,
      .w = std::max(
          1, static_cast<int>(std::ceil((area.hi.x - area.lo.x) / c)))};
  const int w = g->m_grid.w, h = g->m_grid.h;
  std::vector<uint8_t> solid;
  // Every cell a solid touches, so thin rails and posts never slip between
  // cells' middles. The clearance is to the nearest such cell's middle, as a
  // solid's surface lies within half a diagonal of it either way.
  space.raster(
      area.lo, c, w, h, options.rasterInflate + HALF_DIAGONAL * c, solid);
  auto clear = std::make_shared<std::vector<float>>();
  distanceField(solid, w, h, c, *clear);
  g->m_clear = std::move(clear);
  g->m_factor.assign(g->m_clear->size(), 1.0f);
  return g;
}

std::shared_ptr<CoarseGraph> CoarseGraph::build(const Space& space, Rect area)
{
  return build(space, area, Options());
}

float CoarseGraph::clearance(glm::vec2 p) const
{
  const int i = index(p);
  return i < 0 ? 0.0f : (*m_clear)[static_cast<std::size_t>(i)];
}

std::vector<glm::vec2> CoarseGraph::route(glm::vec2 from,
                                          glm::vec2 to,
                                          float halfWidth,
                                          std::vector<Pose2>* narrows,
                                          float tight,
                                          std::span<const Bar> barred) const
{
  const float need = std::max(0.0f, halfWidth - SLACK * m_options.cell);
  const int s = snap(from, need), t = snap(to, need);

  if (s < 0 || t < 0)
    return {};

  const std::vector<int> cells = search(s, t, halfWidth, need, barred);

  if (cells.empty())
    return {};

  if (narrows)
    findNarrows(cells, halfWidth, tight, *narrows);

  return pullStraight(cells, from, to, need, barred);
}

std::shared_ptr<CoarseGraph>
CoarseGraph::withEdges(const std::vector<Edge>& edges) const
{
  auto g = std::make_shared<CoarseGraph>(*this);
  std::vector<Edge> was = m_edges, now = edges;
  std::sort(was.begin(), was.end());
  std::sort(now.begin(), now.end());
  std::vector<Edge> gone, came;
  std::set_difference(
      was.begin(), was.end(), now.begin(), now.end(), std::back_inserter(gone));
  std::set_difference(
      now.begin(), now.end(), was.begin(), was.end(), std::back_inserter(came));
  g->m_edges = edges;

  if (gone.empty() && came.empty())
    return g;

  // What went: its cells plain again, then every edge still there that
  // reaches its box painted again, the least of those over each cell.
  const float c = m_options.cell;
  std::vector<Rect> cleared;

  for (const Edge& e : gone)
  {
    const Rect r = boxOf(e);
    cleared.push_back(r);
    const CellRange cells = m_grid.rangeOf(r.lo, r.hi);

    for (int y = cells.lo.y; y <= cells.hi.y; ++y)
      for (int x = cells.lo.x; x <= cells.hi.x; ++x)
        g->m_factor[m_grid.index(x, y)] = 1.0f;
  }

  g->m_least = 1.0f;

  for (const Edge& e : edges)
  {
    g->m_least = std::min(g->m_least, e.factor);
    const Rect r = boxOf(e);
    const bool near =
        std::any_of(cleared.begin(),
                    cleared.end(),
                    [&](const Rect& k)
                    {
                      return r.lo.x <= k.hi.x + c && k.lo.x <= r.hi.x + c &&
                             r.lo.y <= k.hi.y + c && k.lo.y <= r.hi.y + c;
                    });

    if (near || std::find(came.begin(), came.end(), e) != came.end())
      g->paint(e);
  }

  return g;
}

Rect CoarseGraph::boxOf(const Edge& e)
{
  return {.lo = glm::min(e.a, e.b) - 0.5f * e.width,
          .hi = glm::max(e.a, e.b) + 0.5f * e.width};
}

glm::vec2 CoarseGraph::centreOf(int i) const
{
  return m_grid.centreOf(i % m_grid.w, i / m_grid.w);
}

void CoarseGraph::findNarrows(const std::vector<int>& cells,
                              float halfWidth,
                              float tight,
                              std::vector<Pose2>& out) const
{
  const float c = m_options.cell;
  const std::size_t n = cells.size();
  const std::size_t span =
      std::max<std::size_t>(1, static_cast<std::size_t>(NARROW_SPAN / c));
  const std::size_t every =
      std::max<std::size_t>(1, static_cast<std::size_t>(NARROW_EVERY / c));
  const auto clearAt = [&](std::size_t k)
  { return (*m_clear)[static_cast<std::size_t>(cells[k])]; };
  std::size_t k = span;

  while (k + span < n)
  {
    if (clearAt(k) - halfWidth > tight)
    {
      ++k;
      continue;
    }

    std::size_t end = k;

    while (end + 1 + span < n && clearAt(end + 1) - halfWidth <= tight)
      ++end;

    std::size_t least = k;

    for (std::size_t j = k; j <= end; ++j)
      if (clearAt(j) < clearAt(least))
        least = j;

    std::vector<std::size_t> places;

    for (std::size_t j = least; j >= k + every && j >= every; j -= every)
      places.push_back(j - every);

    std::reverse(places.begin(), places.end());
    places.push_back(least);

    for (std::size_t j = least + every; j <= end; j += every)
      places.push_back(j);

    for (const std::size_t j : places)
      placeNarrow(cells, j, span, halfWidth, out);

    k = end + 1;
  }
}

int CoarseGraph::index(glm::vec2 p) const
{
  const glm::ivec2 c = m_grid.cellOf(p);
  return m_grid.contains(c) ? c.y * m_grid.w + c.x : -1;
}

bool CoarseGraph::isBarred(int i, std::span<const Bar> barred) const
{
  if (barred.empty())
    return false;

  const glm::vec2 c = centreOf(i);
  return std::ranges::any_of(barred,
                             [&](const Bar& b)
                             { return glm::length(c - b.centre) <= b.radius; });
}

bool CoarseGraph::isOpen(int i, float need) const
{
  return (*m_clear)[static_cast<std::size_t>(i)] >= need;
}

void CoarseGraph::paint(const Edge& e)
{
  const glm::vec2 d = e.b - e.a;
  const float dd = std::max(glm::dot(d, d), 1e-6f);
  const Rect box = boxOf(e);
  const CellRange cells = m_grid.rangeOf(box.lo, box.hi);

  for (int y = cells.lo.y; y <= cells.hi.y; ++y)
    for (int x = cells.lo.x; x <= cells.hi.x; ++x)
    {
      const glm::vec2 p = m_grid.centreOf(x, y);
      const float t = std::clamp(glm::dot(p - e.a, d) / dd, 0.0f, 1.0f);

      if (glm::length(e.a + t * d - p) <= 0.5f * e.width)
      {
        float& f = m_factor[m_grid.index(x, y)];
        f = std::min(f, e.factor);
      }
    }

  m_least = std::min(m_least, e.factor);
}

void CoarseGraph::placeNarrow(const std::vector<int>& cells,
                              std::size_t k,
                              std::size_t span,
                              float halfWidth,
                              std::vector<Pose2>& out) const
{
  const std::size_t n = cells.size();
  const glm::vec2 here = centreOf(cells[k]);
  const glm::vec2 d = centreOf(cells[std::min(k + span, n - 1)]) -
                      centreOf(cells[k >= span ? k - span : 0]);

  if (glm::dot(d, d) < 1e-6f)
    return;

  const float heading = std::atan2(d.y, d.x);
  const glm::vec2 nrm{-std::sin(heading), std::cos(heading)};
  float best = -1.0f, lo = 0.0f, hi = 0.0f;

  for (float o = -GAP_REACH; o <= GAP_REACH + 1e-4f; o += GAP_STEP)
  {
    const float v = clearance(here + nrm * o);

    if (v > best + 1e-4f)
    {
      best = v;
      lo = hi = o;
    }
    else if (v >= best - 1e-4f && o - hi <= GAP_JOIN)
      hi = o;
  }

  if (best >= halfWidth - HALF_DIAGONAL * m_options.cell)
    out.push_back({here + nrm * (0.5f * (lo + hi)), heading});
}

std::vector<glm::vec2>
CoarseGraph::pullStraight(const std::vector<int>& cells,
                          glm::vec2 from,
                          glm::vec2 to,
                          float need,
                          std::span<const Bar> barred) const
{
  const float c = m_options.cell;
  // Over ground of one price only, so a game's path isn't cut across.
  const auto sees = [&](glm::vec2 a, glm::vec2 b)
  {
    const int steps =
        static_cast<int>(std::ceil(glm::length(b - a) / (0.5f * c))) + 1;
    const int i0 = index(a);
    const float f0 = i0 < 0 ? 1.0f : m_factor[static_cast<std::size_t>(i0)];

    for (int k = 0; k <= steps; ++k)
    {
      const int i = index(a + (b - a) * (static_cast<float>(k) / steps));

      if (i < 0 || !isOpen(i, need) || isBarred(i, barred) ||
          m_factor[static_cast<std::size_t>(i)] != f0)
        return false;
    }

    return true;
  };
  std::vector<glm::vec2> out{from};
  std::size_t k = 0;

  while (k + 1 < cells.size())
  {
    std::size_t far = k + 1;
    const glm::vec2 a = centreOf(cells[k]);
    // The furthest cell seen, looked for in growing steps, then back.
    std::size_t step = 1;

    while (far + step < cells.size() && sees(a, centreOf(cells[far + step])))
    {
      far += step;
      step *= 2;
    }

    while (step > 1)
    {
      step /= 2;

      if (far + step < cells.size() && sees(a, centreOf(cells[far + step])))
        far += step;
    }

    out.push_back(centreOf(cells[far]));
    k = far;
  }

  out.back() = to;
  return out;
}

std::vector<int> CoarseGraph::search(int s,
                                     int t,
                                     float halfWidth,
                                     float need,
                                     std::span<const Bar> barred) const
{
  const float c = m_options.cell;
  const float least = m_least;
  const int w = m_grid.w;
  const int tx = t % w, ty = t / w;
  const auto hOf = [&](int i)
  {
    const float dx = static_cast<float>(std::abs(i % w - tx));
    const float dy = static_cast<float>(std::abs(i / w - ty));
    return (std::max(dx, dy) + SQRT2_LESS_ONE * std::min(dx, dy)) * c * least;
  };
  // The cells reached and the open heap's storage, kept by the thread: a
  // search allocates nothing once they've grown, and one that grew them past
  // the kept-scratch cap frees them. A table, not an array over the grid: a
  // town's grid is tens of millions of cells, and a search reaches few of
  // them.
  thread_local FlatHashMap<int, Reached> reached;
  thread_local std::vector<OpenCell> heap;
  reached.clear();
  MinHeap<OpenCell> q(heap);
  q.clear();
  reached[s] = {.g = 0.0f, .parent = -1};
  q.push({hOf(s), s});
  const float pref = std::max(m_options.preferOpen, 1e-3f);
  bool got = false;

  while (!q.empty())
  {
    const auto [f, i] = q.pop();
    const float gi = reached.find(i)->g;

    if (f > gi + hOf(i) + 1e-4f)
      continue;

    if (i == t)
    {
      got = true;
      break;
    }

    const int x = i % w, y = i / w;

    for (int k = 0; k < 8; ++k)
    {
      const int nx = x + NEIGHBOUR_X[k], ny = y + NEIGHBOUR_Y[k];

      if (!m_grid.contains({nx, ny}))
        continue;

      const int j = ny * w + nx;

      if (!isOpen(j, need) || isBarred(j, barred))
        continue;

      // Keeping off the walls where there's room: cells near them cost more.
      const float spare = (*m_clear)[static_cast<std::size_t>(j)] - halfWidth;
      const float near = 1.0f + m_options.openCost *
                                    std::clamp(1.0f - spare / pref, 0.0f, 1.0f);
      const float nd = gi + (k < 4 ? 1.0f : SQRT2) * c * near *
                                m_factor[static_cast<std::size_t>(j)];
      Reached& r = reached[j];

      if (nd < r.g)
      {
        r.g = nd;
        r.parent = i;
        q.push({nd + hOf(j), j});
      }
    }
  }

  std::vector<int> cells;

  if (got)
  {
    for (int i = t; i >= 0; i = reached.find(i)->parent)
      cells.push_back(i);

    std::reverse(cells.begin(), cells.end());
  }

  if (reached.bytes() > MAX_KEPT_SCRATCH_BYTES)
    reached = {};

  trimKept(heap);

  return cells;
}

int CoarseGraph::snap(glm::vec2 p, float need) const
{
  const int i0 = index(p);

  if (i0 < 0)
    return -1;

  if (isOpen(i0, need))
    return i0;

  const int r = static_cast<int>(std::ceil(SNAP_REACH / m_options.cell));
  const int x0 = i0 % m_grid.w, y0 = i0 / m_grid.w;
  int best = -1;
  int bestD = std::numeric_limits<int>::max();

  for (int dy = -r; dy <= r; ++dy)
    for (int dx = -r; dx <= r; ++dx)
    {
      const int x = x0 + dx, y = y0 + dy;

      if (!m_grid.contains({x, y}))
        continue;

      const int d = dx * dx + dy * dy;

      if (d < bestD && isOpen(y * m_grid.w + x, need))
      {
        bestD = d;
        best = y * m_grid.w + x;
      }
    }

  return best;
}

} // namespace sfs::nav
