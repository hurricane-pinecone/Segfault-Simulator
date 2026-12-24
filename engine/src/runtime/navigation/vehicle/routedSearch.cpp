#include "routedSearch.h"

#include "engine/core/math/angles.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/search.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "obstacleHeuristic.h"
#include "searchScratch.h"
#include "shots.h"
#include "turningGuide.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Turning radii a plan's bounds reach past its costmap, start and goals. */
constexpr float BOUNDS_RADII = 4.0f;

/**
 * How much more the way may cost turning gently than at full lock: past it,
 * the rig would go a long way round only to turn gently.
 */
constexpr float GENTLE_COST = 1.3f;

/** Bounded searches' budgets (Tunables::areaBudget) a guided one may take. */
constexpr uint32_t GUIDED_AREAS = 4;

/**
 * Rounds of alternating projections between a passage's two sides, from the
 * stretch's tightest point: walls and posts settle in two.
 */
constexpr int PASSAGE_ROUNDS = 4;

/**
 * The most nodes an area grows in a row without coming nearer its goal while a
 * guide can still be made: ones that find a way seldom take 400.
 */
constexpr uint32_t STALL = 512;

} // namespace

RoutedSearch::RoutedSearch(const RigCheck& rig,
                           Guiding guiding,
                           const std::function<void(const Way&)>& partial,
                           PlanStats& stats)
    : m_guide(guiding.made), m_guiding(std::move(guiding)), m_partial(partial),
      m_rig(rig), m_scratch(*SearchScratch::take()), m_shots(rig, m_scratch),
      m_stats(stats)
{
  const PlanRequest& q = rig.request;
  m_budget = std::max<uint32_t>(q.nodeBudget, 1);
  m_bounds = boundsOf(rig);
  m_longTrip = isLongTrip(q);
  // Bounded searches go at the fine cells; the field is downsampled on a
  // long trip, as is the whole-trip search's first go.
  float downsampled = 0.0f;
  cellsOf(rig, false, m_cell, m_heuristicCell);
  cellsOf(rig, m_longTrip, downsampled, m_heuristicCell);
  m_linedIn.assign(2 * q.goals.size(), 0);
  m_nodesBefore = m_stats.nodes;

  // THE start of every walk of the plan: getting out of a touch it stands
  // in, the shapes it's let off shared by every walk.
  m_start = rig.startWalk(q.from, q.hitch);

  if (m_start.escape > 0.0f)
    m_start.startIn = rig.startOf(q.from, q.hitch, {});

  if (!m_start.startIn)
    m_start.escape = 0.0f;

  m_at = q.from;
  m_walk = m_start;
  m_way.poses.assign(1, q.from);
  m_way.g.assign(1, 0.0f);
  m_way.hitch.assign(1, q.hitch);

  m_scratch.goalPoses.reserve(q.goals.size());

  for (const Goal& g : q.goals)
    m_scratch.goalPoses.push_back(g.pose);

  // The agent's kept field when no other plan holds it, else the thread's
  // own.
  if (q.heuristicKeep)
  {
    std::unique_lock lock(q.heuristicKeep->mutex, std::try_to_lock);

    if (lock.owns_lock())
    {
      m_keepLock = std::move(lock);
      std::unique_ptr<ObstacleHeuristic>& field = q.heuristicKeep->field;

      if (!field)
        field = std::make_unique<ObstacleHeuristic>();

      m_field = field.get();
    }
  }

  if (m_field)
    return;

  if (!m_scratch.heuristic)
    m_scratch.heuristic = std::make_unique<ObstacleHeuristic>();

  m_field = m_scratch.heuristic.get();
}

RoutedSearch::~RoutedSearch() { SearchScratch::give(&m_scratch); }

Rect RoutedSearch::boundsOf(const RigCheck& rig)
{
  const PlanRequest& q = rig.request;
  // Kept to an area, it reaches no further than its start and goals.
  const float reach =
      q.within ? 0.0f : std::max({rig.length, rig.reachX, rig.reachY, 1.0f});
  Rect area{q.from.position - reach, q.from.position + reach};

  for (const Goal& g : q.goals)
  {
    area.lo = glm::min(area.lo, g.pose.position - reach);
    area.hi = glm::max(area.hi, g.pose.position + reach);
  }

  if (q.within)
  {
    area.lo = glm::min(area.lo, q.within->lo);
    area.hi = glm::max(area.hi, q.within->hi);
    return area;
  }

  if (rig.map && rig.map->shapeCount() > 0)
  {
    const Rect& shapes = rig.map->bounds();
    area.lo = glm::min(area.lo, shapes.lo);
    area.hi = glm::max(area.hi, shapes.hi);
  }

  const float grow = BOUNDS_RADII * std::max(rig.minRadius, 1.0f);
  area.lo -= grow;
  area.hi += grow;
  return area;
}

std::shared_ptr<const TurningGuide> RoutedSearch::lockGuide() const
{
  return m_lockGuide && m_lockGuide->from() == m_rig.request.from ? m_lockGuide
                                                                  : nullptr;
}

SearchEnd RoutedSearch::run(Way& found, std::vector<Hit>& blockers)
{
  const SearchEnd end = searchTiers(found, blockers);
  countSettled();
  m_stats.shots += m_shots.walked() + m_searchShots;
  return end;
}

