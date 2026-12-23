#include "engine/runtime/navigation/laneGraph.h"

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <queue>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{

constexpr float INF = std::numeric_limits<float>::infinity();
/**
 * Metres across a cell of the lane index. Only how fast a lookup is depends
 * on it, never what it finds.
 */
constexpr float INDEX_CELL = 16.0f;
/** The least m/s anything is priced at, so no time is ever infinite. */
constexpr float LEAST_SPEED = 0.1f;

/**
 * The heading of a line at one end: along its first segment, or its last,
 * of any length.
 * @param line the line, two points or more
 * @param atEnd whether at its end rather than its start
 * @return radians
 */
float endHeading(std::span<const glm::vec2> line, bool atEnd)
{
  const std::size_t n = line.size();

  for (std::size_t k = 1; k < n; ++k)
  {
    const glm::vec2 d =
        atEnd ? line[n - k] - line[n - k - 1] : line[k] - line[k - 1];

    if (glm::dot(d, d) > 1.0e-8f)
      return std::atan2(d.y, d.x);
  }

  return 0.0f;
}

/**
 * The lane index's cell a point is in.
 * @param p the point
 * @return the cell, x and y
 */
glm::ivec2 cellOf(glm::vec2 p)
{
  return {static_cast<int>(std::floor(p.x / INDEX_CELL)),
          static_cast<int>(std::floor(p.y / INDEX_CELL))};
}

} // namespace

int LaneGraph::addLane(Lane lane)
{
  const int nodes = static_cast<int>(m_nodes.size());

  if (lane.line.size() < 2 || lane.from < 0 || lane.to < 0 ||
      lane.from >= nodes || lane.to >= nodes)
    return -1;

  lane.cost = std::max(lane.cost, 1.0e-3f);
  lane.speed = std::max(lane.speed, LEAST_SPEED);
  const int index = static_cast<int>(m_lanes.size());
  m_out[static_cast<std::size_t>(lane.from)].push_back(index);
  m_startGap =
      std::max(m_startGap,
               glm::distance(lane.line.front(),
                             m_nodes[static_cast<std::size_t>(lane.from)]));
  m_along.push_back(cumulativeLength(lane.line));
  m_startHeading.push_back(endHeading(lane.line, false));
  m_endHeading.push_back(endHeading(lane.line, true));
  m_widest = std::max(m_widest, lane.width);
  m_lanes.push_back(std::move(lane));
  this->index(index);
  return index;
}

int LaneGraph::addNode(glm::vec2 at)
{
  m_nodes.push_back(at);
  m_out.emplace_back();
  return static_cast<int>(m_nodes.size()) - 1;
}

std::size_t
LaneGraph::beside(glm::vec2 p, float reach, std::span<Beside> out) const
{
  std::size_t count = 0;

  if (out.empty())
    return 0;

  eachSegmentNear(
      p,
      reach,
      [&](int lane, int segment, float t)
      {
        const std::size_t l = static_cast<std::size_t>(lane);
        const std::size_t i = static_cast<std::size_t>(segment);
        const std::vector<glm::vec2>& line = m_lanes[l].line;
        const glm::vec2 on = glm::mix(line[i], line[i + 1], t);
        const float distance = glm::distance(p, on);

        if (distance > reach)
          return;

        const float along =
            m_along[l][i] + t * (m_along[l][i + 1] - m_along[l][i]);
        const glm::vec2 d = line[i + 1] - line[i];
        const float length = glm::length(d);
        const glm::vec2 way = length > 1.0e-6f ? d / length : glm::vec2(1, 0);
        const Beside found{.across = glm::dot(p - on, math::leftOf(way)) < 0.0f
                                         ? -distance
                                         : distance,
                           .along = along,
                           .distance = distance,
                           .lane = lane,
                           .way = way};
        // Of two spots of a lane as near, the one further back along it,
        // whichever cell it's met in first.
        const auto better = [](const Beside& a, const Beside& b)
        {
          return a.distance != b.distance ? a.distance < b.distance
                                          : a.along < b.along;
        };
        std::size_t far = 0;

        for (std::size_t k = 0; k < count; ++k)
        {
          if (out[k].lane == lane)
          {
            if (better(found, out[k]))
              out[k] = found;

            return;
          }

          if (better(out[far], out[k]))
            far = k;
        }

        if (count < out.size())
        {
          out[count++] = found;
          return;
        }

        if (better(found, out[far]))
          out[far] = found;
      });

  return count;
}

