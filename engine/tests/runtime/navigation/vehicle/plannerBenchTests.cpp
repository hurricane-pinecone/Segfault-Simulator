#include "../../../testHarness.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "wayChecks.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// The planner's benchmark: a fixed set of turns at the ends of rows and trips
// about two yards, one of plain boxes and one of engine colliders, each
// planned and timed. With no room kept and then keeping the default room,
// every way must be found and pass the way checks (wayChecks.h): nothing
// touched, the trailer within its limits, the wheel continuous, no backing
// where forward is within Tunables::forwardSlack of it, no way the checks
// know of cheaper by more than the window searches' bound (Tunables::epsilon).
// Each kind's p50, p95 and slowest ms are printed, with its poses grown and
// how its plans were laid. Given a folder
// of a game's route dumps in SFS_ROUTE_REPLAY, the route corpus, each is
// planned again too and timed by set (wayChecks::corpus()).
// SFS_BENCH_CASE=<n> plans only the case of that number, to look at one
// alone, and SFS_BENCH_SKIP=<n,m> plans all but those, to leave out cases
// that run too long to wait for. SFS_BENCH_GRAPH=1 gives each dump the coarse
// graph of its world, as the game's plans have one.

using namespace sfs;
using namespace sfs::nav;
using namespace sfs::nav::vehicle;
using namespace wayChecks;

namespace
{

/**
 * A no-go zone the reference point may not be over, the rows not yet covered;
 * covered rows and the turning margins are ordinary ground.
 */
class NoGo : public CostLayer
{
public:
  /**
   * Bars a zone.
   * @param r the zone
   */
  explicit NoGo(Rect r) : zone(r) {}

  float factor(Pose2 p, int) const override
  {
    return zone.contains(p.position) ? INF : 1.0f;
  }
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int,
              std::vector<float>& out) const override
  {
    out.assign(static_cast<std::size_t>(width) * height, 1.0f);

    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
      {
        const glm::vec2 lo = origin + glm::vec2(x, y) * cell;

        if (zone.contains(lo) && zone.contains(lo + cell))
          out[static_cast<std::size_t>(y) * width + x] = INF;
      }
  }

  /** The zone barred. */
  Rect zone;
};

/** A space that counts the shape-by-shape looks asked of the one it wraps. */
class CountingSpace : public Space
{
public:
  /**
   * A count over a space.
   * @param inner the space asked
   */
  explicit CountingSpace(std::shared_ptr<const Space> inner)
      : m_inner(std::move(inner))
  {
  }

  Rect bounds() const override { return m_inner->bounds(); }

  Clearance clearance(const void* prepared, glm::vec2 point) const override
  {
    return m_inner->clearance(prepared, point);
  }

  bool fits(const void* prepared, Pose2 pose) const override
  {
    return m_inner->fits(prepared, pose);
  }

  std::optional<Hit> hit(const void* prepared, Pose2 pose) const override
  {
    return m_inner->hit(prepared, pose);
  }

  std::optional<Hit> hitExcept(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore) const override
  {
    return m_inner->hitExcept(prepared, pose, ignore);
  }

  std::vector<SolidOutline> outlines() const override
  {
    return m_inner->outlines();
  }

  void overlaps(const void* prepared,
                Pose2 pose,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const override
  {
    m_overlaps.fetch_add(1, std::memory_order_relaxed);
    m_inner->overlaps(prepared, pose, ignore, out);
  }

  std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                      float grow,
                                      float extend,
                                      float widen) const override
  {
    return m_inner->prepare(boxes, grow, extend, widen);
  }

  std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const override
  {
    return m_inner->prepareClearance(boxes);
  }

  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out) const override
  {
    m_inner->raster(origin, cell, width, height, inflate, out);
  }

  /**
   * The looks asked so far, and starts the count again.
   * @return the count
   */
  uint64_t taken() const
  {
    return m_overlaps.exchange(0, std::memory_order_relaxed);
  }

private:
  std::shared_ptr<const Space> m_inner;
  mutable std::atomic<uint64_t> m_overlaps{0};
};

/** The kinds of case, in the order they're summed up. */
const char* const KINDS[] = {"turn", "trip", "yard", "fence"};

/**
 * The route corpus's sets (corpus()), in the order they're summed up: trips,
 * short trips about a yard, tight work keeping no room, and anything towing.
 */