float RoutedSearch::alongRoute(glm::vec2 p, float from, float to) const
{
  const std::vector<RouteCorner>& route = m_scratch.route;
  float nearest = FOREVER;
  float best = from;

  for (std::size_t k = 1; k < route.size(); ++k)
  {
    const RouteCorner& a = route[k - 1];
    const RouteCorner& b = route[k];

    if (b.s < from || a.s > to)
      continue;

    const float t = projectOnSegment(p, a.pose.position, b.pose.position);
    const float at = std::clamp(a.s + t * (b.s - a.s), from, to);
    const float share = b.s > a.s ? (at - a.s) / (b.s - a.s) : 0.0f;
    const float off =
        glm::distance(p, glm::mix(a.pose.position, b.pose.position, share));

    if (off >= nearest)
      continue;

    nearest = off;
    best = at;
  }

  return best;
}

void RoutedSearch::append(const Way& piece)
{
  if (piece.links.empty())
    return;

  extend(m_way, piece);

  // The walk carried on along it, exactly as the search walked it: checked
  // only while it's still getting out of a touch, as only that changes it.
  const bool check = m_walk.escape > 0.0f;

  for (std::size_t k = 0; k < piece.links.size(); ++k)
    m_rig.walk(piece.poses[k], piece.links[k], check, m_walk);

  m_at = m_walk.end;
}

void RoutedSearch::appendCurve(const std::vector<Segment>& segs,
                               const RigCheck::Walk& end)
{
  m_way.links.push_back(segs);
  m_way.curves.push_back(1);
  m_way.poses.push_back(end.end);
  m_way.g.push_back(end.cost);
  m_way.hitch.push_back(end.hitch);
  m_walk = end;
  m_at = end.end;
}

bool RoutedSearch::backInto(std::size_t k)
{
  std::vector<RouteCorner>& route = m_scratch.route;
  const Goal& goal = m_rig.request.goals[static_cast<std::size_t>(m_routed)];
  RigCheck::Walk end;

  if (!m_shots.shootIn(m_walk, m_at, goal, -1, m_scratch.shot, end))
  {
    route[k].backIn = false;
    return false;
  }

  appendCurve(m_scratch.shot, end);
  m_way.goal = m_routed;
  m_next = k + 1;
  return true;
}

void RoutedSearch::cellsOf(const RigCheck& rig,
                           bool downsampled,
                           float& cell,
                           float& heuristicCell)
{
  const Tunables& t = rig.request.tunables;
  cell = std::max(t.cell, 0.05f);

  if (rig.minRadius < 2.0f * cell)
    cell = std::max(0.25f * rig.minRadius, 0.1f);

  heuristicCell = std::max(t.heuristicCell, 0.1f);

  if (!downsampled)
    return;

  cell *= 2.0f;
  heuristicCell = std::max(
      heuristicCell,
      std::min(2.0f * heuristicCell, ObstacleHeuristic::widestCell(rig)));
}

float RoutedSearch::clearanceAt(glm::vec2 p, float most) const
{
  float d = m_rig.map ? m_rig.map->clearance(p) : most;

  if (m_rig.overlay && !m_rig.overlay->empty())
    d = std::min(d, m_rig.overlay->distance(p, most));

  return d;
}

SearchContext RoutedSearch::contextOf(const Rect& area,
                                      float cell,
                                      std::span<const Goal> goals,
                                      float base)
{
  return SearchContext{.area = area,
                       .cell = cell,
                       .from = m_at,
                       .goals = goals,
                       .heuristicCell = m_heuristicCell,
                       .kept = &m_kept,
                       .obstacle = m_field,
                       .obstacleBase = base,
                       .rig = m_rig,
                       .scratch = &m_scratch,
                       .start = m_walk};
}

void RoutedSearch::countSettled()
{
  if (!m_fieldUp)
    return;

  const uint32_t settled = m_field->settled();
  m_stats.heuristicCells += settled - std::min(m_settledBefore, settled);
  m_settledBefore = settled;
}

bool RoutedSearch::curveToCorner()
{
  const std::vector<RouteCorner>& route = m_scratch.route;
  const float lead = roomBetween(m_at.position, route[m_next].pose.position) -
                     route[m_next].room;
  // The goal's own corner is the goal's curve's (curveToGoal()), and no curve
  // goes past a narrow passage's line-up pose nor the back-in pose.
  const std::size_t through = nextThrough();
  const std::size_t last = std::min(through, route.size() - 2);

  for (std::size_t k = last + 1; k-- > m_next;)
  {
    const Goal corner{.pose = route[k].pose};
    RigCheck::Walk end;

    if (!m_shots.shoot(
            m_walk, m_at, corner, FOREVER, nullptr, m_scratch.shot, end) ||
        !keepsRoom(end, lead + route[k].room))
      continue;

    appendCurve(m_scratch.shot, end);
    m_next = k + 1;

    if (k == through)
      driveOn(k);

    return true;
  }

  return false;
}

bool RoutedSearch::curveToGoal(bool alongRoute)
{
  const std::vector<Goal>& goals = m_rig.request.goals;
  const std::vector<RouteCorner>& route = m_scratch.route;

  // Along the route, every goal's curve is held to the room the route keeps
  // on to its end, and a narrow passage ahead is lined up for first, as is
  // the back-in pose.
  float legs = 0.0f;

  if (alongRoute)
  {
    if (nextThrough() < route.size())
      return false;

    legs = roomBetween(m_at.position, route[m_next].pose.position) -
           route[m_next].room + route.back().room;
  }

  for (std::size_t gi = 0; gi < goals.size(); ++gi)
  {
    RigCheck::Walk end;

    if (!m_shots.shoot(m_walk,
                       m_at,
                       goals[gi],
                       FOREVER,
                       &m_linedIn[2 * gi],
                       m_scratch.shot,
                       end) ||
        (alongRoute && !keepsRoom(end, legs)))
      continue;

    appendCurve(m_scratch.shot, end);
    m_way.goal = static_cast<int>(gi);
    return true;
  }

  return false;
}