int LaneGraph::laneUnder(glm::vec2 p) const
{
  std::array<Beside, 16> near;
  const std::size_t count = beside(p, 0.5f * m_widest, near);
  int under = -1;
  float best = INF;

  for (std::size_t k = 0; k < count; ++k)
  {
    const Beside& b = near[k];
    const float half = 0.5f * m_lanes[static_cast<std::size_t>(b.lane)].width;

    if (b.distance > half || (b.distance == best && b.lane > under) ||
        b.distance > best)
      continue;

    under = b.lane;
    best = b.distance;
  }

  return under;
}

LaneGraph::Spot LaneGraph::nearest(glm::vec2 p, float within) const
{
  const std::vector<Spot> all = near(p, within, 0.0f);
  return all.empty() ? Spot{} : all.front();
}

std::optional<std::vector<LaneGraph::Stretch>>
LaneGraph::route(glm::vec2 from,
                 glm::vec2 to,
                 const Options& options,
                 FreeSeconds freeSeconds,
                 TurnSeconds turnSeconds) const
{
  if (m_lanes.empty())
    return std::nullopt;

  const std::vector<Spot> ons = near(from, options.reach, options.endSlack);
  const std::vector<Spot> offs = near(to, options.reach, options.endSlack);

  if (ons.empty() || offs.empty())
    return std::nullopt;

  float seconds = INF;
  std::vector<Piece> path =
      search(ons, offs, to, options, turnSeconds, seconds);

  if (path.empty())
    return std::nullopt;

  // Taken only when quicker than going there off the lanes, which takes at
  // least the straight line at Options::offSpeed.
  const float straight =
      glm::distance(from, to) / std::max(options.offSpeed, LEAST_SPEED);

  if (seconds >= straight && seconds >= freeSeconds(seconds))
    return std::nullopt;

  std::erase_if(path, [](const Piece& p) { return p.a1 - p.a0 < 1.0e-3f; });

  if (path.empty())
    return std::nullopt;

  std::vector<Stretch> out = stretchesOf(path, options);

  if (out.empty())
    return std::nullopt;

  return out;
}

template <typename Visit>
void LaneGraph::eachSegmentNear(glm::vec2 p, float reach, Visit&& visit) const
{
  if (m_cells.empty())
    return;

  const glm::ivec2 lo = glm::max(cellOf(p - reach) - m_cellsLo, glm::ivec2(0));
  const glm::ivec2 hi =
      glm::min(cellOf(p + reach) - m_cellsLo, m_cellsAcross - 1);

  for (int y = lo.y; y <= hi.y; ++y)
    for (int x = lo.x; x <= hi.x; ++x)
      for (const SegmentRef& ref :
           m_cells[static_cast<std::size_t>(y) *
                       static_cast<std::size_t>(m_cellsAcross.x) +
                   static_cast<std::size_t>(x)])
      {
        const std::vector<glm::vec2>& line =
            m_lanes[static_cast<std::size_t>(ref.lane)].line;
        const std::size_t i = static_cast<std::size_t>(ref.segment);
        visit(ref.lane, ref.segment, projectOnSegment(p, line[i], line[i + 1]));
      }
}

void LaneGraph::growIndex(glm::ivec2 lo, glm::ivec2 hi)
{
  // Grown by half as much again each side as it must hold, so adding lanes
  // one by one lays it again only a few times.
  if (!m_cells.empty())
  {
    lo = glm::min(lo, m_cellsLo);
    hi = glm::max(hi, m_cellsLo + m_cellsAcross - 1);
  }

  const glm::ivec2 room = (hi - lo + 1) / 2 + 1;
  m_cellsLo = lo - room;
  m_cellsAcross = hi - lo + 1 + 2 * room;
  m_cells.assign(static_cast<std::size_t>(m_cellsAcross.x) *
                     static_cast<std::size_t>(m_cellsAcross.y),
                 {});

  for (std::size_t l = 0; l + 1 < m_lanes.size(); ++l)
    index(static_cast<int>(l));
}