const char* const CORPUS_SETS[] = {"trip", "yard", "turn", "towing"};

/**
 * A truck as the planner sees it.
 * @return the truck
 */
VehicleModel truck()
{
  VehicleModel v;
  v.boxes = {{.back = -1.11f, .front = 3.87f, .half = 1.31f, .top = 3.0f}};
  v.minRadius = 4.61f;
  v.wheelbase = 2.62f;
  v.steerRate = 1.22f;
  v.topSpeed = 8.0f;
  return v;
}

/**
 * The truck towing a trailer.
 * @return the rig
 */
VehicleModel towing()
{
  VehicleModel v = truck();
  Towed t;
  t.hitchBehind = 1.0f;
  t.drawbar = 4.26f;
  t.box = {
      .back = -2.2f, .bottom = 0.3f, .front = 3.4f, .half = 1.24f, .top = 2.1f};
  v.trailer = t;
  v.minRadius = 6.5f;
  return v;
}

/**
 * The truck with a wide tool mounted behind it.
 * @return the rig
 */
VehicleModel rig()
{
  VehicleModel v = truck();
  v.boxes.push_back({.back = -4.5f,
                     .bottom = 0.2f,
                     .front = -1.0f,
                     .half = 1.9f,
                     .top = 1.5f});
  v.minRadius = 6.0f;
  return v;
}

/**
 * A wall from one point to another.
 * @param a one end
 * @param b the other end
 * @param id its solid's id
 * @param thick metres from its middle line to each face
 * @return the wall's outline
 */
SolidOutline wall(glm::vec2 a, glm::vec2 b, uint64_t id, float thick = 0.15f)
{
  const glm::vec2 d = b - a;
  return {.centre = 0.5f * (a + b),
          .half = {0.5f * glm::length(d), thick},
          .id = id,
          .top = 1.4f,
          .yaw = std::atan2(d.y, d.x)};
}

/**
 * Turns at the ends of rows in a fenced area 90 x 60: rows along x, 4 m
 * apart, the ground beyond the rows covered so far a no-go zone, a 10 m
 * turning margin at each end, the fence 1 m outside the area.
 * @return the cases
 */
std::vector<Case> turns()
{
  std::vector<Case> out;
  const Rect area{{0.0f, 0.0f}, {90.0f, 60.0f}};
  std::vector<SolidOutline> fence;
  uint64_t id = 1;
  const glm::vec2 lo = area.lo - 1.0f;
  const glm::vec2 hi = area.hi + 1.0f;
  fence.push_back(wall(lo, {hi.x, lo.y}, id++));
  fence.push_back(wall({hi.x, lo.y}, hi, id++));
  fence.push_back(wall(hi, {lo.x, hi.y}, id++));
  fence.push_back(wall({lo.x, hi.y}, lo, id++));
  fence.push_back({.centre = {45.0f, 30.0f},
                   .circle = true,
                   .half = {0.4f, 0.4f},
                   .id = id++,
                   .top = 3.0f});
  const auto space = std::make_shared<BoxSpace>(fence);
  // Each turn is its own: row spacing 3..6 m, a margin 8..14 m wide, either
  // end, the rig or the bare truck.
  float y = 2.5f;

  for (int lane = 0; lane < 12; ++lane)
  {
    const float spacing = 3.0f + static_cast<float>(lane % 4);
    const float margin = 8.0f + 3.0f * static_cast<float>(lane % 3);
    // Working east, it turns at the east end.
    const bool east = lane % 2 == 0;
    const float end = east ? area.hi.x - margin : margin;
    PlanRequest q;
    q.vehicle = (lane % 5 == 4) ? truck() : rig();
    q.space = space;
    q.cost = std::make_shared<NoGo>(
        Rect{{margin, y + spacing + 2.0f}, {area.hi.x - margin, area.hi.y}});
    q.from = {{end, y}, east ? 0.0f : PI};
    q.goals = {{.pose = {{end, y + spacing}, east ? PI : 0.0f}}};
    out.push_back({.kind = "turn", .q = q});
    y += spacing;
  }

  return out;
}

/**
 * Turns at the ends of rows run right up to the fence: each starts with the
 * front of the rig 1 cm into the gap it keeps from the east fence, so it has
 * to get out of a touch first, and turns onto the next row back west.
 * @return the cases
 */