bool RoutedSearch::driveOn(std::size_t k)
{
  if (m_scratch.route[k].backIn)
    return backInto(k);

  return driveThrough(k);
}

bool RoutedSearch::driveThrough(std::size_t k)
{
  std::vector<RouteCorner>& route = m_scratch.route;
  const Segment straight{
      1, glm::distance(m_at.position, route[k + 1].pose.position), 0.0f, 0.0f};
  RigCheck::Walk end = m_walk;

  if (!m_rig.walk(m_at, std::span<const Segment>(&straight, 1), true, end))
  {
    route[k].through = false;
    return false;
  }

  m_scratch.shot.assign(1, straight);
  appendCurve(m_scratch.shot, end);
  m_next = k + 2;
  return true;
}

void RoutedSearch::extend(Way& way, const Way& piece)
{
  const float offset = way.g.back();

  for (std::size_t k = 1; k < piece.poses.size(); ++k)
  {
    way.poses.push_back(piece.poses[k]);
    way.g.push_back(offset + piece.g[k]);
    way.hitch.push_back(piece.hitch[k]);
  }

  // A link past the piece's marks is one its search built.
  way.curves.resize(way.links.size(), 0);
  way.links.insert(way.links.end(), piece.links.begin(), piece.links.end());
  way.curves.insert(
      way.curves.end(),
      piece.curves.begin(),
      piece.curves.begin() + static_cast<std::ptrdiff_t>(std::min(
                                 piece.curves.size(), piece.links.size())));
  way.curves.resize(way.links.size(), 0);
}

void RoutedSearch::fieldAt(float heuristicCell)
{
  countSettled();
  const PlanRequest& q = m_rig.request;
  m_heuristicCell = heuristicCell;
  m_field->reset(m_rig,
                 m_bounds,
                 heuristicCell,
                 m_scratch.goalPoses,
                 q.from.position,
                 m_start.startIn != nullptr);
  m_settledBefore = m_field->settled();
  m_fieldUp = true;
}

bool RoutedSearch::hasSolids() const
{
  return (m_rig.map && m_rig.map->shapeCount() > 0) ||
         (m_rig.overlay && !m_rig.overlay->empty());
}

bool RoutedSearch::isLongTrip(const PlanRequest& q)
{
  if (q.goalTest || q.goals.empty())
    return false;

  float nearest = FOREVER;

  for (const Goal& g : q.goals)
    nearest =
        std::min(nearest, glm::distance(q.from.position, g.pose.position));

  return nearest > q.tunables.longTrip;
}

bool RoutedSearch::keepsRoom(const RigCheck::Walk& end, float legs) const
{
  return end.room - m_walk.room <= legs + m_heuristicCell;
}

void RoutedSearch::layRoom()
{
  std::vector<RouteCorner>& route = m_scratch.route;
  route.front().room = 0.0f;

  for (std::size_t k = 1; k < route.size(); ++k)
    route[k].room = route[k - 1].room + roomBetween(route[k - 1].pose.position,
                                                    route[k].pose.position);
}

void RoutedSearch::lineBackIn()
{
  std::vector<RouteCorner>& route = m_scratch.route;
  const PlanRequest& q = m_rig.request;

  if (!hasSolids() || route.size() < 2 || m_routed < 0 || !m_rig.mayDrive(-1) ||
      m_rig.towed() != nullptr)
    return;

  const Goal& goal = q.goals[static_cast<std::size_t>(m_routed)];

  if (goal.arriveGear > 0)
    return;

  // The run of the route's points back from the goal the costmap finds may
  // be too narrow to turn round in; one that runs back to the start has no
  // mouth to back in from.
  const float narrow = turnRoundWidth(m_rig);
  const float step =
      std::max(m_rig.map ? m_rig.map->settings().cell : m_cell, 0.05f);
  const float total = route.back().s;
  std::vector<glm::vec2>& run = m_scratch.passage;
  run.clear();
  glm::vec2 along{1.0f, 0.0f};
  float first = total;
  bool mouth = false;
  std::size_t leg = route.size() - 1;

  for (float s = total; s >= 0.0f; s -= step)
  {
    while (leg > 1 && route[leg - 1].s > s)
      --leg;

    const RouteCorner& a = route[leg - 1];
    const RouteCorner& b = route[leg];
    const glm::vec2 d = b.pose.position - a.pose.position;
    const float length = glm::length(d);

    if (length < 1e-6f)
      continue;

    const glm::vec2 p =
        a.pose.position + d * std::clamp((s - a.s) / length, 0.0f, 1.0f);

    if (clearanceAt(p, narrow) >= 0.5f * narrow)
    {
      mouth = true;
      break;
    }

    run.push_back(p);
    along = d / length;
    first = s;
  }

  if (!mouth || run.empty())
    return;

  // Measured along all of it, from where it gets narrow to the goal.
  std::ranges::reverse(run);
  NarrowPassage passage;
  const float reach = narrow + m_rig.length;

  if (!passageAt(run, along, narrow, reach, total - first + reach, passage))
    return;

  // The goal is in it, facing out the way the route came in, and it's a dead
  // end: the rig backing on from the goal touches before it's past the
  // narrow part, so it can't come to the goal forward from beyond.
  const float goalAlong =
      glm::dot(goal.pose.position - passage.middle, passage.axis);

  if (goalAlong < passage.in || goalAlong > passage.out ||
      glm::dot(math::directionOf(goal.pose.heading), passage.axis) >= 0.0f)
    return;

  const Segment behind{-1, passage.out - goalAlong + m_rig.length, 0.0f, 0.0f};
  RigCheck::Walk backing;
  backing.gear = -1;

  if (m_rig.walk(
          goal.pose, std::span<const Segment>(&behind, 1), true, backing))
    return;

  const float tail = std::max(-nav::boundsOf(m_rig.boxes).back, 0.0f);
  const Pose2 pose{
      passage.middle + passage.axis * (passage.in - m_rig.length - tail),
      std::atan2(-passage.axis.y, -passage.axis.x)};

  if (m_rig.touches(pose, 0.0f) || !std::isfinite(m_rig.groundAt(pose, 0.0f)) ||
      !std::isfinite(m_field->at(pose.position)))
    return;

  RigCheck::Walk standing;
  standing.gear = -1;
  RigCheck::Walk end;

  if (!m_shots.shootIn(standing, pose, goal, -1, m_scratch.shot, end))
    return;

  // The route's corners up to where the pose stands along it, then the pose
  // and the goal.
  const float in = alongRoute(pose.position, 0.0f, first);
  std::vector<RouteCorner>& lined = m_scratch.lined;
  lined.assign(1, route.front());

  for (std::size_t k = 1; k + 1 < route.size() && route[k].s < in; ++k)
    lined.push_back(route[k]);

  lined.push_back({.backIn = true, .pose = pose});
  lined.push_back(route.back());

  for (std::size_t k = 1; k < lined.size(); ++k)
    lined[k].s = lined[k - 1].s + glm::distance(lined[k - 1].pose.position,
                                                lined[k].pose.position);

  if (lined.size() > 3)
    faceCorner(lined, lined.size() - 3);

  route.swap(lined);
}