void LaneGraph::index(int lane)
{
  const std::vector<glm::vec2>& line =
      m_lanes[static_cast<std::size_t>(lane)].line;
  glm::vec2 lo = line.front();
  glm::vec2 hi = line.front();

  for (const glm::vec2 p : line)
  {
    lo = glm::min(lo, p);
    hi = glm::max(hi, p);
  }

  const glm::ivec2 cellLo = cellOf(lo);
  const glm::ivec2 cellHi = cellOf(hi);
  const glm::ivec2 indexHi = m_cellsLo + m_cellsAcross - 1;

  if (m_cells.empty() || glm::any(glm::lessThan(cellLo, m_cellsLo)) ||
      glm::any(glm::greaterThan(cellHi, indexHi)))
  {
    growIndex(cellLo, cellHi);
    // growIndex() indexes every lane but this last one, which goes on below.
  }

  for (std::size_t k = 0; k + 1 < line.size(); ++k)
  {
    const glm::ivec2 a = cellOf(glm::min(line[k], line[k + 1])) - m_cellsLo;
    const glm::ivec2 b = cellOf(glm::max(line[k], line[k + 1])) - m_cellsLo;

    for (int y = a.y; y <= b.y; ++y)
      for (int x = a.x; x <= b.x; ++x)
        m_cells[static_cast<std::size_t>(y) *
                    static_cast<std::size_t>(m_cellsAcross.x) +
                static_cast<std::size_t>(x)]
            .push_back({lane, static_cast<int>(k)});
  }
}

std::vector<glm::vec2> LaneGraph::lineOf(const Piece& piece) const
{
  const std::vector<glm::vec2>& line =
      m_lanes[static_cast<std::size_t>(piece.lane)].line;
  const std::vector<float>& along =
      m_along[static_cast<std::size_t>(piece.lane)];
  std::vector<glm::vec2> out{pointAt(piece.lane, piece.a0)};

  for (std::size_t k = 0; k < line.size(); ++k)
    if (along[k] > piece.a0 && along[k] < piece.a1)
      out.push_back(line[k]);

  out.push_back(pointAt(piece.lane, piece.a1));
  return out;
}

std::vector<LaneGraph::Spot>
LaneGraph::near(glm::vec2 p, float reach, float slack) const
{
  std::vector<Spot> out;

  if (m_cells.empty())
    return out;

  // Each lane's nearest spot, its segment kept so that of two at the same
  // distance the earlier is taken, as a scan of its segments in order would.
  std::vector<Spot> best(m_lanes.size(), Spot{-1, 0.0f, INF});
  std::vector<int> segmentOf(m_lanes.size(), -1);
  std::vector<int> found;
  float nearest = INF;
  const glm::ivec2 c = cellOf(p) - m_cellsLo;
  const glm::ivec2 last = m_cellsAcross - 1;
  // The rings that hold any of the index's cells.
  const int first = std::max({-c.x, c.x - last.x, -c.y, c.y - last.y, 0});
  const int rings = std::max({c.x, last.x - c.x, c.y, last.y - c.y, 0});

  // Rings of cells out from the point's own: every point of ring r is at
  // least (r - 1) cells from it, so once that's past the reach, or past the
  // nearest found and its slack, nothing further is wanted.
  for (int r = first; r <= rings; ++r)
  {
    if (static_cast<float>(r - 1) * INDEX_CELL >
        std::min(reach, nearest + slack))
      break;

    for (int y = c.y - r; y <= c.y + r; ++y)
    {
      if (y < 0 || y >= m_cellsAcross.y)
        continue;

      const bool edgeRow = y == c.y - r || y == c.y + r;
      const int step = edgeRow ? 1 : 2 * r;

      for (int x = c.x - r; x <= c.x + r; x += std::max(step, 1))
      {
        if (x < 0 || x >= m_cellsAcross.x)
          continue;

        for (const SegmentRef& ref :
             m_cells[static_cast<std::size_t>(y) *
                         static_cast<std::size_t>(m_cellsAcross.x) +
                     static_cast<std::size_t>(x)])
        {
          const std::size_t l = static_cast<std::size_t>(ref.lane);
          const std::size_t i = static_cast<std::size_t>(ref.segment);
          const std::vector<glm::vec2>& line = m_lanes[l].line;
          const float t = projectOnSegment(p, line[i], line[i + 1]);
          const float distance =
              glm::distance(p, glm::mix(line[i], line[i + 1], t));
          Spot& s = best[l];

          if (distance > s.distance ||
              (distance == s.distance && ref.segment >= segmentOf[l]))
            continue;

          if (s.lane < 0)
            found.push_back(ref.lane);

          s = {ref.lane,
               m_along[l][i] + t * glm::distance(line[i], line[i + 1]),
               distance};
          segmentOf[l] = ref.segment;

          if (distance <= reach)
            nearest = std::min(nearest, distance);
        }
      }
    }
  }

  for (const int l : found)
  {
    const Spot& s = best[static_cast<std::size_t>(l)];

    if (s.distance <= reach && s.distance <= nearest + slack)
      out.push_back(s);
  }

  std::sort(out.begin(),
            out.end(),
            [](const Spot& a, const Spot& b)
            {
              return a.distance != b.distance ? a.distance < b.distance
                                              : a.lane < b.lane;
            });
  return out;
}