std::vector<Case> fenceTurns()
{
  std::vector<Case> out;
  const std::vector<SolidOutline> fence{
      wall({91.0f, -1.0f}, {91.0f, 61.0f}, 1),
      wall({-1.0f, 61.0f}, {91.0f, 61.0f}, 2)};
  const auto space =
      std::make_shared<CountingSpace>(std::make_shared<BoxSpace>(fence));

  for (int lane = 0; lane < 8; ++lane)
  {
    PlanRequest q;
    q.vehicle = lane % 4 == 3 ? truck() : rig();
    q.space = space;
    float nose = 0.0f;

    for (const Box3& b : q.vehicle.boxes)
      nose = std::max(nose, b.front);

    const float y = 4.0f + 7.0f * static_cast<float>(lane);
    const float spacing = 3.0f + static_cast<float>(lane % 3);
    const float x = 90.85f - nose - q.tunables.gap + 0.01f;
    q.from = {{x, y}, 0.0f};
    q.goals = {{.pose = {{x - 4.0f, y + spacing}, PI}}};
    out.push_back({.kind = "fence", .q = q});
  }

  return out;
}

/**
 * Trips about a yard: sheds, a fence with a gate, trees; from and to random
 * places drawn from a fixed seed, with and without a trailer.
 * @return the cases
 */
std::vector<Case> trips()
{
  std::vector<Case> out;
  std::vector<SolidOutline> s;
  uint64_t id = 100;
  s.push_back({.centre = {20.0f, 20.0f},
               .half = {8.0f, 5.0f},
               .id = id++,
               .top = 5.0f});
  s.push_back({.centre = {-15.0f, 25.0f},
               .half = {6.0f, 9.0f},
               .id = id++,
               .top = 5.0f,
               .yaw = 0.3f});
  s.push_back({.centre = {30.0f, -20.0f},
               .half = {10.0f, 4.0f},
               .id = id++,
               .top = 5.0f});
  // A fence along y = 0 from x = -40 to 60, with a gate 7 m wide at x = 5.
  s.push_back(wall({-40.0f, 0.0f}, {1.5f, 0.0f}, id++));
  s.push_back(wall({8.5f, 0.0f}, {60.0f, 0.0f}, id++));

  for (int t = 0; t < 6; ++t)
    s.push_back({.centre = {-30.0f + 9.0f * t, -12.0f + 3.0f * (t % 2)},
                 .circle = true,
                 .half = {0.5f, 0.5f},
                 .id = id++,
                 .top = 8.0f});

  const auto space = std::make_shared<BoxSpace>(s);
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> x(-35.0f, 55.0f);
  std::uniform_real_distribution<float> y(-35.0f, 40.0f);
  std::uniform_real_distribution<float> h(-PI, PI);
  int made = 0;

  while (made < 16)
  {
    PlanRequest q;
    q.vehicle = made % 2 ? towing() : truck();
    q.space = space;
    q.from = {{x(rng), y(rng)}, h(rng)};
    const Pose2 to{{x(rng), y(rng)}, h(rng)};

    if (glm::length(to.position - q.from.position) < 15.0f ||
        touches(q, q.from, 0.0f) || touches(q, to, 0.0f))
      continue;

    q.goals = {{.pose = to}};
    out.push_back({.kind = "trip", .q = q});
    ++made;
  }

  return out;
}

/**
 * The same kind of trips about a yard of engine colliders, a CollisionSpace
 * with its broad phase's distance field: sheds, a fence of posts and rails
 * with a gate, trees, a roof high over a bay on its four posts, and parked
 * vehicles in a world of their own, as a game hands its planner the scene's
 * static colliders and what stands parked.
 * @return the cases
 */