bool RoutedSearch::linedUpAt(const NarrowPassage& passage,
                             Pose2& lineUp,
                             Pose2& exit)
{
  const float nose = std::max(nav::boundsOf(m_rig.boxes).front, 0.0f);
  const float heading = std::atan2(passage.axis.y, passage.axis.x);
  lineUp = {passage.middle + passage.axis * (passage.in - nose - m_rig.length),
            heading};
  exit = {passage.middle + passage.axis * (passage.out + m_rig.length - nose),
          heading};

  // Both stand clear and in the field's reach, and the rig in line goes
  // through between them clear.
  for (const Pose2& pose : {lineUp, exit})
    if (m_rig.touches(pose, 0.0f) ||
        !std::isfinite(m_rig.groundAt(pose, 0.0f)) ||
        !std::isfinite(m_field->at(pose.position)))
      return false;

  const Segment straight{
      1, glm::distance(lineUp.position, exit.position), 0.0f, 0.0f};
  RigCheck::Walk inLine;
  return m_rig.walk(
      lineUp, std::span<const Segment>(&straight, 1), true, inLine);
}

void RoutedSearch::linePassages()
{
  std::vector<RouteCorner>& route = m_scratch.route;

  if (!hasSolids() || route.size() < 2)
    return;

  // Narrow: under what the rig sweeps turning at the shots' gentlest level, so
  // it can only go through straight.
  const float narrow = m_rig.sweptWidth(Shots::LEVELS.back() /
                                        std::max(m_rig.minRadius, 0.01f)) +
                       2.0f * CONTACT_TOLERANCE;
  const float step =
      std::max(m_rig.map ? m_rig.map->settings().cell : m_cell, 0.05f);

  // Only up to the back-in pose: past it the rig backs into the goal.
  const bool backs = route.size() > 2 && route[route.size() - 2].backIn;
  const float total = route[route.size() - (backs ? 2 : 1)].s;
  std::vector<RouteCorner>& lined = m_scratch.lined;
  lined.assign(1, route.front());
  std::size_t copied = 1;
  float past = 0.0f;
  bool changed = false;

  // The run of the route's points the costmap finds may be narrow, where
  // the passage is measured once the run ends.
  std::vector<glm::vec2>& run = m_scratch.passage;
  run.clear();
  glm::vec2 along{1.0f, 0.0f};
  float runS = 0.0f;
  const float reach = narrow + m_rig.length;
  const auto measure = [&]
  {
    if (run.empty())
      return;

    NarrowPassage passage;
    Pose2 lineUp;
    Pose2 exit;
    const bool found = passageAt(run, along, narrow, reach, reach, passage) &&
                       linedUpAt(passage, lineUp, exit);
    run.clear();

    if (!found)
      return;

    // Both poses along the route between the last passage's exit and its
    // end, in the order driven.
    const float in = alongRoute(lineUp.position, past, runS);
    const float out = alongRoute(exit.position, runS, total);

    if (in <= past || out >= total)
      return;

    while (copied < route.size() && route[copied].s < in)
      lined.push_back(route[copied++]);

    lined.push_back({.pose = lineUp, .s = in, .through = true});
    lined.push_back({.pose = exit, .s = out});

    while (copied < route.size() && route[copied].s <= out)
      ++copied;

    past = out;
    changed = true;
  };

  std::size_t leg = 1;

  for (float s = 0.0f; s <= total; s += step)
  {
    while (leg + 1 < route.size() && route[leg].s < s)
      ++leg;

    const RouteCorner& a = route[leg - 1];
    const RouteCorner& b = route[leg];
    const glm::vec2 d = b.pose.position - a.pose.position;
    const float length = glm::length(d);

    if (length < 1e-6f)
      continue;

    const glm::vec2 p =
        a.pose.position + d * std::clamp((s - a.s) / length, 0.0f, 1.0f);
    const float c = clearanceAt(p, narrow);

    // A point nearer a solid than half the narrow width may be in a narrow
    // passage; one further off can't be.
    if (s > past && c < 0.5f * narrow)
    {
      if (run.empty())
        along = d / length;

      run.push_back(p);
      runS = s;
      continue;
    }

    measure();
  }

  measure();

  if (!changed)
    return;

  while (copied < route.size())
    lined.push_back(route[copied++]);

  // Metres along the lined-up route, and the corners beside the passages
  // turned to their new legs.
  for (std::size_t k = 1; k < lined.size(); ++k)
    lined[k].s = lined[k - 1].s + glm::distance(lined[k - 1].pose.position,
                                                lined[k].pose.position);

  for (std::size_t k = 1; k + 1 < lined.size(); ++k)
    if (!lined[k].through && !lined[k].backIn && !lined[k - 1].through)
      faceCorner(lined, k);

  route.swap(lined);
}

