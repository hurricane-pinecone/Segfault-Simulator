#include "engine/runtime/navigation/coarseGraph.h"

#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/distanceField.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <queue>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{
// The cost standing for a cell not reached.
constexpr float FAR = 1.0e12f;
// Metres either side across a narrow its middle is looked for over.
constexpr float GAP_REACH = 1.5f;
// Metres between the places across a narrow its clearance is looked at.
constexpr float GAP_STEP = 0.05f;
// Metres apart two places as clear as the clearest are taken as one stretch:
// one step, and a little over for rounding.
constexpr float GAP_JOIN = 0.051f;
// A cell's half diagonal, in cells, rounded up: a solid's surface lies within
// this of the middle of a cell it touches.
constexpr float HALF_DIAGONAL = 0.71f;
// Metres between the poses a long narrow is threaded by.
constexpr float NARROW_EVERY = 5.0f;
// Metres either side along a way its direction at a narrow is taken over.
constexpr float NARROW_SPAN = 1.5f;
// Cells a corridor's search keeps room for at first.
constexpr std::size_t REACHED_RESERVE = 4096;
// In cells, how much less than an agent's half width a corridor's cells may
// keep from a solid: the grid tells clearance to within half a diagonal, and
// a corridor is a guide, never the check, so it's a little optimistic.
constexpr float SLACK = 0.35f;
// Metres from a corridor's end an open cell is looked for, as for a start
// beside a wall.
constexpr float SNAP_REACH = 4.0f;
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
  g->m_w =
      std::max(1, static_cast<int>(std::ceil((area.hi.x - area.lo.x) / c)));
  g->m_h =
      std::max(1, static_cast<int>(std::ceil((area.hi.y - area.lo.y) / c)));
  const int w = g->m_w, h = g->m_h;
  std::vector<uint8_t> solid;
  // Every cell a solid touches, so thin rails and posts never slip between
  // cells' middles. The clearance is to the nearest such cell's middle, as a
  // solid's surface lies within half a diagonal of it either way.
  space.raster(
      area.lo, c, w, h, options.rasterInflate + HALF_DIAGONAL * c, solid);
  g->m_clear =
      std::make_shared<const std::vector<float>>(distanceField(solid, w, h, c));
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
                                          float tight) const
{
  const float need = std::max(0.0f, halfWidth - SLACK * m_options.cell);
  const int s = snap(from, need), t = snap(to, need);

  if (s < 0 || t < 0)
    return {};

  const std::vector<int> cells = search(s, t, halfWidth, need);

  if (cells.empty())
    return {};

  if (narrows)
    findNarrows(cells, halfWidth, tight, *narrows);

  return pullStraight(cells, from, to, need);
}