std::vector<Case> colliderTrips()
{
  std::vector<CollisionWorld3D::Body> still;
  std::vector<CollisionWorld3D::Body> parked;
  uint64_t id = 1000;
  const auto block = [&](std::vector<CollisionWorld3D::Body>& into,
                         glm::vec3 at,
                         glm::vec3 size,
                         float yaw)
  {
    CollisionWorld3D::Body b;
    b.id = id++;
    b.position = at;
    b.rotation = yawRotation(yaw);
    b.shapes.push_back({CollisionShape3D::Kind::Box, size});
    into.push_back(std::move(b));
  };
  block(still, {20.0f, 20.0f, 2.5f}, {16.0f, 10.0f, 5.0f}, 0.0f);
  block(still, {-15.0f, 25.0f, 2.5f}, {12.0f, 18.0f, 5.0f}, 0.3f);
  block(still, {30.0f, -20.0f, 2.5f}, {20.0f, 8.0f, 5.0f}, 0.0f);

  // A fence along y = 0 from x = -40 to 60, with a gate 7 m wide at x = 5: a
  // post every 2.5 m, two rails between each two.
  for (const auto& [from, to] :
       {std::pair{-40.0f, 1.5f}, std::pair{8.5f, 60.0f}})
    for (float x = from; x <= to + 1e-3f; x += 2.5f)
    {
      block(still, {x, 0.0f, 0.7f}, {0.15f, 0.15f, 1.4f}, 0.0f);

      if (x + 2.5f > to + 1e-3f)
        continue;

      for (const float z : {0.45f, 1.05f})
        block(still, {x + 1.25f, 0.0f, z}, {2.35f, 0.06f, 0.12f}, 0.0f);
    }

  // A bay 10 x 8 m under a roof 4.6 m up, over anything driven.
  for (const glm::vec2 corner : {glm::vec2{-10.0f, -29.0f},
                                 glm::vec2{0.0f, -29.0f},
                                 glm::vec2{-10.0f, -21.0f},
                                 glm::vec2{0.0f, -21.0f}})
    block(still, {corner, 2.4f}, {0.3f, 0.3f, 4.8f}, 0.0f);

  block(still, {-5.0f, -25.0f, 4.7f}, {10.6f, 8.6f, 0.2f}, 0.0f);

  for (int t = 0; t < 6; ++t)
  {
    CollisionWorld3D::Body b;
    b.id = id++;
    b.position = {-30.0f + 9.0f * t, -12.0f + 3.0f * (t % 2), 0.0f};
    b.shapes.push_back(
        {CollisionShape3D::Kind::Capsule, {0.5f, 8.0f, 0.0f}, {0, 0, 4.0f}});
    still.push_back(std::move(b));
  }

  block(parked, {5.0f, 12.0f, 1.25f}, {4.5f, 2.2f, 2.5f}, 0.2f);
  block(parked, {-25.0f, 8.0f, 1.25f}, {4.5f, 2.2f, 2.5f}, 1.4f);
  block(parked, {40.0f, 8.0f, 1.25f}, {6.0f, 2.5f, 3.0f}, 0.0f);
  block(parked, {15.0f, -10.0f, 1.25f}, {4.5f, 2.2f, 2.5f}, 2.6f);
  block(parked, {-20.0f, -30.0f, 1.25f}, {4.5f, 2.2f, 2.5f}, 0.0f);
  const auto space = std::make_shared<CollisionSpace>(
      std::vector<std::shared_ptr<const CollisionWorld3D>>{
          std::make_shared<const CollisionWorld3D>(still),
          std::make_shared<const CollisionWorld3D>(parked)},
      CollisionSpace::Options{});
  std::vector<Case> out;
  std::mt19937 rng(11);
  std::uniform_real_distribution<float> x(-35.0f, 55.0f);
  std::uniform_real_distribution<float> y(-35.0f, 40.0f);
  std::uniform_real_distribution<float> h(-PI, PI);

  while (out.size() < 16)
  {
    PlanRequest q;
    q.vehicle = out.size() % 2 ? towing() : truck();
    q.space = space;
    q.from = {{x(rng), y(rng)}, h(rng)};
    const Pose2 to{{x(rng), y(rng)}, h(rng)};

    if (glm::length(to.position - q.from.position) < 15.0f ||
        touches(q, q.from, 0.0f) || touches(q, to, 0.0f))
      continue;

    q.goals = {{.pose = to}};
    out.push_back({.kind = "yard", .q = q});
  }

  return out;
}

/**
 * A percentile of some values, interpolated between the nearest two.
 * @param v the values, sorted here
 * @param p the percentile, 0 to 100
 * @return the value there; 0 for none
 */
double pct(std::vector<double> v, double p)
{
  if (v.empty())
    return 0.0;

  std::sort(v.begin(), v.end());
  const double k = (static_cast<double>(v.size()) - 1.0) * p / 100.0;
  const std::size_t f = static_cast<std::size_t>(k);
  const std::size_t c = std::min(f + 1, v.size() - 1);
  return v[f] + (v[c] - v[f]) * (k - static_cast<double>(f));
}