void RoutedSearch::makeGuide()
{
  m_guideTried = true;
  const std::span<const Goal> goals(m_rig.request.goals);
  const auto made = [&](const RigCheck& rig, float most)
  {
    auto guide =
        std::make_shared<const TurningGuide>(rig, m_bounds, goals, m_at, most);
    m_stats.guidePoses += guide->grown();
    return guide->startCost() ? guide : nullptr;
  };

  if (!m_guiding.lock)
  {
    m_guide = made(m_rig, FOREVER);
    return;
  }

  m_lockGuide = made(*m_guiding.lock, FOREVER);

  if (!m_lockGuide)
    return;

  m_guide = made(m_rig, GENTLE_COST * *m_lockGuide->startCost());
  m_tooWide = !m_guide;
}

std::size_t RoutedSearch::nextThrough() const
{
  const std::vector<RouteCorner>& route = m_scratch.route;

  for (std::size_t k = m_next; k + 1 < route.size(); ++k)
    if (route[k].through || route[k].backIn)
      return k;

  return route.size();
}

bool RoutedSearch::passageAt(std::span<const glm::vec2> run,
                             glm::vec2 along,
                             float narrow,
                             float reach,
                             float march,
                             NarrowPassage& passage)
{
  // The solids round the stretch the rig meets: low enough to, from the
  // costmap and the standing agents.
  std::vector<const Shape*>& sides = m_scratch.sides;
  sides.clear();
  Rect area{run.front(), run.front()};

  for (const glm::vec2 p : run)
  {
    area.lo = glm::min(area.lo, p);
    area.hi = glm::max(area.hi, p);
  }

  area.lo -= reach;
  area.hi += reach;
  const auto take = [&](uint32_t, const Shape& shape)
  {
    if (shape.bottom < m_rig.top + CONTACT_TOLERANCE)
      sides.push_back(&shape);
  };

  if (m_rig.map)
    m_rig.map->forShapesIn(area, take);

  if (m_rig.overlay)
    m_rig.overlay->forShapesIn(area, take);

  const auto nearestOf = [](const Shape* shape, glm::vec2 q) {
    return nearestOn(*shape, {q.x, q.y, shape->centre.z});
  };

  // The solid nearest a point, or with `side` not 0, the nearest whose own
  // nearest point to `from` lies that way along `split` from it.
  const auto nearestTo =
      [&](glm::vec2 q, glm::vec2 from, glm::vec2 split, int side)
  {
    const Shape* best = nullptr;
    float nearest = FOREVER;

    // A solid whose nearest point lies within the contact tolerance that way,
    // only beside the split, as a wall meeting the dead end's, is on neither
    // side.
    const float least = CONTACT_TOLERANCE * glm::length(split);

    for (const Shape* shape : sides)
    {
      const float d = glm::distance(nearestOf(shape, q), q);

      if (d >= nearest ||
          (side != 0 && glm::dot(nearestOf(shape, from) - from, split) *
                                static_cast<float>(side) <=
                            least))
        continue;

      nearest = d;
      best = shape;
    }

    return best;
  };

  // Where along the stretch two solids stand either side of it nearest: one
  // the solid nearest the point, the other the nearest across the point
  // from it.
  const Shape* one = nullptr;
  const Shape* two = nullptr;
  glm::vec2 split{0.0f};
  glm::vec2 from{0.0f};
  float tightest = FOREVER;

  for (const glm::vec2 p : run)
  {
    const Shape* a = nearestTo(p, p, {}, 0);

    if (!a)
      continue;

    const glm::vec2 towardA = nearestOf(a, p) - p;

    // Touching a solid, it is not between two.
    if (glm::length(towardA) <= CONTACT_TOLERANCE)
      continue;

    const Shape* b = nearestTo(p, p, towardA, -1);

    if (!b)
      continue;

    const float across =
        glm::length(towardA) + glm::distance(nearestOf(b, p), p);

    if (across >= tightest)
      continue;

    tightest = across;
    one = a;
    two = b;
    split = towardA;
    from = p;
  }

  if (!one)
    return false;

  glm::vec2 q1 = nearestOf(one, from);
  glm::vec2 q2 = nearestOf(two, from);

  // The two sides' nearest points to each other, by alternating projections:
  // each side's nearest to the other's, which settles on the pair nearest of
  // all for convex solids.
  for (int round = 0; round < PASSAGE_ROUNDS; ++round)
  {
    one = nearestTo(q2, from, split, 1);

    // Rounding can leave a side at the tolerance itself with no solid.
    if (!one)
      return false;

    q1 = nearestOf(one, q2);
    two = nearestTo(q1, from, split, -1);

    if (!two)
      return false;

    q2 = nearestOf(two, q1);
  }

  const float width = glm::distance(q1, q2);
  const float fits =
      2.0f * (m_rig.request.vehicle.halfWidth() + CONTACT_TOLERANCE);

  if (width >= narrow || width < fits)
    return false;

  // Its middle line, across the line between the two, driven the route's
  // way; its length, as far either way as it stays narrow.
  const glm::vec2 across = (q2 - q1) / width;
  glm::vec2 axis{-across.y, across.x};

  if (glm::dot(axis, along) < 0.0f)
    axis = -axis;

  const glm::vec2 middle = 0.5f * (q1 + q2);
  const float step =
      std::max(m_rig.map ? m_rig.map->settings().cell : m_cell, 0.05f);
  const auto narrowAt = [&](float t)
  {
    const glm::vec2 x = middle + axis * t;
    const Shape* a = nearestTo(x, from, split, 1);
    const Shape* b = nearestTo(x, from, split, -1);
    return a && b &&
           glm::distance(nearestOf(a, x), x) +
                   glm::distance(nearestOf(b, x), x) <
               narrow;
  };
  float in = 0.0f;
  float out = 0.0f;

  while (out < march && narrowAt(out + step))
    out += step;

  while (in > -march && narrowAt(in - step))
    in -= step;

  passage = {.axis = axis, .in = in, .middle = middle, .out = out};
  return true;
}