glm::vec2 LaneGraph::pointAt(int lane, float along) const
{
  return pointAlong(m_lanes[static_cast<std::size_t>(lane)].line,
                    m_along[static_cast<std::size_t>(lane)],
                    along);
}

std::vector<LaneGraph::Piece> LaneGraph::search(const std::vector<Spot>& ons,
                                                const std::vector<Spot>& offs,
                                                glm::vec2 to,
                                                const Options& options,
                                                TurnSeconds turnSeconds,
                                                float& seconds) const
{
  // Edge-based: a state is a lane driven to its end (the goal's state is
  // past the last), so a turn's price sits on the step from one lane to the
  // next. The heuristic is the straight line to the goal from wherever the
  // lanes leaving the lane's node may start, at the least seconds a metre
  // anywhere, on the lanes or off them: never more than what's left.
  const std::size_t goal = m_lanes.size();
  const float offPerMetre = 1.0f / std::max(options.offSpeed, LEAST_SPEED);
  float least = offPerMetre;

  for (std::size_t l = 0; l < m_lanes.size(); ++l)
    least = std::min(least, secondsPerMetre(static_cast<int>(l), options));

  std::vector<float> g(goal + 1, INF);
  // The state each was reached from: -1 from the start.
  std::vector<int> before(goal + 1, -1);
  std::vector<Piece> came(goal + 1);
  // Each open entry: its f, its g when it was queued, and its state.
  using Item = std::tuple<float, float, std::size_t>;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> open;
  const auto lengthOf = [&](int lane)
  { return m_along[static_cast<std::size_t>(lane)].back(); };
  const auto reach = [&](std::size_t state, float cost, int from, Piece piece)
  {
    if (cost >= g[state])
      return;

    g[state] = cost;
    before[state] = from;
    came[state] = piece;
    const float h =
        state == goal
            ? 0.0f
            : least *
                  std::max(
                      glm::distance(
                          m_nodes[static_cast<std::size_t>(m_lanes[state].to)],
                          to) -
                          m_startGap,
                      0.0f);
    open.push({cost + h, cost, state});
  };
  // Off a lane at each spot on it past `a0`, `cost` so far at `a0`.
  const auto offFrom = [&](int lane, float a0, float cost, int from)
  {
    for (const Spot& off : offs)
      if (off.lane == lane && off.along >= a0)
        reach(goal,
              cost + (off.along - a0) * secondsPerMetre(lane, options) +
                  off.distance * offPerMetre,
              from,
              Piece{lane, a0, off.along});
  };

  for (const Spot& on : ons)
  {
    const float start = on.distance * offPerMetre;
    offFrom(on.lane, on.along, start, -1);
    reach(static_cast<std::size_t>(on.lane),
          start + (lengthOf(on.lane) - on.along) *
                      secondsPerMetre(on.lane, options),
          -1,
          Piece{on.lane, on.along, lengthOf(on.lane)});
  }

  // The heuristic needn't be consistent (a lane's start is anywhere within
  // m_startGap of its node), so a state found quicker is opened again, and
  // the goal is settled only when it's taken from the open list.
  while (!open.empty())
  {
    const auto [f, queued, state] = open.top();
    open.pop();

    if (state == goal)
      break;

    if (queued > g[state])
      continue;

    const Lane& lane = m_lanes[state];
    const int l = static_cast<int>(state);

    for (const int m : m_out[static_cast<std::size_t>(lane.to)])
    {
      const float turn = turnAt(l, m);

      // Never back the way it came at a node.
      if (m_lanes[static_cast<std::size_t>(m)].to == lane.from &&
          turn > 0.5f * PI)
        continue;

      const float priced =
          turn > options.corner
              ? std::max(
                    turnSeconds(turn, speedOf(l, options), speedOf(m, options)),
                    0.0f)
              : 0.0f;
      const float c = g[state] + priced;
      offFrom(m, 0.0f, c, l);
      reach(static_cast<std::size_t>(m),
            c + lengthOf(m) * secondsPerMetre(m, options),
            l,
            Piece{m, 0.0f, lengthOf(m)});
    }
  }

  if (g[goal] == INF)
    return {};

  seconds = g[goal];
  std::vector<Piece> path{came[goal]};

  for (int n = before[goal]; n != -1; n = before[static_cast<std::size_t>(n)])
  {
    // A chain longer than the lanes would loop: it can't, the times being
    // positive, but it's never followed round.
    if (path.size() > goal)
      return {};

    path.push_back(came[static_cast<std::size_t>(n)]);
  }

  std::reverse(path.begin(), path.end());
  return path;
}