/**
 * Whether a case is planned: SFS_BENCH_CASE=<n> picks only case n, and
 * SFS_BENCH_SKIP=<n,m,...> leaves those out.
 * @param i the case's number
 * @return true when it's planned
 */
bool picked(std::size_t i)
{
  if (const char* only = std::getenv("SFS_BENCH_CASE");
      only && std::atoi(only) != static_cast<int>(i))
    return false;

  const char* skip = std::getenv("SFS_BENCH_SKIP");

  if (!skip)
    return true;

  std::stringstream list(skip);
  std::string number;

  while (std::getline(list, number, ','))
    if (!number.empty() && std::atoi(number.c_str()) == static_cast<int>(i))
      return false;

  return true;
}

/**
 * Every case planned, keeping the `room` given or else each case's own, a line
 * printed for each, its way and then where its time went, and each judged by
 * `check`; then each kind's p50, p95 and slowest ms, and its p50 and p95 poses
 * grown and their total. Only the cases picked() are planned.
 * @param all the cases
 * @param kinds the kinds the cases are of, in the order they're summed up
 * @param room the metres of room every case keeps; empty for each one's own
 * @param check judges a case's result, given its number and the request as
 * planned
 */
void bench(const std::vector<Case>& all,
           std::span<const char* const> kinds,
           std::optional<float> room,
           const std::function<
               void(std::size_t, const PlanRequest&, const PlanResult&)>& check)
{
  std::vector<std::vector<double>> ms(kinds.size());
  std::vector<std::vector<double>> grown(kinds.size());
  std::vector<std::size_t> slowest(kinds.size(), 0);
  // One planning state for them all, as a scene's plans share its own: the
  // steering's tables are made once.
  const auto state = std::make_shared<PlanningState>();

  for (std::size_t i = 0; i < all.size(); ++i)
  {
    if (!picked(i))
      continue;

    PlanRequest q = all[i].q;
    q.state = state;

    if (room)
      q.tunables.room = *room;

    const PlanResult r = planNow(q);
    const std::size_t k = static_cast<std::size_t>(
        std::find(kinds.begin(), kinds.end(), all[i].kind) - kinds.begin());

    if (k < kinds.size())
    {
      if (ms[k].empty() || r.stats.ms > ms[k][slowest[k]])
        slowest[k] = ms[k].size();

      ms[k].push_back(r.stats.ms);
      grown[k].push_back(static_cast<double>(r.stats.nodes));
    }

    const bool found = r.state == PlanState::Found;
    std::printf(
        "  %s %zu%s%s: %.3f s, %d cusps, %.2f m back; state %d, %u nodes (%d "
        "stretches, %d windows, %d reroutes%s), %.1f ms [curves %.1f heur %.1f "
        "shot %.1f grow %.1f lookups %.1f graph %.1f finish %.1f; checks %llu "
        "+ %llu broad %.1f ms; "
        "costs %llu %.1f ms; rooms %llu %.1f ms]\n",
        all[i].kind.c_str(),
        i,
        all[i].name.empty() ? "" : " ",
        all[i].name.c_str(),
        found ? r.seconds : -1.0f,
        found ? cuspsOf(r.path.segments) : 0,
        found ? backingOf(r.path.segments) : 0.0f,
        static_cast<int>(r.state),
        r.stats.nodes,
        r.stats.stretches,
        r.stats.windows,
        r.stats.reroutes,
        r.stats.plain ? ", plain" : "",
        r.stats.ms,
        r.stats.curvesMs,
        r.stats.heuristicMs,
        r.stats.shotMs,
        r.stats.growMs,
        r.stats.lookupMs,
        r.stats.graphMs,
        r.stats.finishMs,
        static_cast<unsigned long long>(r.stats.checks),
        static_cast<unsigned long long>(r.stats.broadChecks),
        r.stats.checkMs,
        static_cast<unsigned long long>(r.stats.costCalls),
        r.stats.costMs,
        static_cast<unsigned long long>(r.stats.roomReads),
        r.stats.roomMs);

    // A way not found ends at the pose the search came nearest the goal by
    // its heuristic: where it was held up.
    if (r.state == PlanState::Partial && !r.path.points.empty())
    {
      const Pose2 end = r.path.end();
      float apart = std::numeric_limits<float>::infinity();

      for (const Goal& g : q.goals)
        apart = std::min(apart, glm::distance(end.position, g.pose.position));

      std::printf("    (held up at %.1f, %.1f facing %.2f, %.1f m from the "
                  "goal, after %.1f m)\n",
                  end.position.x,
                  end.position.y,
                  end.heading,
                  apart,
                  r.path.length());
    }

    check(i, q, r);
  }

  for (std::size_t k = 0; k < kinds.size(); ++k)
  {
    if (ms[k].empty())
      continue;

    double total = 0.0;

    for (const double n : grown[k])
      total += n;

    char kept[24] = "each its own";

    if (room)
      std::snprintf(kept, sizeof(kept), "%.1f m", *room);

    std::printf("  %s, room %s: n=%zu nodes %.0f (p50 %.0f, p95 %.0f), p50 "
                "%.1f ms, p95 %.1f ms, slowest %.1f ms\n",
                kinds[k],
                kept,
                ms[k].size(),
                total,
                pct(grown[k], 50),
                pct(grown[k], 95),
                pct(ms[k], 50),
                pct(ms[k], 95),
                ms[k][slowest[k]]);
  }
}

} // namespace