bool RoutedSearch::rejoinAt(float past, float reach, float& s)
{
  const std::vector<RouteCorner>& route = m_scratch.route;
  const float end = route.back().s - reach;
  const float step = std::max(m_cell, 0.1f);
  std::size_t k = 1;

  for (float at = past; at <= end; at += step)
  {
    while (k + 1 < route.size() && route[k].s < at)
      ++k;

    const RouteCorner& a = route[k - 1];
    const RouteCorner& b = route[k];

    // A pose heading along a leg is one the rig has had its reach to turn
    // onto, past the corner the leg starts at.
    if (at < a.s + reach)
    {
      at = a.s + reach - step;
      continue;
    }

    const glm::vec2 leg = b.pose.position - a.pose.position;
    const float along = std::max(b.s - a.s, 1e-6f);
    const float t = std::clamp((at - a.s) / along, 0.0f, 1.0f);
    const Pose2 pose{a.pose.position + leg * t, std::atan2(leg.y, leg.x)};

    if (!std::isfinite(m_field->at(pose.position)) ||
        !std::isfinite(m_rig.groundAt(pose, 0.0f)) || m_rig.touches(pose, 0.0f))
      continue;

    m_rejoin = Goal{.pose = pose};
    s = at;
    return true;
  }

  return false;
}

float RoutedSearch::roomBetween(glm::vec2 a, glm::vec2 b) const
{
  const glm::vec2 leg = b - a;
  const float length = glm::length(leg);

  if (length < 1e-6f)
    return 0.0f;

  // Each pose stands for the metres round it, the ends half as many.
  const float heading = std::atan2(leg.y, leg.x);
  const int steps = std::max(1, static_cast<int>(std::ceil(length / m_cell)));
  const float ds = length / static_cast<float>(steps);
  float room = 0.0f;

  for (int i = 0; i <= steps; ++i)
  {
    const float share = i == 0 || i == steps ? 0.5f : 1.0f;
    const glm::vec2 at =
        a + leg * (static_cast<float>(i) / static_cast<float>(steps));
    room += share * ds * m_rig.inflationAt({at, heading}, 0.0f);
  }

  return room;
}

SearchEnd RoutedSearch::search(const SearchContext& context,
                               uint64_t ownBudget,
                               Way& piece,
                               std::vector<Hit>& blockers)
{
  SFS_PROFILE_SCOPE("nav/plan search");
  const PlanRequest& q = m_rig.request;
  const std::unique_ptr<VehicleSearch> s = makeSearch(q, context);

  if (!s)
    return SearchEnd::NoSearch;

  const auto spend = [&]
  {
    m_spent += s->grown();
    m_searchShots += s->shots();
  };

  for (;;)
  {
    const uint64_t planLeft = m_budget > m_spent ? m_budget - m_spent : 0;
    const auto limit = static_cast<uint32_t>(
        std::min({ownBudget, planLeft, uint64_t{UINT32_MAX}}));
    const SearchBase::Status status = s->run(limit);
    m_stats.nodes = m_nodesBefore + m_spent + s->grown();

    if (status == SearchBase::Status::Found)
    {
      piece = s->found();
      spend();
      return SearchEnd::Found;
    }

    if (status == SearchBase::Status::Exhausted ||
        (status == SearchBase::Status::Budget &&
         (s->grown() >= ownBudget || s->stalled())))
    {
      blockers = s->blockers();
      spend();
      return SearchEnd::Exhausted;
    }

    const bool cancelled =
        q.cancel && q.cancel->load(std::memory_order_relaxed);

    if (status == SearchBase::Status::Unknown || cancelled ||
        m_budget >= q.budgetCap)
    {
      append(s->bestSoFar());
      spend();
      return SearchEnd::Budget;
    }

    if (m_partial)
    {
      Way soFar = m_way;
      extend(soFar, s->bestSoFar());
      m_partial(soFar);
    }

    m_budget =
        static_cast<uint32_t>(std::min<uint64_t>(2ull * m_budget, q.budgetCap));
  }
}