std::shared_ptr<CoarseGraph>
CoarseGraph::withEdges(const std::vector<Edge>& edges) const
{
  auto g = std::make_shared<CoarseGraph>(*this);
  const auto less = [](const Edge& x, const Edge& y)
  {
    return std::tie(x.a.x, x.a.y, x.b.x, x.b.y, x.factor, x.width) <
           std::tie(y.a.x, y.a.y, y.b.x, y.b.y, y.factor, y.width);
  };
  std::vector<Edge> was = m_edges, now = edges;
  std::sort(was.begin(), was.end(), less);
  std::sort(now.begin(), now.end(), less);
  std::vector<Edge> gone, came;
  std::set_difference(was.begin(),
                      was.end(),
                      now.begin(),
                      now.end(),
                      std::back_inserter(gone),
                      less);
  std::set_difference(now.begin(),
                      now.end(),
                      was.begin(),
                      was.end(),
                      std::back_inserter(came),
                      less);
  g->m_edges = edges;

  if (gone.empty() && came.empty())
    return g;

  // What went: its cells plain again, then every edge still there that
  // reaches its box painted again, the least of those over each cell.
  const float c = m_options.cell;
  const auto boxOf = [](const Edge& e)
  {
    return Rect{glm::min(e.a, e.b) - 0.5f * e.width,
                glm::max(e.a, e.b) + 0.5f * e.width};
  };
  std::vector<Rect> cleared;

  for (const Edge& e : gone)
  {
    const Rect r = boxOf(e);
    cleared.push_back(r);
    const glm::ivec2 lo = glm::ivec2(glm::floor((r.lo - m_area.lo) / c));
    const glm::ivec2 hi = glm::ivec2(glm::floor((r.hi - m_area.lo) / c));

    for (int y = std::max(lo.y, 0); y <= std::min(hi.y, m_h - 1); ++y)
      for (int x = std::max(lo.x, 0); x <= std::min(hi.x, m_w - 1); ++x)
        g->m_factor[static_cast<std::size_t>(y) * m_w + x] = 1.0f;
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

glm::vec2 CoarseGraph::centreOf(int i) const
{
  return m_area.lo +
         (glm::vec2(static_cast<float>(i % m_w), static_cast<float>(i / m_w)) +
          0.5f) *
             m_options.cell;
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
  const glm::ivec2 c = glm::ivec2(glm::floor((p - m_area.lo) / m_options.cell));

  if (c.x < 0 || c.y < 0 || c.x >= m_w || c.y >= m_h)
    return -1;

  return c.y * m_w + c.x;
}

bool CoarseGraph::isOpen(int i, float need) const
{
  return (*m_clear)[static_cast<std::size_t>(i)] >= need;
}

void CoarseGraph::paint(const Edge& e)
{
  const float c = m_options.cell;
  const glm::vec2 d = e.b - e.a;
  const float dd = std::max(glm::dot(d, d), 1e-6f);
  const glm::ivec2 lo = glm::ivec2(
      glm::floor((glm::min(e.a, e.b) - 0.5f * e.width - m_area.lo) / c));
  const glm::ivec2 hi = glm::ivec2(
      glm::floor((glm::max(e.a, e.b) + 0.5f * e.width - m_area.lo) / c));

  for (int y = std::max(lo.y, 0); y <= std::min(hi.y, m_h - 1); ++y)
    for (int x = std::max(lo.x, 0); x <= std::min(hi.x, m_w - 1); ++x)
    {
      const glm::vec2 p = m_area.lo + (glm::vec2(x, y) + 0.5f) * c;
      const float t = std::clamp(glm::dot(p - e.a, d) / dd, 0.0f, 1.0f);

      if (glm::length(e.a + t * d - p) <= 0.5f * e.width)
      {
        float& f = m_factor[static_cast<std::size_t>(y) * m_w + x];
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

std::vector<glm::vec2> CoarseGraph::pullStraight(const std::vector<int>& cells,
                                                 glm::vec2 from,
                                                 glm::vec2 to,
                                                 float need) const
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

      if (i < 0 || !isOpen(i, need) ||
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

std::vector<int>
CoarseGraph::search(int s, int t, float halfWidth, float need) const
{
  const float c = m_options.cell;
  const float least = m_least;
  const int tx = t % m_w, ty = t / m_w;
  const auto hOf = [&](int i)
  {
    const float dx = static_cast<float>(std::abs(i % m_w - tx));
    const float dy = static_cast<float>(std::abs(i / m_w - ty));
    return (std::max(dx, dy) + 0.41421356f * std::min(dx, dy)) * c * least;
  };
  struct Reached
  {
    float g = FAR;
    int parent = -1;
  };
  std::unordered_map<int, Reached> reached;
  reached.reserve(REACHED_RESERVE);
  const auto gOf = [&](int i)
  {
    const auto it = reached.find(i);
    return it == reached.end() ? FAR : it->second.g;
  };
  using Item = std::pair<float, int>;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> q;
  reached[s] = {0.0f, -1};
  q.push({hOf(s), s});
  static const int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
  static const int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
  const float pref = std::max(m_options.preferOpen, 1e-3f);
  bool got = false;

  while (!q.empty())
  {
    const auto [f, i] = q.top();
    q.pop();
    const float gi = gOf(i);

    if (f > gi + hOf(i) + 1e-4f)
      continue;

    if (i == t)
    {
      got = true;
      break;
    }

    const int x = i % m_w, y = i / m_w;

    for (int k = 0; k < 8; ++k)
    {
      const int nx = x + dx[k], ny = y + dy[k];

      if (nx < 0 || ny < 0 || nx >= m_w || ny >= m_h)
        continue;

      const int j = ny * m_w + nx;

      if (!isOpen(j, need))
        continue;

      // Keeping off the walls where there's room: cells near them cost more.
      const float spare = (*m_clear)[static_cast<std::size_t>(j)] - halfWidth;
      const float near = 1.0f + m_options.openCost *
                                    std::clamp(1.0f - spare / pref, 0.0f, 1.0f);
      const float nd = gi + (k < 4 ? 1.0f : 1.41421356f) * c * near *
                                m_factor[static_cast<std::size_t>(j)];
      Reached& r = reached[j];

      if (nd < r.g)
      {
        r = {nd, i};
        q.push({nd + hOf(j), j});
      }
    }
  }

  if (!got)
    return {};

  std::vector<int> cells;

  for (int i = t; i >= 0; i = reached[i].parent)
    cells.push_back(i);

  std::reverse(cells.begin(), cells.end());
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
  const int x0 = i0 % m_w, y0 = i0 / m_w;
  int best = -1;
  int bestD = std::numeric_limits<int>::max();

  for (int dy = -r; dy <= r; ++dy)
    for (int dx = -r; dx <= r; ++dx)
    {
      const int x = x0 + dx, y = y0 + dy;

      if (x < 0 || y < 0 || x >= m_w || y >= m_h)
        continue;

      const int d = dx * dx + dy * dy;

      if (d < bestD && isOpen(y * m_w + x, need))
      {
        bestD = d;
        best = y * m_w + x;
      }
    }

  return best;
}

} // namespace sfs::nav