int main()
{
  std::vector<Case> all = turns();

  for (const auto make : {&trips, &colliderTrips})
  {
    std::vector<Case> more = make();
    all.insert(all.end(),
               std::make_move_iterator(more.begin()),
               std::make_move_iterator(more.end()));
  }

  // Each way is held to the way checks: a fail anywhere is a test failure,
  // a way flagged for review is printed.
  const Options options;
  const auto checked =
      [&](std::size_t, const PlanRequest& q, const PlanResult& r)
  {
    CHECK(r.state == PlanState::Found);
    const Report report = checkWay(q, r, {}, options);

    for (const Finding& f : report.findings)
    {
      if (f.verdict != Verdict::Pass)
        std::printf("    %s %s: %s\n",
                    f.check.c_str(),
                    verdictName(f.verdict),
                    f.detail.c_str());

      CHECK(f.verdict != Verdict::Fail);
    }
  };

  TEST("with no room kept, the benchmark's ways should all be found and pass "
       "the way checks, and be timed")
  {
    bench(all, KINDS, 0.0f, checked);
  }

  TEST("keeping the default room, the benchmark's ways should all be found "
       "and pass the way checks, and be timed")
  {
    bench(all, KINDS, std::nullopt, checked);
  }

  TEST("turns from a row run up to the fence should all get out of the touch "
       "they start in and pass the way checks, and be timed with their "
       "checks")
  {
    const std::vector<Case> fences = fenceTurns();
    bench(fences,
          KINDS,
          std::nullopt,
          [&](std::size_t i, const PlanRequest& q, const PlanResult& r)
          {
            const auto* counted =
                dynamic_cast<const CountingSpace*>(fences[i].q.space.get());

            // The planner's own looks, before the checks add theirs.
            const uint64_t looks = counted ? counted->taken() : 0;
            checked(i, q, r);

            if (counted)
              std::printf("    fence %zu: %llu shape-by-shape looks\n",
                          i,
                          static_cast<unsigned long long>(looks));
          });
  }

  TEST("the route corpus in SFS_ROUTE_REPLAY, if one's given, should each be "
       "planned again, timed by set")
  {
    int refused = 0;
    int regions = 0;
    const char* folder = std::getenv("SFS_ROUTE_REPLAY");
    std::vector<Case> dumps;

    if (folder)
      dumps = corpus(folder, refused, regions);

    // A game's plans go by its coarse graph, which a dump doesn't keep:
    // SFS_BENCH_GRAPH=1 builds one over the dump's world, as a game does.
    if (std::getenv("SFS_BENCH_GRAPH"))
      for (Case& c : dumps)
        c.q.graph = CoarseGraph::build(*c.q.space, c.q.space->bounds());

    if (!dumps.empty() || refused > 0 || regions > 0)
    {
      std::printf("  route corpus: %zu dumps, %d with a goal region left out, "
                  "%d refused\n",
                  dumps.size(),
                  regions,
                  refused);
      bench(dumps,
            CORPUS_SETS,
            std::nullopt,
            [](std::size_t, const PlanRequest&, const PlanResult&) {});
    }

    CHECK(refused == 0);
  }

  return testing::report("plannerBenchTests");
}