SearchEnd RoutedSearch::searchArea(float spans,
                                   float& firstArea,
                                   bool& whole,
                                   std::vector<Hit>& blockers)
{
  if (firstArea > 0.0f && m_guiding.make && !m_guideTried)
  {
    makeGuide();
    whole = true;

    if (m_tooWide)
      return SearchEnd::Exhausted;

    if (m_guide)
      if (const SearchEnd end = searchGuided(blockers);
          end != SearchEnd::Exhausted)
        return end;

    whole = false;
  }

  const PlanRequest& q = m_rig.request;
  const std::vector<RouteCorner>& route = m_scratch.route;
  const float reach = spans * (m_rig.minRadius + m_rig.length);
  float s = 0.0f;
  bool rejoins = rejoinAt(route[m_next].s + reach, reach, s);

  // It never rejoins past a narrow passage nor the back-in pose: it searches
  // to the pose.
  const std::size_t through = nextThrough();
  bool toLineUp = through < route.size() && (!rejoins || s >= route[through].s);

  if (toLineUp)
  {
    m_rejoin = Goal{.pose = route[through].pose};
    s = route[through].s;
    rejoins = true;
  }

  // The area: round where it stands, the route on to where it rejoins, and
  // the rejoin or the goals, grown by its reach, within the plan's bounds.
  Rect area{m_at.position, m_at.position};

  for (std::size_t k = m_next; k < route.size() && (!rejoins || route[k].s < s);
       ++k)
  {
    area.lo = glm::min(area.lo, route[k].pose.position);
    area.hi = glm::max(area.hi, route[k].pose.position);
  }

  // Grown to hold every goal, it's no longer a stretch of the way: it searches
  // to them, as the pose along the route may be what's hard to get to.
  const Rect held{area.lo - reach, area.hi + reach};

  if (rejoins && firstArea > 0.0f &&
      std::ranges::all_of(q.goals,
                          [&](const Goal& g)
                          { return held.contains(g.pose.position); }))
  {
    rejoins = false;
    toLineUp = false;
  }

  const std::span<const Goal> goals = rejoins
                                          ? std::span<const Goal>(&m_rejoin, 1)
                                          : std::span<const Goal>(q.goals);

  for (const Goal& g : goals)
  {
    area.lo = glm::min(area.lo, g.pose.position);
    area.hi = glm::max(area.hi, g.pose.position);
  }

  // To the goals with its first area not enough: one search over all of the
  // bounds, with what's left of the plan's budget. Growing the area bit by bit
  // would grow the same nodes again each time.
  const bool opened = !rejoins && firstArea > 0.0f;
  area.lo = opened ? m_bounds.lo : glm::max(area.lo - reach, m_bounds.lo);
  area.hi = opened ? m_bounds.hi : glm::min(area.hi + reach, m_bounds.hi);
  whole = area.lo.x <= m_bounds.lo.x && area.lo.y <= m_bounds.lo.y &&
          area.hi.x >= m_bounds.hi.x && area.hi.y >= m_bounds.hi.y;

  if (whole && !opened)
    return searchWhole(blockers);

  ++m_stats.areas;

  // Its own budget: the authored one, times how many times larger than the
  // stretch's first area it has grown.
  const glm::vec2 size = glm::max(area.hi - area.lo, glm::vec2(m_cell));
  const float squareMetres = size.x * size.y;

  if (firstArea <= 0.0f)
    firstArea = squareMetres;

  const double grown = std::max(squareMetres / firstArea, 1.0f);
  const uint64_t budget =
      opened ? std::numeric_limits<uint64_t>::max()
             : static_cast<uint64_t>(std::ceil(
                   static_cast<double>(glm::max(q.tunables.areaBudget, 1u)) *
                   grown));
  const float base = rejoins ? m_field->at(m_rejoin.pose.position) : 0.0f;
  SearchContext context = contextOf(area, m_cell, goals, base);

  // Where it gets nowhere a guide is sooner made than more of it searched.
  if (m_guiding.make && !m_guideTried)
    context.stall = STALL;

  Way piece;
  const SearchEnd end = search(context, budget, piece, blockers);

  // No way on from here, though there may be one from the start.
  if (opened && end == SearchEnd::Exhausted && m_way.poses.size() > 1)
    return searchWhole(blockers);

  if (end != SearchEnd::Found)
    return end;

  append(piece);

  if (!rejoins)
  {
    m_way.goal = piece.goal;
    return end;
  }

  while (m_next + 1 < route.size() && route[m_next].s <= s)
    ++m_next;

  if (toLineUp)
    driveOn(through);

  return end;
}

SearchEnd RoutedSearch::searchGuided(std::vector<Hit>& blockers)
{
  const PlanRequest& q = m_rig.request;
  const uint32_t share = GUIDED_AREAS * glm::max(q.tunables.areaBudget, 1u);
  SearchContext context = contextOf(m_bounds, m_cell, q.goals, 0.0f);
  context.turning = m_guide.get();
  Way piece;
  const SearchEnd end = search(context, share, piece, blockers);

  if (end == SearchEnd::Found)
  {
    append(piece);
    m_way.goal = piece.goal;
  }

  return end;
}