float LaneGraph::secondsPerMetre(int lane, const Options& options) const
{
  return m_lanes[static_cast<std::size_t>(lane)].cost / speedOf(lane, options);
}

float LaneGraph::speedOf(int lane, const Options& options) const
{
  return std::max(
      std::min(m_lanes[static_cast<std::size_t>(lane)].speed, options.topSpeed),
      LEAST_SPEED);
}

std::vector<LaneGraph::Stretch>
LaneGraph::stretchesOf(const std::vector<Piece>& path,
                       const Options& options) const
{
  // Pieces running on join one stretch; at a corner the stretch ends, each
  // side cut back to leave room for the turn, and the first starts and the
  // last ends Options::lead in from where it gets on and off.
  std::vector<Stretch> out;
  std::vector<glm::vec2> points;
  Stretch current;
  const auto finish = [&](float cutStart, float cutEnd)
  {
    const float end = cumulativeLength(points).back() - cutEnd;

    if (end - cutStart >= options.least && end > cutStart)
    {
      Stretch s = current;
      s.from = cutStart;
      s.line = std::move(points);
      s.to = end;
      out.push_back(std::move(s));
    }

    points.clear();
  };
  std::vector<std::vector<glm::vec2>> lines;
  lines.reserve(path.size());

  for (const Piece& piece : path)
    lines.push_back(lineOf(piece));

  float cutStart = options.lead;

  for (std::size_t i = 0; i < path.size(); ++i)
  {
    const Lane& lane = m_lanes[static_cast<std::size_t>(path[i].lane)];
    const std::vector<glm::vec2>& line = lines[i];

    if (points.empty())
    {
      current = Stretch{};
      current.speed = lane.speed;
    }

    current.speed = std::min(current.speed, lane.speed);

    if (current.tags.empty() || current.tags.back() != lane.tag)
      current.tags.push_back(lane.tag);

    points.insert(
        points.end(), line.begin() + (points.empty() ? 0 : 1), line.end());

    if (i + 1 == path.size())
    {
      finish(cutStart, options.lead);
      continue;
    }

    const float turn = std::abs(math::wrapAngle(
        endHeading(lines[i + 1], false) - endHeading(line, true)));

    if (turn <= options.corner)
      continue;

    // Room for a turn of the rig's radius through that angle, and a little
    // more.
    const float cut =
        options.radius * std::tan(0.5f * std::min(turn, options.cutTurnMost)) +
        options.cornerRoom;
    finish(cutStart, cut);
    cutStart = cut;
  }

  return out;
}

float LaneGraph::turnAt(int from, int to) const
{
  return std::abs(
      math::wrapAngle(m_startHeading[static_cast<std::size_t>(to)] -
                      m_endHeading[static_cast<std::size_t>(from)]));
}

} // namespace sfs::nav