SearchEnd RoutedSearch::searchTiers(Way& found, std::vector<Hit>& blockers)
{
  const PlanRequest& q = m_rig.request;

  // A goal test has no goal to route to: the whole trip is searched.
  if (q.goalTest || q.goals.empty())
  {
    const SearchEnd end = searchWhole(blockers);
    found = std::move(m_way);
    return end;
  }

  // Tier 1: the direct curve.
  if (curveToGoal(false))
  {
    m_stats.plain = true;
    found = std::move(m_way);
    return SearchEnd::Found;
  }

  // Tier 2: the field and the route down it.
  {
    SFS_PROFILE_SCOPE("nav/plan route");
    const Stopwatch routing;
    fieldAt(m_heuristicCell);

    // Sealed off by solids and barred ground, no way of the rig gets there:
    // known before a node is grown. Only from a start that stands clear, as a
    // way out of a touch may pass through cells the field shuts.
    if (!m_start.startIn && m_field->contains(q.from.position) &&
        !std::isfinite(m_field->at(q.from.position)))
    {
      m_field->blockersInto(blockers);
      m_stats.routeMs += routing.milliseconds();
      return SearchEnd::Exhausted;
    }

    // Given a guide, it needs a route only where the guide leads nowhere.
    if (m_guide)
      if (const SearchEnd end = searchGuided(blockers);
          end != SearchEnd::Exhausted)
      {
        m_stats.routeMs += routing.milliseconds();
        found = std::move(m_way);
        return end;
      }

    const int goal =
        m_field->routeInto(q.from, m_scratch.goalPoses, m_scratch.route);

    if (goal >= 0)
    {
      m_routed = goal;
      lineBackIn();
      linePassages();
      layRoom();
    }

    m_stats.routeMs += routing.milliseconds();

    if (goal < 0)
    {
      const SearchEnd end = searchWhole(blockers);
      found = std::move(m_way);
      return end;
    }
  }

  // Tier 3: curves along it, a bounded search where none gets past a corner.
  const float spansAuthored = std::max(q.tunables.areaSpans, 0.1f);
  float spans = spansAuthored;
  float firstArea = 0.0f;

  // The curves from where the way stands are tried once there: the goal's
  // from the start was tier 1's, and an area exhausted is grown from where
  // it stood.
  bool goalTried = true;
  bool cornersTried = false;

  for (;;)
  {
    if (q.cancel && q.cancel->load(std::memory_order_relaxed))
    {
      found = std::move(m_way);
      return SearchEnd::Budget;
    }

    if (!goalTried && curveToGoal(true))
    {
      found = std::move(m_way);
      return SearchEnd::Found;
    }

    goalTried = true;

    if (!cornersTried && curveToCorner())
    {
      if (m_way.goal >= 0)
      {
        found = std::move(m_way);
        return SearchEnd::Found;
      }

      spans = spansAuthored;
      firstArea = 0.0f;
      goalTried = false;
      continue;
    }

    cornersTried = true;
    bool whole = false;
    const SearchEnd end = searchArea(spans, firstArea, whole, blockers);

    if (whole || (end != SearchEnd::Found && end != SearchEnd::Exhausted))
    {
      found = std::move(m_way);
      return end;
    }

    if (end == SearchEnd::Exhausted)
    {
      spans *= 2.0f;
      continue;
    }

    if (m_way.goal >= 0)
    {
      found = std::move(m_way);
      return SearchEnd::Found;
    }

    spans = spansAuthored;
    firstArea = 0.0f;
    goalTried = false;
    cornersTried = false;
  }
}

SearchEnd RoutedSearch::searchWhole(std::vector<Hit>& blockers)
{
  const PlanRequest& q = m_rig.request;
  m_stats.wholeTrip = true;
  m_at = q.from;
  m_walk = m_start;
  m_way = Way{};
  m_way.poses.assign(1, q.from);
  m_way.g.assign(1, 0.0f);
  m_way.hitch.assign(1, q.hitch);
  const std::span<const Goal> goals(q.goals);
  const bool routed = !q.goalTest && !q.goals.empty();

  if (routed && !m_fieldUp)
    fieldAt(m_heuristicCell);

  // A long trip is searched at twice the cells first, as is its field, and
  // at the fine ones again only when that's exhausted.
  float cell = m_cell;
  float heuristicCell = m_heuristicCell;
  cellsOf(m_rig, m_longTrip, cell, heuristicCell);
  Way piece;
  SearchEnd end = search(contextOf(m_bounds, cell, goals, 0.0f),
                         std::numeric_limits<uint64_t>::max(),
                         piece,
                         blockers);

  if (end == SearchEnd::Exhausted && m_longTrip)
  {
    cellsOf(m_rig, false, cell, heuristicCell);
    fieldAt(heuristicCell);
    end = search(contextOf(m_bounds, cell, goals, 0.0f),
                 std::numeric_limits<uint64_t>::max(),
                 piece,
                 blockers);
  }

  if (end != SearchEnd::Found)
    return end;

  append(piece);
  m_way.goal = piece.goal;
  return end;
}

float RoutedSearch::turnRoundWidth(const RigCheck& rig)
{
  // A shape is at its widest across the heading its two points furthest
  // apart line up with, so the most the boxes span across any heading is the
  // distance between their two corners furthest apart.
  float most = 0.0f;

  for (const Box3& a : rig.boxes)
    for (const Box3& b : rig.boxes)
      for (const float ax : {a.back, a.front})
        for (const float ay : {a.shift - a.half, a.shift + a.half})
          for (const float bx : {b.back, b.front})
            for (const float by : {b.shift - b.half, b.shift + b.half})
              most = std::max(most, std::hypot(ax - bx, ay - by));

  return most + 2.0f * CONTACT_TOLERANCE;
}

} // namespace sfs::nav::vehicle
