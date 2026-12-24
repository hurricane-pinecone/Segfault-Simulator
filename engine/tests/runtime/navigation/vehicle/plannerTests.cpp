#include "../../../testHarness.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/fold.h"
#include "engine/runtime/navigation/vehicle/follower.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
// The planner's own heuristics, which their tests read as its search does.
#include "../../../../src/runtime/navigation/vehicle/distanceTable.h"
#include "../../../../src/runtime/navigation/vehicle/obstacleHeuristic.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace
{

constexpr float INF = std::numeric_limits<float>::infinity();

// Lowest factor 1, infinite over a zone: rows not yet worked.
class IdentityNoGo : public CostLayer
{
public:
  explicit IdentityNoGo(Rect r) : zone(r) {}

  float factor(Pose2 p, int) const override
  {
    return zone.contains(p.position) ? INF : 1.0f;
  }

  // The zone kept off.
  Rect zone;
};

// Ground with cells of its own, 0.5 m across, barred over a rectangle and
// dearer over a strip, the rest ordinary: what a footprint is priced over.
class PatchCells : public CostLayer
{
public:
  PatchCells(Rect barred, float escape, float overhang)
      : m_barred(barred), m_escape(escape), m_overhang(overhang)
  {
  }

  CostCells costCells() const override
  {
    return {.cell = 0.5f,
            .escape = m_escape,
            .least = 1.0f,
            .origin = {-100.0f, -100.0f},
            .overhang = m_overhang};
  }

  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int,
                 std::span<float> out) const override
  {
    ++fills;

    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        out[static_cast<std::size_t>(y * width + x)] =
            at(first + glm::ivec2(x, y));
  }

  // A cell's factor, as fillCells() gives it.
  float at(glm::ivec2 c) const
  {
    const glm::vec2 middle = glm::vec2(-100.0f) + (glm::vec2(c) + 0.5f) * 0.5f;

    if (m_barred.contains(middle))
      return INF;

    return middle.y > 20.0f && middle.y < 24.0f ? 1.5f : 1.0f;
  }

  // How many blocks of cells it's been asked to fill.
  mutable std::atomic<int> fills{0};

private:
  Rect m_barred;
  float m_escape = 0.0f;
  float m_overhang = 0.0f;
};

// Ordinary ground with cells of its own, 0.5 m across, cheaper over a strip
// `cheap` its factor from y `from` to `to`: worn ground off to one side.
class CheapStrip : public CostLayer
{
public:
  CheapStrip(float cheap, float from, float to)
      : m_cheap(cheap), m_from(from), m_to(to)
  {
  }

  CostCells costCells() const override
  {
    return {.cell = 0.5f, .least = m_cheap, .origin = {-100.0f, -100.0f}};
  }

  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int,
                 std::span<float> out) const override
  {
    for (int y = 0; y < height; ++y)
    {
      const float middle =
          -100.0f + (static_cast<float>(first.y + y) + 0.5f) * 0.5f;
      const float factor = middle > m_from && middle < m_to ? m_cheap : 1.0f;

      for (int x = 0; x < width; ++x)
        out[static_cast<std::size_t>(y * width + x)] = factor;
    }
  }

private:
  float m_cheap = 1.0f;
  float m_from = 0.0f;
  float m_to = 0.0f;
};

// An upright box standing on the ground.
Shape box(glm::vec2 centre,
          glm::vec2 half,
          uint64_t id,
          float top,
          uint32_t part = 0)
{
  return {.centre = {centre, 0.5f * top},
          .entity = id,
          .half = {half, 0.5f * top},
          .part = part,
          .top = top};
}

// A post: an upright capsule sunk its radius into the ground, so it stands
// its full width from the ground up.
Shape post(glm::vec2 at, float radius, uint64_t id, float top)
{
  const float half = 0.5f * (top - radius);
  return {.bottom = -radius,
          .centre = {at, half},
          .entity = id,
          .half = {radius, radius, half},
          .kind = ShapeKind::Capsule,
          .top = top};
}

// The truck most cases plan for.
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

// A trailer for the truck to tow.
Towed trailer()
{
  return {
      .boxes = {{.back = -2.04f, .front = 4.39f, .half = 1.235f, .top = 3.0f}},
      .drawbar = 4.26f,
      .forwardLimit = 1.43f,
      .hitchBehind = 1.0f};
}

// A fence across x = 20 with a gap `gap` wide round y = 0.
std::vector<Shape> fenceWithGap(float gap)
{
  return {box({20.0f, -(0.5f * gap + 15.0f)}, {0.1f, 15.0f}, 1, 1.2f),
          box({20.0f, 0.5f * gap + 15.0f}, {0.1f, 15.0f}, 2, 1.2f)};
}

// A fence with a gap 2.8 m wide, a narrow one for the truck, and a post
// standing 10 m before it on its middle line, where the truck would line up:
// it has to come at the gap round the post, which takes a search.
std::vector<Shape> gateBehindPost()
{
  std::vector<Shape> shapes = fenceWithGap(2.8f);
  shapes.push_back(box({10.0f, 0.0f}, {0.3f, 0.3f}, 3, 1.2f));
  return shapes;
}

// A plan for the truck among some shapes, from one pose to another.
PlanRequest request(std::vector<Shape> shapes, Pose2 from, Pose2 to)
{
  PlanRequest q;
  q.vehicle = truck();
  q.map = Costmap::build(std::move(shapes));
  q.from = from;
  q.goals = {{.pose = to}};
  return q;
}

// A pen 70 m by 20 m with its only gate at its far end: from inside its near
// end to just outside its near wall is 22 m as the crow flies and about
// 105 m by the gate.
std::vector<Shape> pen()
{
  return {box({25.0f, -10.0f}, {35.0f, 0.15f}, 1, 2.0f),
          box({-10.0f, 0.0f}, {0.15f, 10.0f}, 2, 2.0f),
          box({60.0f, 0.0f}, {0.15f, 10.0f}, 3, 2.0f),
          box({17.5f, 10.0f}, {27.5f, 0.15f}, 4, 2.0f),
          box({57.5f, 10.0f}, {2.5f, 0.15f}, 5, 2.0f)};
}

// Every point of the planned path, its trailer's too, clear of every shape
// by the brute-force oracle, its boxes not grown: it touches nothing solid.
bool clearAll(const PlanRequest& q, const VehiclePath& p)
{
  std::vector<Shape> shapes;
  q.map->shapesIn(q.map->bounds(), shapes);
  const Ground* ground = q.map->ground();
  const Towed* towed = q.vehicle.trailer ? &*q.vehicle.trailer : nullptr;

  for (const PathPoint& pt : p.points)
  {
    if (oracleHit(q.vehicle.boxes, 0.0f, pt.pose, ground, shapes))
      return false;

    if (towed && oracleHit(towed->boxes,
                           0.0f,
                           trailerPose(*towed, pt.pose, pt.hitch),
                           ground,
                           shapes))
      return false;
  }

  return true;
}

// A trailer with a body and a narrow drawbar, its axle `drawbar` behind the
// hitch, and as much of the drawbar bare as `bare`.
Towed shapedTrailer(float drawbar, float bare)
{
  return {.boxes = {{.back = -2.0f,
                     .bottom = 0.4f,
                     .front = drawbar - bare,
                     .half = 1.24f,
                     .top = 2.2f},
                    {.back = drawbar - bare,
                     .bottom = 0.4f,
                     .front = drawbar - 0.05f,
                     .half = 0.2f,
                     .top = 0.9f}},
          .drawbar = drawbar,
          .hitchBehind = 1.3f};
}

// A plan for the truck with a trailer, which may fold as far as its shape lets
// it, its goal asked to be come to with the trailer straight.
PlanRequest towingRequest(std::vector<Shape> shapes,
                          Pose2 from,
                          Pose2 to,
                          const Towed& towed)
{
  PlanRequest q = request(std::move(shapes), from, to);
  q.vehicle.trailer = towed;
  const FoldLimits limits = foldLimits(q.vehicle);
  q.vehicle.trailer->forwardLimit = limits.forward;
  q.vehicle.trailer->reverseLimit = limits.reverse;
  q.goals.front().hitch = 0.0f;
  return q;
}

// Checks a way backs the trailer into the goal: found, clear, its last stretch
// backing, where it was asked, the trailer never past its limits; and tells
// what it came to.
void checkBacksIn(const char* name, const PlanRequest& q)
{
  const PlanResult r = planNow(q);
  float most = 0.0f;

  for (const PathPoint& p : r.path.points)
    if (p.gear < 0)
      most = std::max(most, std::abs(p.hitch));

  std::printf("    (%s: state %d, %u nodes, %.0f ms, %.1f m, %d cusps, folds "
              "%.0f of %.0f deg backing)\n",
              name,
              static_cast<int>(r.state),
              r.stats.nodes,
              r.stats.ms,
              r.path.length(),
              r.path.cusps(),
              most * 180.0f / PI,
              q.vehicle.trailer->reverseLimit * 180.0f / PI);
  CHECK(r.state == PlanState::Found);

  if (r.state != PlanState::Found)
    return;

  CHECK(lastGear(r.path.segments) == -1);
  CHECK(clearAll(q, r.path));
  CHECK(arrives(r.path.points.back().pose, q.goals.front().pose));
  CHECK(q.goals.front().hitchOk(r.path.points.back().hitch));
  CHECK(most <= q.vehicle.trailer->reverseLimit + 1e-3f);
}

// A shed 5 m wide and 14 m deep, open to the west only, its back wall's inside
// at x = 0.
std::vector<Shape> oneDoorShed()
{
  return {box({-7.0f, 2.6f}, {7.0f, 0.1f}, 1, 4.0f),
          box({-7.0f, -2.6f}, {7.0f, 0.1f}, 2, 4.0f),
          box({0.1f, 0.0f}, {0.1f, 2.7f}, 3, 4.0f)};
}

// A truck with a tool 3.6 m wide mounted behind it.
VehicleModel truckWithTool()
{
  VehicleModel v = truck();
  v.boxes.push_back({.back = -4.5f,
                     .bottom = 0.2f,
                     .front = -1.0f,
                     .half = 1.8f,
                     .top = 1.5f});
  v.minRadius = 6.0f;
  return v;
}

// The most a path turns one way without turning back, within a gear: a
// loop turns a whole circle.
float mostTurned(const VehiclePath& p)
{
  float most = 0.0f;
  float left = 0.0f;
  float right = 0.0f;

  for (std::size_t k = 1; k < p.points.size(); ++k)
  {
    if (p.points[k].gear != p.points[k - 1].gear)
      left = right = 0.0f;

    const float d = sfs::math::wrapAngle(p.points[k].pose.heading -
                                         p.points[k - 1].pose.heading);
    left = std::max(left + d, 0.0f);
    right = std::max(right - d, 0.0f);
    most = std::max(most, std::max(left, right));
  }

  return most;
}

// Whether two plans laid the same way, bit for bit: segments and points.
bool samePath(const PlanResult& a, const PlanResult& b)
{
  if (a.state != b.state || a.seconds != b.seconds ||
      a.path.segments.size() != b.path.segments.size() ||
      a.path.points.size() != b.path.points.size())
    return false;

  for (std::size_t i = 0; i < a.path.segments.size(); ++i)
  {
    const Segment& x = a.path.segments[i];
    const Segment& y = b.path.segments[i];

    if (x.gear != y.gear || x.length != y.length || x.k0 != y.k0 ||
        x.k1 != y.k1)
      return false;
  }

  for (std::size_t i = 0; i < a.path.points.size(); ++i)
    if (a.path.points[i].pose.position != b.path.points[i].pose.position ||
        a.path.points[i].pose.heading != b.path.points[i].pose.heading ||
        a.path.points[i].hitch != b.path.points[i].hitch)
      return false;

  return true;
}

// Asks for a plan, and again while it ends at its budget cap and may grow, as
// a game asks till it's found: the last answer.
PlanResult askUntilDone(const PlanRequest& q)
{
  PlanResult r = planNow(q);

  for (int i = 0; i < 32 && r.state == PlanState::Partial && r.mayGrow; ++i)
    r = planNow(q);

  return r;
}
} // namespace

int main()
{
  const auto timed = [](const char* what, const PlanResult& r)
  {
    std::printf("  %s: %u nodes, %u shots, %.0f ms\n",
                what,
                r.stats.nodes,
                r.stats.shots,
                r.stats.ms);
  };
  TEST("open ground should be a continuous-curvature path, no cusps")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 12}, 0.6f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(glm::length(r.path.end().position - glm::vec2(40, 12)) < 0.03f);
  }

  TEST("a gate 2 cm wider than the vehicle should be driven through, lined up "
       "with it or not")
  {
    // The truck is 2.62 m wide, its tool 3.6 m.
    for (const auto& [vehicle, width] :
         {std::pair{truck(), 2.62f}, std::pair{truckWithTool(), 3.6f}})
      for (const float y : {0.0f, 6.0f})
      {
        PlanRequest q = request(
            fenceWithGap(width + 0.02f), {{-10.0f, y}, 0.0f}, {{45, 0}, 0.0f});
        q.vehicle = vehicle;
        const PlanResult r = planNow(q);
        timed("r", r);
        CHECK(r.state == PlanState::Found);
        CHECK(clearAll(q, r.path));
        CHECK(!touchesAlong(q, q.from, 0.0f, r.path.segments).has_value());
        // Through the gate, not round the fence's end.
        CHECK(std::none_of(r.path.points.begin(),
                           r.path.points.end(),
                           [](const PathPoint& p)
                           {
                             return std::abs(p.pose.position.x - 20.0f) <
                                        0.2f &&
                                    std::abs(p.pose.position.y) > 1.0f;
                           }));
      }
  }

  TEST("a pen's fence should be planned round however wide the map is")
  {
    // From in the pen's near end to just outside it, by the gate at its far
    // end.
    const Pose2 from{{0.0f, 0.0f}, 0.0f};
    const Pose2 to{{0.0f, 18.0f}, 0.0f};
    const PlanResult near = planNow(request(pen(), from, to));
    timed("near", near);
    std::vector<Shape> shapes = pen();
    shapes.push_back(box({-900.0f, -900.0f}, {1.0f, 1.0f}, 90, 2.0f));
    shapes.push_back(box({900.0f, 900.0f}, {1.0f, 1.0f}, 91, 2.0f));
    const PlanRequest q = request(std::move(shapes), from, to);
    const PlanResult wide = planNow(q);
    timed("wide", wide);
    CHECK(near.state == PlanState::Found);
    CHECK(wide.state == PlanState::Found);
    CHECK(clearAll(q, wide.path));
    CHECK(wide.stats.nodes <= 2 * near.stats.nodes + 100);
  }

  TEST("a plan kept to an area should stay in it, and be blocked where the "
       "only way round is outside it")
  {
    PlanRequest q = request(pen(), {{0, 0}, 0.0f}, {{0, 22}, 0.0f});
    const PlanResult whole = planNow(q);
    timed("whole", whole);
    CHECK(whole.state == PlanState::Found);

    // The gate's at 45 to 55 m.
    q.within = Rect{{-10.0f, -10.0f}, {30.0f, 30.0f}};
    const PlanResult kept = planNow(q);
    timed("kept", kept);
    CHECK(kept.state == PlanState::Blocked);

    q.within = Rect{{-10.0f, -10.0f}, {70.0f, 30.0f}};
    const PlanResult roomy = planNow(q);
    timed("roomy", roomy);
    CHECK(roomy.state == PlanState::Found);
  }

  TEST("a gate narrower than the truck should be blocked")
  {
    // A pen 16 x 16 round the start, its one gap 2.5 m, narrower than the
    // truck's 2.62.
    const std::vector<Shape> s = {
        box({0, 8}, {8, 0.1f}, 1, 1.2f),
        box({0, -8}, {8, 0.1f}, 2, 1.2f),
        box({-8, 0}, {0.1f, 8}, 3, 1.2f),
        box({8, 1.25f + 3.375f}, {0.1f, 3.375f}, 4, 1.2f),
        box({8, -1.25f - 3.375f}, {0.1f, 3.375f}, 5, 1.2f)};
    const PlanRequest q = request(s, {{0, 0}, 0.0f}, {{30, 0}, 0.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Blocked);
    CHECK(!r.blockers.empty());
  }

  TEST("a goal something stands on should be blocked at once")
  {
    // A parked truck's corner over the goal, open ground everywhere else: no
    // search over everything reachable, what's on the goal as the blocker.
    const std::vector<Shape> parked = {
        box({41.0f, 2.5f}, {3.8f, 1.4f}, 7, 4.0f)};
    const PlanRequest q = request(parked, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.stats.nodes == 0u);
    CHECK(r.blockers.size() == 1u);
    CHECK(!r.blockers.empty() && r.blockers.front().id == 7u);
    // Moved off it, the same goal's found.
    const PlanRequest clear =
        request({box({41.0f, 4.0f}, {3.8f, 1.4f}, 7, 4.0f)},
                {{0, 0}, 0.0f},
                {{40, 0}, 0.0f});
    CHECK(planNow(clear).state == PlanState::Found);
    // Starting touching it, within getting out of it, it isn't refused.
    const PlanRequest escape =
        request(parked, {{40, 0.3f}, 0.0f}, {{40, 0}, 0.0f});
    const PlanResult e = planNow(escape);
    CHECK(e.why.find("where it's to stop") == std::string::npos);
  }

  TEST("a goal on ground the cost layer bars should be blocked at once")
  {
    // Kept off a patch the goal stands in, it isn't searched, as for a goal on
    // a solid.
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    q.cost =
        std::make_shared<IdentityNoGo>(Rect{{38.0f, -3.0f}, {44.0f, 3.0f}});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.stats.nodes == 0u);
    CHECK(r.why.find("ground it's kept off") != std::string::npos);
    // With another goal off it, it's planned to that one.
    q.goals.push_back({.pose = {{40, 10}, 0.0f}});
    const PlanResult other = planNow(q);
    CHECK(other.state == PlanState::Found);
    CHECK(other.goal == 1);
  }

  TEST("a goal sealed off in a pocket should be blocked before anything is "
       "grown, what seals it named")
  {
    // A closed pen 9 m by 5 m round the goal, the start outside: the 2D
    // relaxation of the obstacle heuristic finds the goal sealed off before
    // a pose is grown.
    const std::vector<Shape> pocket = {
        box({40.0f, 2.6f}, {4.6f, 0.1f}, 1, 2.0f),
        box({40.0f, -2.6f}, {4.6f, 0.1f}, 2, 2.0f),
        box({35.4f, 0.0f}, {0.1f, 2.6f}, 3, 2.0f),
        box({44.6f, 0.0f}, {0.1f, 2.6f}, 4, 2.0f)};
    PlanRequest q = request(pocket, {{0, 0}, 0.0f}, {{39.0f, 0.0f}, 0.0f});
    q.nodeBudget = 3000;
    CHECK(!touches(q, q.goals[0].pose, std::nullopt).has_value());
    const PlanResult r = planNow(q);
    std::printf("  pocket: %u nodes, %s\n", r.stats.nodes, r.why.c_str());
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.stats.nodes == 0u);
    CHECK(!r.blockers.empty());
  }

  TEST("a towed goal sealed in a pen should be blocked before anything is "
       "grown, the start outside")
  {
    // A closed pen 30 m by 8 m round the goal, long enough for the rig and
    // its trailer to stand in.
    const std::vector<Shape> closed = {
        box({40.0f, 4.0f}, {15.0f, 0.1f}, 1, 2.0f),
        box({40.0f, -4.0f}, {15.0f, 0.1f}, 2, 2.0f),
        box({25.0f, 0.0f}, {0.1f, 4.0f}, 3, 2.0f),
        box({55.0f, 0.0f}, {0.1f, 4.0f}, 4, 2.0f)};
    PlanRequest q = request(closed, {{0, 0}, 0.0f}, {{45.0f, 0.0f}, 0.0f});
    q.vehicle.trailer = trailer();
    CHECK(!touches(q, q.goals[0].pose, 0.0f).has_value());
    const PlanResult r = planNow(q);
    std::printf("  towed, pen: state %d, %u nodes, %s\n",
                static_cast<int>(r.state),
                r.stats.nodes,
                r.why.c_str());
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.stats.nodes == 0u);
    CHECK(!r.blockers.empty());
  }

  TEST("a search grown as far as it may should say so, never that there's no "
       "way")
  {
    // Asked again, its cap doubles up to mostDoublings times; then it's
    // Partial and may grow no further.
    PlanRequest q = request(gateBehindPost(), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 64;
    q.budgetCap = 64;
    q.mostDoublings = 1;
    q.state = std::make_shared<PlanningState>();
    q.requester = 1;
    q.resumeKey = 9;
    const PlanResult first = planNow(q);
    CHECK(first.state == PlanState::Partial);
    CHECK(first.mayGrow);
    const PlanResult second = planNow(q);
    CHECK(second.state == PlanState::Partial);
    CHECK(second.doublings == 1u);
    CHECK(!second.mayGrow);
  }

  TEST("pulling away should be timed as the speed profile gets up to speed, "
       "less on the move, and a stop at the end")
  {
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const float top = q.vehicle.topSpeed;
    // From a stand on a long straight, the profile loses the time pulling
    // away to top speed and stopping at its end, over driving it at speed.
    const std::vector<Segment> far{{1, 80.0f, 0.0f, 0.0f}};
    const float lost = timeOf(q, q.from, 0.0f, far) - 80.0f / top;
    const float expected =
        q.vehicle.pullAwaySeconds(top) + q.vehicle.stopSeconds(top);
    std::printf("  pulling away and stopping lose %.3f s by the profile, "
                "%.3f s by the model\n",
                lost,
                expected);
    CHECK(std::abs(lost - expected) < 0.02f);

    // Rolling forward at top speed, nothing is lost pulling away; a little
    // slower, the rest of it.
    PlanRequest fast = q;
    fast.startSpeed = top;
    const float rolling = timeOf(fast, q.from, 0.0f, far) - 80.0f / top;
    CHECK(std::abs(rolling - q.vehicle.stopSeconds(top)) < 0.02f);
    PlanRequest slow = q;
    slow.startSpeed = 0.5f * top;
    const float slower = timeOf(slow, q.from, 0.0f, far) - 80.0f / top;
    CHECK(slower > rolling && slower < lost);

    // A way with no length takes no time.
    CHECK(timeOf(q, q.from, 0.0f, {}) == 0.0f);
  }

  TEST("a plan setting off rolling the other way should take the stop and "
       "change of direction its profile times its start at")
  {
    const PlanRequest stand = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    PlanRequest backing = stand;
    backing.startSpeed = -2.0f;
    const PlanResult fromStand = planNow(stand);
    const PlanResult rolling = planNow(backing);
    CHECK(fromStand.state == PlanState::Found);
    CHECK(rolling.state == PlanState::Found);
    CHECK(std::abs(rolling.path.length() - fromStand.path.length()) < 1e-3f);
    // What rolling back first costs over setting off from a stand, timed
    // over the same way.
    const float extra =
        timeOf(backing, backing.from, 0.0f, fromStand.path.segments) -
        timeOf(stand, stand.from, 0.0f, fromStand.path.segments);
    const float taken = rolling.seconds - fromStand.seconds;
    std::printf(
        "  rolling back first: %.3f s taken, %.3f s timed\n", taken, extra);
    CHECK(std::abs(taken - extra) < 1e-3f);
    CHECK(std::abs(taken - stand.vehicle.reverseSeconds(2.0f, 0.0f)) < 1e-3f);
  }

  TEST("touches() should be the planner's own goal check, by its exact boxes")
  {
    // The truck's left side at y 1.31; a wall's face 1 cm inside it, then
    // 1 cm past it.
    const auto wallAt = [](float face) -> std::vector<Shape> {
      return {box({40.0f, face + 0.5f}, {6.0f, 0.5f}, 9, 2.0f)};
    };
    const Pose2 goal{{40, 0}, 0.0f};
    const PlanRequest near = request(wallAt(1.30f), {{0, 0}, 0.0f}, goal);
    const std::optional<Hit> hit = touches(near, goal, std::nullopt);
    CHECK(hit.has_value() && hit->id == 9u);
    CHECK(planNow(near).state == PlanState::Blocked);
    const PlanRequest off = request(wallAt(1.32f), {{0, 0}, 0.0f}, goal);
    CHECK(!touches(off, goal, std::nullopt).has_value());
    CHECK(planNow(off).state == PlanState::Found);
  }

  TEST("touchesAlong() should say where a game's own way first touches")
  {
    // A post 1 m across at x = 20 on the line; the truck's nose 3.87 m
    // ahead of its reference point.
    const std::vector<Shape> pole = {box({20.0f, 0.0f}, {0.5f, 0.5f}, 7, 2.0f)};
    const PlanRequest q = request(pole, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const std::vector<Segment> through{{1, 30.0f, 0.0f, 0.0f}};
    const std::optional<float> at =
        touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, through);
    CHECK(at.has_value());

    if (at)
      CHECK(std::abs(*at - (19.5f - 3.87f)) < 0.15f);

    // Beside it, 3 m off: clear.
    CHECK(!touchesAlong(q, {{0, 3.0f}, 0.0f}, 0.0f, through).has_value());
    // Backing up through it touches too: either gear is checked.
    const std::vector<Segment> back{{-1, 30.0f, 0.0f, 0.0f}};
    CHECK(touchesAlong(q, {{40, 0}, 0.0f}, 0.0f, back).has_value());
    // Starting touching it, getting out within ESCAPE_REACH: let off.
    const std::vector<Segment> out{{-1, 4.0f, 0.0f, 0.0f}};
    CHECK(!touchesAlong(q, {{17.0f, 0}, 0.0f}, 0.0f, out).has_value());
    // Only what it starts touching is let off: a rock behind it, met while
    // it's still getting out, its tail 0.99 m off the rock's face, is a
    // touch.
    std::vector<Shape> rockBehind = pole;
    rockBehind.push_back(box({14.5f, 0.0f}, {0.4f, 0.4f}, 8, 2.0f));
    const PlanRequest behind =
        request(rockBehind, {{17.0f, 0}, 0.0f}, {{5, 0}, 0.0f});
    const std::vector<Segment> backOut{{-1, 2.0f, 0.0f, 0.0f}};
    const std::optional<float> rockAt =
        touchesAlong(behind, {{17.0f, 0}, 0.0f}, 0.0f, backOut);
    CHECK(rockAt.has_value());

    if (rockAt)
      CHECK(std::abs(*rockAt - 0.99f) < 0.15f);

    // Ending against it, as onto a hitch: let off only when the way names it.
    const std::vector<Segment> onto{{1, 15.8f, 0.0f, 0.0f}};
    const uint64_t partner[] = {7};
    const uint64_t other[] = {8};
    CHECK(touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto).has_value());
    CHECK(!touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto, partner).has_value());
    CHECK(touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto, other).has_value());
    // Something else beside where it ends, met in its last metres: a touch,
    // its partner let off or not.
    std::vector<Shape> withRock = pole;
    withRock.push_back(post({17.3f, 1.5f}, 0.4f, 8, 1.0f));
    const PlanRequest rocky =
        request(withRock, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const std::optional<float> rock =
        touchesAlong(rocky, {{0, 0}, 0.0f}, 0.0f, onto, partner);
    CHECK(rock.has_value());

    if (rock)
      CHECK(*rock > 15.8f - ESCAPE_REACH);

    // A curve's poses, sampled as a game lays them: the same answer.
    const std::vector<Segment> arc{{1, 10.0f, 0.2f, 0.2f}};
    CHECK(!touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, arc).has_value());

    // A live look-ahead's, one rig kept and asked again and again, finds the
    // same contacts as the request's.
    PlanRequest kept = q;
    kept.vehicle.mayReverse = true;
    const RigCheck rig(kept);
    const std::optional<float> again =
        touchesAlong(rig, {{0, 0}, 0.0f}, 0.0f, through, {});
    CHECK(again.has_value() && at && *again == *at);
    CHECK(!touchesAlong(rig, {{0, 3.0f}, 0.0f}, 0.0f, through, {}).has_value());
    CHECK(touchesAlong(rig, {{40, 0}, 0.0f}, 0.0f, back, {}).has_value());
  }

  TEST("getting out of a touch it starts in, a way should touch only the "
       "shapes it stands against, and get no closer to any of them")
  {
    // The truck's nose reaches 3.87 m ahead of its reference point and its
    // sides 1.31 m out. Each solid below starts 1 cm inside its boxes, as the
    // check grows them by its rounding.
    const Pose2 start{{0.0f, 0.0f}, 0.0f};
    const Shape wall = box({4.011f, 0.0f}, {0.15f, 3.0f}, 3, 2.0f);
    const PlanRequest against = request({wall}, start, {{-10.0f, 0.0f}, 0.0f});
    // Backing away from a wall it starts against is let off; going on into it
    // isn't.
    const std::vector<Segment> backAway{{-1, 4.0f, 0.0f, 0.0f}};
    CHECK(!touchesAlong(against, start, 0.0f, backAway).has_value());
    const std::vector<Segment> onInto{{1, 0.5f, 0.0f, 0.0f}};
    CHECK(touchesAlong(against, start, 0.0f, onInto).has_value());

    // Planned again from half a millimetre further in, as a rig stopped and
    // set off again may stand, the way is held to the first plan's depth when
    // it's handed on, so restarts can't add their rounding up.
    const PlanResult first = planNow(against);
    CHECK(first.state == PlanState::Found);
    CHECK(first.startIn != nullptr);
    PlanRequest restart = against;
    restart.from.position.x += 0.0005f;
    const PlanResult loose = planNow(restart);
    restart.startIn = first.startIn;
    const PlanResult held = planNow(restart);
    CHECK(held.state == PlanState::Found);
    const auto depthOf = [](const PlanResult& r) {
      return r.startIn && !r.startIn->empty() ? r.startIn->front().depth
                                              : -1.0f;
    };

    if (first.startIn && loose.startIn && held.startIn)
    {
      CHECK(std::abs(depthOf(loose) - depthOf(first) - 0.0005f) < 2e-4f);
      CHECK(depthOf(held) == depthOf(first));
    }

    // A creep of 0.8 mm more is within rounding of where it stands, but not
    // of where it was first held.
    const std::vector<Segment> creep{{1, 0.0008f, 0.0f, 0.0f}};
    CHECK(touchesAlong(restart, restart.from, 0.0f, creep).has_value());
    restart.startIn = nullptr;
    CHECK(!touchesAlong(restart, restart.from, 0.0f, creep).has_value());

    // A fence of one body, two parts: a rail along the truck's left side,
    // and a rail across its way a metre ahead of its nose, joined at the
    // corner.
    const Shape along = box({10.0f, 1.401f}, {12.0f, 0.1f}, 5, 2.0f, 0);
    const Shape across = box({4.971f, -1.0f}, {0.1f, 2.5f}, 5, 2.0f, 1);
    const PlanRequest railOnly =
        request({along}, start, {{20.0f, -5.0f}, 0.0f});
    const PlanRequest corner =
        request({along, across}, start, {{-10.0f, 0.0f}, 0.0f});

    // The rig's own check names the rail it stands against, part by part.
    {
      const RigCheck rig(corner);
      std::vector<Overlap> letOff;
      rig.letOffAt(start, 0.0f, {}, letOff);
      CHECK(letOff.size() == 1u);

      if (letOff.size() == 1u)
      {
        CHECK(letOff[0].id == 5u && letOff[0].part == 0u);
        CHECK(std::abs(letOff[0].depth - 0.01f) < 2e-3f);
      }
    }

    // Sliding along the rail it stands against is let off; turning into it
    // isn't.
    const std::vector<Segment> ahead{{1, 2.0f, 0.0f, 0.0f}};
    CHECK(!touchesAlong(railOnly, start, 0.0f, ahead).has_value());
    const std::vector<Segment> towards{{1, 2.0f, 0.1f, 0.1f}};
    CHECK(touchesAlong(railOnly, start, 0.0f, towards).has_value());
    // Nor is drifting into it a little at a time: a bend that brings the rig
    // 1 cm nearer over 2 m, well under a millimetre a step, is judged against
    // how deep it stood at the start, not at the step before.
    const std::vector<Segment> drift{{1, 2.0f, 0.005f, 0.005f}};
    CHECK(touchesAlong(railOnly, start, 0.0f, drift).has_value());
    // Sliding along it into the rail across, the same body's other part: a
    // touch where the nose meets it, a metre on.
    const std::optional<float> met = touchesAlong(corner, start, 0.0f, ahead);
    CHECK(met.has_value());

    if (met)
      CHECK(std::abs(*met - 1.0f) < 0.15f);

    // A start in a pocket, 1 cm into walls on three sides, still
    // backs out of it and on to its goal.
    const std::vector<Shape> pocket{
        wall,
        box({3.0f, 1.451f}, {1.0f, 0.15f}, 6, 2.0f),
        box({3.0f, -1.451f}, {1.0f, 0.15f}, 7, 2.0f)};
    const PlanRequest out = request(pocket, start, {{-10.0f, 0.0f}, 0.0f});
    CHECK(touches(out, start, std::nullopt).has_value());
    const PlanResult r = planNow(out);
    CHECK(r.state == PlanState::Found);
    // The way out is judged step by step as a game's check of it is, from
    // the same start, so that check never finds what the planner let by.
    CHECK(!touchesAlong(out, start, 0.0f, r.path.segments).has_value());
    const PlanResult fromWall = planNow(against);
    CHECK(fromWall.state == PlanState::Found);
    CHECK(!touchesAlong(against, start, 0.0f, fromWall.path.segments)
               .has_value());
  }

  TEST("turning round in a dead-end lane should back up, not fail")
  {
    // A lane 6 m wide, closed at x = 30: in facing +x, out facing -x.
    const std::vector<Shape> s = {box({15, 3.0f + 0.5f}, {20, 0.5f}, 1, 2),
                                  box({15, -3.0f - 0.5f}, {20, 0.5f}, 2, 2),
                                  box({30.5f, 0}, {0.5f, 4}, 3, 2)};
    const PlanRequest q = request(s, {{22, 0}, 0.0f}, {{15, 0}, PI});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() >= 1);
    CHECK(clearAll(q, r.path));
  }

  TEST("a route passing within a millimetre of a solid should be planned, not "
       "crash")
  {
    // The coarse route's points land where the map's grid puts them, so the
    // distant solids, which set its extent, are part of the case: one point
    // comes 0.26 mm from a rail's face, nearer than the contact tolerance.
    const std::vector<Shape> s = {
        box({12.89991f, -16.5f}, {1.19999695f, 0.05f}, 1, 1.21f),
        box({15.299902f, -16.5f}, {1.19999695f, 0.05f}, 2, 1.21f),
        box({19.8749733f, -16.5f}, {1.1250248f, 0.05f}, 3, 1.21f),
        box({27.08f, -20.0f}, {2.48f, 1.31f}, 4, 3.56f),
        {.bottom = -1.87567902f,
         .centre = {-541.280396f, 270.030609f, 28.264946f},
         .entity = 5,
         .half = {0.698555946f, 0.0f, 0.836731911f},
         .kind = ShapeKind::Capsule,
         .rotation = {0.740902424f, 0.0f, 0.0f, 0.67161268f},
         .top = 1.1948967f},
        {.bottom = -1.01273918f,
         .centre = {448.369965f, 285.985992f, 20.1217957f},
         .entity = 6,
         .half = {0.966072679f, 0.0f, 1.15716398f},
         .kind = ShapeKind::Capsule,
         .rotation = {0.825091302f, 0.0f, 0.0f, -0.564999402f},
         .top = 3.23373604f},
        {.bottom = -0.399194717f,
         .centre = {35.4641228f, 594.833374f, 31.2584782f},
         .entity = 7,
         .half = {0.691016972f, 0.0f, 0.827701628f},
         .kind = ShapeKind::Capsule,
         .rotation = {0.583830178f, 0.0f, 0.0f, 0.81187582f},
         .top = 2.63824081f}};
    PlanRequest q = request(s,
                            {{17.0329971f, -27.568594f}, -1.57079637f},
                            {{15.2481613f, -12.9367313f}, 0.717480719f});
    q.vehicle.boxes = {{.back = -1.10000014f,
                        .front = 3.86000037f,
                        .half = 1.31f,
                        .top = 3.56f},
                       {.back = -3.21658015f,
                        .bottom = 0.3f,
                        .front = -0.904579878f,
                        .half = 1.79f,
                        .top = 1.46f}};
    q.vehicle.minRadius = 4.19287634f;
    q.tunables.room = 0.0f;
    q.tunables.epsilon = 1.0f;
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
  }

  TEST("a short reposition should back up rather than go round a ring")
  {
    // A corner of a lap round a fenced area, a fence 4 m ahead and 3 m to the
    // right and the next leg starting 2.5 m off, turned 60 degrees left; a
    // pass starting half a metre behind where the last ended; and a lane
    // change of half a metre. Nothing caps the turning: the way found is
    // clear, never shorter than the Reeds-Shepp way there, and never a loop.
    const std::vector<Shape> s = {box({4.5f, 0}, {0.1f, 20}, 1, 1.2f),
                                  box({0, -4.5f}, {20, 0.1f}, 2, 1.2f)};

    for (const Pose2 to : {Pose2{{-1.5f, 2.0f}, 1.05f},
                           Pose2{{-0.5f, 0.1f}, -0.17f},
                           Pose2{{-5.5f, 0.5f}, 0.0f}})
    {
      const PlanRequest q = request(s, {{-6.0f, 0.0f}, 0.0f}, to);
      const PlanResult r = planNow(q);
      timed("r", r);
      CHECK(r.state == PlanState::Found);
      CHECK(clearAll(q, r.path));
      const float least = reedsSheppLength(q.from, to, q.vehicle.minRadius);
      std::printf("    (%.1f m, %.1f s, %d cusps, turned %.0f deg; "
                  "Reeds-Shepp %.1f m)\n",
                  r.path.length(),
                  r.seconds,
                  r.path.cusps(),
                  mostTurned(r.path) * 180.0f / PI,
                  least);
      CHECK(r.path.length() >= least - 1e-2f);
      CHECK(mostTurned(r.path) < PI * 5.0f / 3.0f);
    }
  }

  TEST("the same request should give the same path, whatever else runs")
  {
    const PlanRequest q =
        request(fenceWithGap(3.0f), {{0, 6}, 0.3f}, {{40, -4}, -0.2f});
    const PlanResult a = planNow(q);
    timed("a", a);
    std::atomic<bool> stop = false;
    std::vector<std::thread> busy;

    for (int i = 0; i < 4; ++i)
      busy.emplace_back(
          [&]
          {
            volatile double x = 0;

            while (!stop)
              x = x + 1.0;
          });

    const PlanResult b = planNow(q);
    stop = true;

    for (auto& t : busy)
      t.join();

    CHECK(a.path.points.size() == b.path.points.size());
    bool same = a.path.points.size() == b.path.points.size();

    for (std::size_t i = 0; same && i < a.path.points.size(); ++i)
      same = a.path.points[i].pose.position == b.path.points[i].pose.position;

    CHECK(same);
    CHECK(a.stats.nodes == b.stats.nodes);
  }

  TEST("a search split into small budgets should end as one big one")
  {
    PlanRequest q = request(gateBehindPost(), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 1u << 20;
    const PlanResult whole = planNow(q);
    timed("whole", whole);
    q.nodeBudget = 64;
    int partials = 0;
    const PlanResult split = planNow(q, [&](const PlanResult&) { ++partials; });
    timed("split", split);
    std::printf("  whole %.3f s, split %.3f s\n", whole.seconds, split.seconds);
    CHECK(whole.state == PlanState::Found);
    CHECK(split.state == PlanState::Found);
    CHECK(partials > 0);
    CHECK(std::abs(whole.seconds - split.seconds) < 1e-3f);
  }

  TEST("a request asked again after it ended at its budget cap should plan "
       "with its cap doubled each time, ending as one plan with a cap big "
       "enough would")
  {
    // Doubled often enough to get from the small cap to what the window
    // needs.
    PlanRequest q = request(gateBehindPost(), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 64;
    q.budgetCap = 1u << 20;
    q.mostDoublings = 12;
    const PlanResult whole = planNow(q);
    q.state = std::make_shared<PlanningState>();
    q.requester = 1;
    q.budgetCap = 128;
    q.resumeKey = 7;
    const PlanResult capped = planNow(q);
    CHECK(capped.mayGrow);
    CHECK(capped.doublings == 0u);
    const PlanResult grown = askUntilDone(q);
    CHECK(grown.doublings > 0u);
    std::printf("      nodes: whole %u, capped %u, then %u after %u "
                "doublings\n",
                whole.stats.nodes,
                capped.stats.nodes,
                grown.stats.nodes,
                grown.doublings);
    CHECK(whole.state == PlanState::Found);
    CHECK(capped.state == PlanState::Partial);
    CHECK(grown.state == PlanState::Found);
    // Its window's budget doubles from the same first budget to a cap past
    // what it needs, so it grows what the plan with the big cap grows.
    CHECK(grown.stats.nodes == whole.stats.nodes);
    CHECK(std::abs(grown.seconds - whole.seconds) < 1e-3f);

    // Without a key, or asked from elsewhere, it starts at its own cap.
    q.budgetCap = 128;
    planNow(q);
    q.from.position.x += 0.5f;
    q.budgetCap = 1u << 20;
    const PlanResult elsewhere = planNow(q);
    q.resumeKey = 0;
    const PlanResult fresh = planNow(q);
    CHECK(elsewhere.state == PlanState::Found);
    CHECK(elsewhere.doublings == 0u);
    CHECK(elsewhere.stats.nodes == fresh.stats.nodes);
  }

  TEST("a plan left at its cap should be its requester's alone to grow, and "
       "be let go once the steps it's kept for have passed")
  {
    PlanRequest q = request(gateBehindPost(), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 64;
    q.mostDoublings = 12;
    PlanningState::Settings settings;
    settings.keptSteps = 10;
    q.state = std::make_shared<PlanningState>(settings);
    q.resumeKey = 7;

    // Each asks at its cap: one asking again plans with its cap doubled.
    const auto leave = [&](uint64_t requester, uint64_t step)
    {
      q.requester = requester;
      q.step = step;
      q.budgetCap = 128;
      CHECK(planNow(q).state == PlanState::Partial);
    };
    const auto again = [&](uint64_t requester, uint64_t step)
    {
      q.requester = requester;
      q.step = step;
      q.budgetCap = 1u << 20;
      return askUntilDone(q);
    };

    // Another requester's plan under the same key isn't grown.
    leave(1, 100);
    const PlanResult other = again(2, 101);
    CHECK(other.state == PlanState::Found);
    CHECK(other.doublings == 0u);
    // Its own is, within the steps.
    const PlanResult own = again(1, 110);
    CHECK(own.state == PlanState::Found);
    CHECK(own.doublings > 0u);

    // Asked past the steps, it starts at its own cap.
    leave(1, 200);
    const PlanResult late = again(1, 211);
    CHECK(late.state == PlanState::Found);
    CHECK(late.doublings == 0u);

    // The state's forget() lets go of it by the step, asked or not.
    leave(1, 300);
    q.state->forget(311);
    const PlanResult forgotten = again(1, 305);
    CHECK(forgotten.doublings == 0u);
    leave(1, 400);
    q.state->forget(410);
    const PlanResult kept = again(1, 405);
    CHECK(kept.doublings > 0u);
  }

  TEST("plans sharing a planning state should be the plans made without one")
  {
    const PlanRequest q =
        request(gateBehindPost(), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    const PlanResult alone = planNow(q);
    PlanRequest shared = q;
    shared.state = std::make_shared<PlanningState>();
    const PlanResult first = planNow(shared);
    const PlanResult second = planNow(shared);
    CHECK(alone.state == PlanState::Found);
    CHECK(samePath(first, alone));
    CHECK(samePath(second, alone));
  }

  // One way, one answer. A game's look-ahead checks the points it's handed as
  // drivenSteps(); the planner's final check takes a path in that same form,
  // so what it found is clear when checked so.
  TEST("a path's driven steps should lay it again where its samples are")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 12}, 0.6f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    const std::vector<Segment> steps = drivenSteps(r.path);
    CHECK(!steps.empty());
    const Pose2 end = endOf(r.path.start, steps);
    CHECK(glm::length(end.position - r.path.end().position) < 0.01f);
    CHECK(std::abs(sfs::math::wrapAngle(end.heading - r.path.end().heading)) <
          1.0e-3f);
    CHECK(std::abs(lengthOf(steps) - r.path.length()) < 0.01f);
    // A cusp, the same point twice, is no step; each step's gear is the
    // later point's.
    const std::vector<Pose2> poses = {
        {{0, 0}, 0.0f}, {{1, 0}, 0.0f}, {{1, 0}, 0.0f}, {{0.5f, 0}, 0.0f}};
    const std::vector<float> along = {0.0f, 1.0f, 1.0f, 1.5f};
    const std::vector<int> gears = {1, 1, -1, -1};
    const std::vector<Segment> cusp = drivenSteps(poses, along, gears);
    CHECK(cusp.size() == 2);
    CHECK(cusp.size() == 2 && cusp[0].gear == 1 && cusp[1].gear == -1);
  }

  TEST("the speed profile should stop at cusps and slow for the tight curve")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{0, 2}, PI});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    bool ok = true;

    for (std::size_t i = 1; i < r.path.points.size(); ++i)
    {
      const PathPoint& p = r.path.points[i];

      if (p.gear != r.path.points[i - 1].gear)
        ok = ok && p.speed == 0.0f;

      if (std::abs(p.curvature) > 1e-3f)
        ok = ok && p.speed <= std::sqrt(q.vehicle.lateralAccel /
                                        std::abs(p.curvature)) +
                                  1e-3f;
    }

    CHECK(ok);
    CHECK(r.path.points.back().speed == 0.0f);
  }

  TEST("following should drive the path exactly to its end")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{30, 10}, 1.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    Follower f;
    f.setPath(r.path);
    int frames = 0;

    while (!f.step(1.0f / 60.0f).done && frames < 60 * 120)
      ++frames;

    CHECK(glm::length(f.pose().position - glm::vec2(30, 10)) < 0.01f);
    CHECK(frames < 60 * 60);
  }

  TEST("following should reach a cusp a few millimetres ahead from rest and "
       "change gear")
  {
    // A path handed over from where a vehicle stands, just short of its cusp:
    // its profile is 0 there, so only creeping brings it up to it.
    VehiclePath path;
    path.points = {{0.0f, {{0.0f, 0.0f}, 0.0f}},
                   {0.005f, {{0.005f, 0.0f}, 0.0f}},
                   {0.005f, {{0.005f, 0.0f}, 0.0f}, 0.0f, -1},
                   {1.0f, {{-0.99f, 0.0f}, 0.0f}, 0.0f, -1}};
    Follower f;
    f.setPath(path);
    int frames = 0;

    while (!f.step(1.0f / 60.0f).done && frames < 60 * 30)
      ++frames;

    CHECK(f.s() >= 1.0f - 1.0e-4f);
    CHECK(frames < 60 * 30);
  }

  TEST("following should reach its end a few millimetres ahead from rest")
  {
    VehiclePath path;
    path.points = {
        {0.0f, {{0.0f, 0.0f}, 0.0f}}, {0.005f, {{0.005f, 0.0f}, 0.0f}}};
    Follower f;
    f.setPath(path);
    int frames = 0;

    while (!f.step(1.0f / 60.0f).done && frames < 60 * 10)
      ++frames;

    CHECK(frames < 60 * 10);
  }

  TEST("the stopping distance should be the one the follower stands by: "
       "braking from speed v to a stop named that far ahead, it stands there "
       "without a hard stop")
  {
    // v * dt + v^2 / 2b, and stopSpeed its inverse.
    CHECK(std::abs(Follower::stoppingDistance(4.0f, 2.0f) - 4.0f) < 1.0e-5f);
    CHECK(std::abs(Follower::stoppingDistance(-4.0f, 2.0f, 0.5f) - 6.0f) <
          1.0e-5f);
    CHECK(
        std::abs(Follower::stopSpeed(
                     Follower::stoppingDistance(3.0f, 1.5f, 0.1f), 1.5f, 0.1f) -
                 3.0f) < 1.0e-4f);
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{80, 0}, 0.0f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    const float dt = 1.0f / 60.0f;
    const float brake = q.vehicle.brake;
    Follower f;
    f.setVehicle(q.vehicle);
    f.setPath(r.path);

    // Up to speed, then a stop named its stopping distance ahead.
    while (f.speed() < 0.5f * q.vehicle.topSpeed && f.s() < 40.0f)
      f.step(dt);

    const float v = f.speed();
    const float stopAt = f.s() + Follower::stoppingDistance(v, brake, dt);
    bool hard = false;
    bool stood = false;

    for (int i = 0; i < 60 * 60 && !stood; ++i)
    {
      const Follower::State st =
          f.step(dt, std::numeric_limits<float>::infinity(), stopAt);
      hard = hard || st.hardStopFrom > 0.0f;
      stood = f.speed() == 0.0f;
    }

    CHECK(v > 1.0f);
    CHECK(stood && !hard);
    CHECK(std::abs(f.s() - stopAt) < 0.05f);
  }

  TEST("the follower should brake at its derived rate, the one its speed "
       "profile is priced with, and tell a stop named too late")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{60, 0}, 0.0f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    // Its drive brakes at the rate its profile was priced with.
    const float brake = q.vehicle.brake;
    const float dt = 1.0f / 60.0f;
    const auto drive =
        [&](float stopAt, float fromS, float* hardest, float* fastestBraking)
    {
      Follower f;
      f.setVehicle(
          {.accel = q.vehicle.accel, .brake = brake, .shuttleSeconds = 0.5f});
      f.setPath(r.path);
      *hardest = 0.0f;
      *fastestBraking = 0.0f;
      float last = 0.0f;

      for (int k = 0; k < 60 * 120; ++k)
      {
        const Follower::State st =
            f.step(dt, INF, f.s() >= fromS ? stopAt : INF);
        *hardest = std::max(*hardest, st.hardStopFrom);
        const float v = std::abs(f.speed());

        if (v > 0.0f)
          *fastestBraking = std::max(*fastestBraking, (last - v) / dt);

        last = v;

        if (st.done || (f.s() >= fromS && v == 0.0f && f.s() > 0.0f))
          break;
      }

      return f.s();
    };
    float hardest = 0.0f;
    float braking = 0.0f;
    // Its own profile's stop at the end is braked for, never harder than its
    // rate.
    drive(INF, 0.0f, &hardest, &braking);
    CHECK(hardest == 0.0f);
    CHECK(braking <= brake + 1e-3f);
    // A stop named well ahead: braked for at its rate, stood on it.
    const float stood = drive(30.0f, 5.0f, &hardest, &braking);
    CHECK(std::abs(stood - 30.0f) < 1e-3f);
    CHECK(hardest == 0.0f);
    CHECK(braking <= brake + 1e-3f);
    // Named nearer than its brakes reach once going: never past it, told.
    const float cut = drive(10.3f, 10.0f, &hardest, &braking);
    CHECK(cut <= 10.3f + 1e-4f);
    CHECK(hardest > Follower::CREEP);
  }

  TEST("a cusp should be priced at its real time: the shuttle standing plus "
       "the time lost braking and pulling away, as metres at the turn speed")
  {
    VehicleModel m = truck();
    m.shuttleSeconds = 0.5f;
    m.accel = 1.0f;
    m.brake = 2.0f;
    m.reverseSpeed = 2.0f;
    // Both sides at 2 m/s: 0.5 + 2/(2*2) + 2/(2*1) = 2 s.
    CHECK(std::abs(m.cuspSeconds(2.0f) - 2.0f) < 1e-4f);
    // Gentler brakes and pull-away: a dearer cusp; no shuttle: only the lost
    // time.
    VehicleModel soft = m;
    soft.accel = 0.5f;
    soft.brake = 0.5f;
    CHECK(soft.cuspSeconds(2.0f) > m.cuspSeconds(2.0f));
    m.shuttleSeconds = 0.0f;
    CHECK(std::abs(m.cuspSeconds(2.0f) - 1.5f) < 1e-4f);

    // The search prices it as that time driven at the turn speed, 2 m/s,
    // plus its penalty: 2 s is 4 m, and a penalty of 1 s 2 m more.
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{0, 0}, 0.0f});
    q.vehicle = m;
    q.vehicle.shuttleSeconds = 0.5f;
    q.vehicle.reversePenalty = 1.0f;
    q.vehicle.cuspPenalty = 0.0f;
    q.tunables.turnSpeed = 2.0f;
    q.tunables.nonStraight = 0.0f;
    CHECK(std::abs(searchCosts(q.vehicle, q.tunables).cuspMetres - 4.0f) <
          1e-3f);
    // Walked, forward 5 m then backing 5 m at the same speed both ways, it
    // costs the metres and the cusp; penalised, its penalty on top, and each
    // metre backing its factor.
    const std::vector<Segment> there = {
        {1, 5.0f, 0.0f, 0.0f}, {-1, 5.0f, 0.0f, 0.0f}};
    const float walked = costOf(q, q.from, 0.0f, there, false);
    CHECK(std::abs(walked - (10.0f + 4.0f)) < 1e-2f);
    q.vehicle.reversePenalty = 2.0f;
    q.vehicle.cuspPenalty = 1.0f;
    CHECK(std::abs(costOf(q, q.from, 0.0f, there, false) -
                   (5.0f + 2.0f * 5.0f + 6.0f)) < 1e-2f);
  }

  TEST("the speed profile's time should stand each cusp its shuttle time")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{0, 2}, PI});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    int cusps = 0;

    for (std::size_t i = 1; i < r.path.points.size(); ++i)
      cusps += r.path.points[i].gear != r.path.points[i - 1].gear ? 1 : 0;

    CHECK(cusps > 0);
    VehiclePath none = r.path;
    VehiclePath two = r.path;
    VehicleModel m = q.vehicle;
    m.shuttleSeconds = 0.0f;
    profile(none, m);
    m.shuttleSeconds = 2.0f;
    profile(two, m);
    CHECK(std::abs(two.duration() - none.duration() - 2.0f * cusps) < 1e-3f);
  }

  TEST("a cusp should stand it its shuttle time, braking and pulling away at "
       "its own derived rates")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{0, 2}, PI});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    int cusps = 0;

    for (std::size_t i = 1; i < r.path.points.size(); ++i)
      cusps += r.path.points[i].gear != r.path.points[i - 1].gear ? 1 : 0;

    CHECK(cusps > 0);
    const auto standing = [&](float accel, float brake, float* seconds)
    {
      Follower f;
      f.setVehicle({.accel = accel, .brake = brake, .shuttleSeconds = 0.5f});
      f.setPath(r.path);
      const float dt = 1.0f / 60.0f;
      float waited = 0.0f;
      float t = 0.0f;
      float fastest = 0.0f;
      float last = 0.0f;

      for (int k = 0; k < 60 * 120; ++k)
      {
        const Follower::State st = f.step(dt);
        t += dt;
        waited += st.waiting ? dt : 0.0f;
        const float v = std::abs(f.speed());
        fastest = std::max(fastest, (v - last) / dt);
        last = v;

        if (st.done)
          break;
      }

      *seconds = t;
      return std::pair{waited, fastest};
    };
    float slowT = 0.0f;
    float quickT = 0.0f;
    const auto [waitedSlow, accelSlow] = standing(0.3f, 0.6f, &slowT);
    const auto [waitedQuick, accelQuick] = standing(2.0f, 3.0f, &quickT);
    // Each cusp stands 0.5 s, plus the frame it lands in.
    CHECK(std::abs(waitedSlow - 0.5f * cusps) < (1.0f / 60.0f) * (cusps + 1));
    CHECK(accelSlow <= 0.3f + 1e-3f);
    CHECK(accelQuick > 0.3f + 1e-3f);
    CHECK(slowT > quickT);
  }

  TEST("a plan on the planning scheduler should hand back the same answer")
  {
    const PlanRequest q =
        request(fenceWithGap(3.0f), {{0, 6}, 0.3f}, {{40, -4}, -0.2f});
    const PlanResult now = planNow(q);
    PlanScheduler scheduler;
    const auto t =
        submitPlan(scheduler, 1, "test", PlanScheduler::Clock::now(), q);
    PlanResult r;
    int legs = 0;

    // However long the machine takes to plan it.
    for (;;)
    {
      const PlanScheduler::Collected c = scheduler.collect(t);

      for (const std::any& leg : c.legs)
        if (const PlanResult* p = std::any_cast<PlanResult>(&leg))
        {
          r = *p;
          ++legs;
        }

      if (c.state == PlanScheduler::State::Done)
        break;

      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    // The finished plan only, never a partial one.
    CHECK(legs == 1);
    CHECK(r.state == PlanState::Found);
    CHECK(std::abs(r.seconds - now.seconds) < 1e-4f);
    CHECK(r.path.points.size() == now.path.points.size());
  }

  TEST("a goal in a bay open only ahead of it should be backed into from its "
       "lined-up pose")
  {
    // A shed bay 4 m wide, 8 m deep, open to the east; the goal facing east
    // in it, backed in, the truck coming from the south facing north.
    const std::vector<Shape> bay = {box({-4.0f, 2.1f}, {4.1f, 0.1f}, 1, 3.0f),
                                    box({-4.0f, -2.1f}, {4.1f, 0.1f}, 2, 3.0f),
                                    box({-8.2f, 0.0f}, {0.1f, 2.2f}, 3, 3.0f)};
    const PlanRequest q =
        request(bay, {{14, -18}, 1.5708f}, {{-3.8f, 0.0f}, 0.0f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(!r.path.points.empty() && r.path.points.back().gear < 0);
    std::printf(
        "    (bay: %u nodes, %u shots)\n", r.stats.nodes, r.stats.shots);
  }

  TEST("a way into a bay should never go round a loop to line up, from any "
       "side")
  {
    // The bay above, open to the east, approached from all round it close
    // by, where the lined-up approach is shot: no way turns a full circle.
    const std::vector<Shape> bay = {box({-4.0f, 2.1f}, {4.1f, 0.1f}, 1, 3.0f),
                                    box({-4.0f, -2.1f}, {4.1f, 0.1f}, 2, 3.0f),
                                    box({-8.2f, 0.0f}, {0.1f, 2.2f}, 3, 3.0f)};
    int found = 0;
    float most = 0.0f;

    for (const Pose2 from : {Pose2{{12, 6}, 3.1416f},
                             Pose2{{12, -6}, 3.1416f},
                             Pose2{{10, 10}, -1.5708f},
                             Pose2{{16, 0}, 1.5708f},
                             Pose2{{8, -10}, 0.0f}})
    {
      const PlanRequest q = request(bay, from, {{-3.8f, 0.0f}, 0.0f});
      const PlanResult r = planNow(q);

      if (r.state != PlanState::Found)
        continue;

      ++found;
      float turned = 0.0f;

      for (std::size_t i = 1; i < r.path.points.size(); ++i)
        turned += std::abs(r.path.points[i].curvature) *
                  (r.path.points[i].s - r.path.points[i - 1].s);

      most = std::max(most, turned);
    }

    CHECK(found == 5);
    CHECK(most < 2.0f * 3.14159265f);
    std::printf("    (most turned %.0f deg)\n", most * 57.2958f);
  }

  TEST("a goal down a lane too narrow to turn round in, facing out, should be "
       "backed into the whole lane from its mouth, never further")
  {
    // A lane 4 m wide and 30 m long, open to the west and closed at x = 30;
    // the goal 3 m short of its end facing out, the truck coming from the
    // open ground to the south-west facing east.
    const std::vector<Shape> lane = {
        box({15.0f, 2.15f}, {15.0f, 0.15f}, 1, 3.0f),
        box({15.0f, -2.15f}, {15.0f, 0.15f}, 2, 3.0f),
        box({30.15f, 0.0f}, {0.15f, 2.3f}, 3, 3.0f)};
    const PlanRequest q =
        request(lane, {{-20.0f, -8.0f}, 0.0f}, {{27.0f, 0.0f}, PI});
    const PlanResult r = planNow(q);
    float backed = 0.0f;

    for (auto s = r.path.segments.rbegin();
         s != r.path.segments.rend() && s->gear < 0;
         ++s)
      backed += s->length;

    std::printf("    (%u nodes, %.1f m, backs the last %.1f m)\n",
                r.stats.nodes,
                r.path.length(),
                backed);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(backed >= 27.0f);
    CHECK(backed <= 27.0f + 2.0f * (q.vehicle.minRadius + 4.98f));
  }

  // Goals that face back, or are reached only by going round, for a towing
  // rig that goes forward only: a way forward exists in each.
  TEST("a towing rig whose goal faces back behind buildings should find its "
       "way round them, forward")
  {
    // A truck and trailer heading west, the goal 60 m west facing east;
    // buildings north of the goal's lane and a fence 9 m south of it leave
    // no room to turn round there.
    const std::vector<Shape> yard = {
        box({-12.0f, -1.0f}, {6.0f, 9.0f}, 1, 4.0f),
        box({5.0f, -19.0f}, {45.0f, 0.2f}, 2, 1.2f)};
    PlanRequest q =
        request(yard, {{45.0f, -10.5f}, 3.14159265f}, {{-16.0f, -14.3f}, 0.0f});
    q.vehicle.minRadius = 4.57f;
    q.vehicle.topSpeed = 6.0f;
    q.vehicle.mayReverse = false;
    q.vehicle.trailer = trailer();
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(clearAll(q, r.path));
    std::printf("    (round the buildings: %u nodes, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length());
  }

  // The route's narrow gaps are awkward to line up for from the start, with
  // open ground beside them: once a search round them holds the goal, it goes
  // straight there rather than to a gap's line-up at any cost.
  TEST("a towing rig by a yard's narrow gaps should go to its goal over the "
       "open ground beside them")
  {
    const std::vector<Shape> yard = {
        box({-12.0f, 5.0f}, {4.4f, 3.5f}, 1, 6.6f),
        box({-11.0f, -8.0f}, {2.0f, 2.5f}, 2, 5.8f),
        box({-1.9f, 1.4f}, {0.4f, 0.2f}, 3, 2.2f),
        box({-1.9f, -3.4f}, {0.4f, 0.2f}, 4, 2.2f),
        box({-10.2f, -10.9f}, {0.2f, 0.4f}, 5, 2.2f),
        box({-5.7f, -6.2f}, {0.3f, 0.3f}, 6, 0.5f),
        box({7.9f, 15.3f}, {1.0f, 1.6f}, 7, 1.2f),
        box({-6.0f, -13.0f}, {0.2f, 0.2f}, 8, 1.0f),
        box({-5.1f, -16.5f}, {0.1f, 0.1f}, 9, 1.3f),
        box({12.8f, 11.4f}, {1.1f, 0.8f}, 10, 1.8f)};
    PlanRequest q =
        request(yard, {{-27.0f, -10.5f}, 0.0f}, {{23.5f, 19.6f}, 1.5708f});
    q.vehicle.boxes.front().top = 3.56f;
    q.vehicle.minRadius = 4.19f;
    q.vehicle.trailer = trailer();
    q.goals.front().hitch = 0.0f;
    q.tunables.room = 1.0f;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(r.stats.nodes < 10000);
    std::printf("    (by the gaps: %u nodes, %.0f ms, %.1f m, %.1f s)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.seconds);
  }

  // It drives past the goal, loops round and runs in straight. Led to the goal
  // itself it would try every angle beside it first, and an area grown bit by
  // bit would grow the same nodes again each time.
  TEST("a towing rig whose goal faces back the way it came should line up for "
       "it from far enough out, in one search")
  {
    const std::vector<Shape> yard = {
        box({-12.0f, 5.0f}, {4.4f, 3.5f}, 1, 6.6f),
        box({-11.0f, -8.0f}, {2.0f, 2.5f}, 2, 5.8f),
        box({-1.9f, 1.4f}, {0.4f, 0.2f}, 3, 2.2f),
        box({-1.9f, -3.4f}, {0.4f, 0.2f}, 4, 2.2f),
        box({7.9f, 15.3f}, {1.0f, 1.6f}, 5, 1.2f),
        box({12.8f, 11.4f}, {1.1f, 0.8f}, 6, 1.8f)};
    PlanRequest q =
        request(yard, {{45.2f, 4.5f}, 0.0f}, {{-32.8f, -10.5f}, 0.0f});
    q.vehicle.minRadius = 4.19f;
    q.vehicle.trailer = trailer();
    q.goals.front().hitch = 0.0f;
    q.tunables.room = 1.0f;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(r.stats.areas <= 2);
    CHECK(r.stats.nodes < 40000);
    std::printf("    (facing back: %u nodes, %u areas, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.areas,
                r.stats.ms,
                r.path.length());
  }

  // Every way is checked as it's driven, in and out of lock rather than held
  // at full lock, the rig's outline, its corners, and the trailer's, swung as
  // a turn leaves it.
  TEST("a towing rig turning round in a yard too narrow for its turns should "
       "go round where there's room, forward")
  {
    // Heading west in a lane 10 m wide between a shed to the north and a thin
    // fence to the south, the goal 26 m east facing east: a U-turn there looks
    // as if it fits at full lock, not as it's driven.
    const std::vector<Shape> yard = {
        box({-30.0f, 10.0f}, {14.0f, 6.0f}, 1, 4.0f),
        box({-20.0f, -6.05f}, {34.0f, 0.05f}, 2, 1.2f)};
    PlanRequest q =
        request(yard, {{-26.8f, 0.0f}, 3.14159265f}, {{-0.8f, 0.0f}, 0.0f});
    q.vehicle.minRadius = 4.57f;
    q.vehicle.topSpeed = 6.0f;
    q.vehicle.mayReverse = false;
    q.vehicle.trailer = trailer();
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(clearAll(q, r.path));
    std::printf("    (turning round: %u nodes, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length());
  }

  TEST("a goal in a shed facing away from the start should be found")
  {
    // A shed open to the west, the goal nose in facing east; the start 50 m
    // south facing east, a wall between with one gap.
    const std::vector<Shape> shed = {
        box({10.0f, 31.5f}, {5.0f, 0.2f}, 1, 4.0f),
        box({10.0f, 25.0f}, {5.0f, 0.2f}, 2, 4.0f),
        box({15.2f, 28.25f}, {0.2f, 3.45f}, 3, 4.0f),
        box({-20.0f, 0.0f}, {20.0f, 0.3f}, 4, 2.0f),
        box({28.0f, 0.0f}, {20.0f, 0.3f}, 5, 2.0f)};
    PlanRequest q =
        request(shed, {{-14.0f, -21.0f}, 0.0f}, {{7.5f, 28.25f}, 0.0f});
    q.vehicle.minRadius = 5.28f;
    q.vehicle.boxes = {
        {.back = -1.5f, .front = 6.0f, .half = 1.6f, .top = 3.5f}};
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    std::printf("    (into the shed: %u nodes, %.0f ms, %.1f m, %d cusps)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.path.cusps());
  }

  TEST("the distance table should never be more than the Reeds-Shepp or "
       "Dubins length it lays, by more than its cells, nor than the cost of a "
       "way found with nothing in the way; be shared; and say nothing past "
       "its square")
  {
    const VehicleModel v = truck();
    const Tunables t;
    const Pose2 goal{{3.0f, -2.0f}, 0.7f};
    std::mt19937 rng(41);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);

    for (const bool reverse : {true, false})
    {
      const DistanceTable::Key key =
          DistanceTable::keyOf(v.minRadius, reverse, t.cell, t.headingBin);
      const std::shared_ptr<const DistanceTable> table =
          DistanceTable::shared(key, {});
      CHECK(table != nullptr);

      if (!table)
        continue;

      // Made once for every plan of a rig alike.
      CHECK(DistanceTable::shared(key, {}) == table);
      int over = 0;
      int unmirrored = 0;
      float most = 0.0f;
      const glm::vec2 along = sfs::math::directionOf(goal.heading);
      const glm::vec2 left{-along.y, along.x};

      for (int i = 0; i < 2000; ++i)
      {
        const Pose2 p{
            goal.position + 18.0f * glm::vec2(u(rng), u(rng)), u(rng) * PI};
        const float exact = reverse ? reedsSheppLength(p, goal, v.minRadius)
                                    : dubinsLength(p, goal, v.minRadius);
        const float read = table->at(p, goal);
        most = std::max(most, read - exact);
        over += read > exact + 0.5f * key.cell;

        // Mirrored across the goal's line, its heading too: the same length.
        const glm::vec2 d = p.position - goal.position;
        const Pose2 mirrored{goal.position + glm::dot(d, along) * along -
                                 glm::dot(d, left) * left,
                             2.0f * goal.heading - p.heading};
        unmirrored += std::abs(table->at(mirrored, goal) - read) > 0.02f;
      }

      std::printf("  %s table: at most %.3f m over, %d over by a half cell, "
                  "%d unlike their mirror\n",
                  reverse ? "Reeds-Shepp" : "Dubins",
                  most,
                  over,
                  unmirrored);
      // A cell reads the least of its own and its neighbours' lengths, close
      // to a lower bound for any pose in it, never far over one.
      CHECK(over <= 20);
      CHECK(unmirrored == 0);
      // Past its square it says nothing.
      CHECK(table->at({goal.position + glm::vec2(500.0f, 0.0f), 0.0f}, goal) ==
            0.0f);
    }

    // A way found on open ground costs at least what the table reads at its
    // start.
    const std::shared_ptr<const DistanceTable> both = DistanceTable::shared(
        DistanceTable::keyOf(v.minRadius, true, t.cell, t.headingBin), {});

    for (const Pose2 to : {Pose2{{20.0f, 6.0f}, 0.4f},
                           Pose2{{-6.0f, 3.0f}, 0.0f},
                           Pose2{{2.0f, 9.0f}, PI}})
    {
      const PlanRequest q = request({}, {{0.0f, 0.0f}, 0.0f}, to);
      const PlanResult r = planNow(q);
      CHECK(r.state == PlanState::Found);
      CHECK(!both || both->at(q.from, to) <= r.cost + 0.5f * t.cell);
    }
  }

  TEST("the obstacle heuristic should never be more than the cost of a way "
       "found from where it's read, see the walls a way goes round, and be "
       "infinite where no way reaches")
  {
    const Rect area{{-40.0f, -40.0f}, {100.0f, 60.0f}};
    const Pose2 goal{{0.0f, 22.0f}, PI};
    const Pose2 goals[] = {goal};
    int over = 0;

    for (const Pose2 from : {Pose2{{0.0f, 0.0f}, 0.0f},
                             Pose2{{30.0f, 0.0f}, PI},
                             Pose2{{50.0f, -5.0f}, 1.5708f},
                             Pose2{{40.0f, 25.0f}, 0.0f},
                             Pose2{{-20.0f, 20.0f}, -1.5708f}})
    {
      const PlanRequest q = request(pen(), from, goal);
      float h = 0.0f;

      {
        const RigCheck rig(q);
        ObstacleHeuristic heuristic;
        heuristic.reset(
            rig, area, q.tunables.heuristicCell, goals, from.position, false);
        h = heuristic.at(from.position);
      }

      const PlanResult r = planNow(q);
      std::printf("  from (%.0f, %.0f): heuristic %.1f, way %.1f m, cost "
                  "%.1f\n",
                  from.position.x,
                  from.position.y,
                  h,
                  r.path.length(),
                  r.cost);
      CHECK(r.state == PlanState::Found);
      over += h > r.cost + 1e-3f;

      // From inside the pen it goes round by the gate, not the 22 m across
      // its wall.
      if (from.position == glm::vec2(0.0f, 0.0f))
        CHECK(h > 60.0f);
    }

    CHECK(over == 0);

    // A goal sealed in a pocket: out of reach of every way, its walls named.
    const std::vector<Shape> pocket = {
        box({40.0f, 2.6f}, {4.6f, 0.1f}, 1, 2.0f),
        box({40.0f, -2.6f}, {4.6f, 0.1f}, 2, 2.0f),
        box({35.4f, 0.0f}, {0.1f, 2.6f}, 3, 2.0f),
        box({44.6f, 0.0f}, {0.1f, 2.6f}, 4, 2.0f)};
    const PlanRequest sealed =
        request(pocket, {{0, 0}, 0.0f}, {{39.0f, 0.0f}, 0.0f});
    const Pose2 inside[] = {sealed.goals[0].pose};
    const RigCheck rig(sealed);
    ObstacleHeuristic heuristic;
    heuristic.reset(rig,
                    Rect{{-20.0f, -20.0f}, {60.0f, 20.0f}},
                    sealed.tunables.heuristicCell,
                    inside,
                    sealed.from.position,
                    false);
    CHECK(!std::isfinite(heuristic.at(sealed.from.position)));
    std::vector<Hit> walls;
    heuristic.blockersInto(walls);
    CHECK(!walls.empty());
    CHECK(walls.size() <= ObstacleHeuristic::BLOCKER_MOST);

    for (const Hit& w : walls)
      CHECK(w.id >= 1u && w.id <= 4u);
  }

  TEST("the inflation should be 0 with room enough, rise towards contact, and "
       "be nothing with no room kept")
  {
    // A wall's face across x = 10; the truck facing it, its nose 3.87 m
    // ahead of its reference point.
    PlanRequest q = request({box({10.1f, 0.0f}, {0.1f, 10.0f}, 1, 2.0f)},
                            {{0.0f, 0.0f}, 0.0f},
                            {{-10.0f, 0.0f}, 0.0f});

    {
      const RigCheck rig(q);
      CHECK(rig.inflationAt({{0.0f, 0.0f}, 0.0f}, 0.0f) == 0.0f);
      float last = 0.0f;
      bool rising = true;

      for (int k = 0; k <= 120; ++k)
      {
        const float now = rig.inflationAt(
            {{0.05f * static_cast<float>(k), 0.0f}, 0.0f}, 0.0f);
        rising = rising && now >= last;
        last = now;
      }

      CHECK(rising);
      CHECK(last > 0.5f && last <= 1.0f);
    }

    q.tunables.room = 0.0f;
    const RigCheck none(q);
    CHECK(none.inflationAt({{6.0f, 0.0f}, 0.0f}, 0.0f) == 0.0f);
  }

  TEST("on open ground with nothing within the room of the way, keeping it "
       "should change nothing: the same way and time")
  {
    // The solid is near the trip, far off the way: the way and its time are
    // the same, bit for bit.
    PlanRequest q = request({box({20.0f, 40.0f}, {5.0f, 1.0f}, 1, 2.0f)},
                            {{0, 0}, 0.0f},
                            {{40, 12}, 0.6f});
    const PlanResult roomy = planNow(q);
    q.tunables.room = 0.0f;
    const PlanResult none = planNow(q);
    CHECK(roomy.state == PlanState::Found);
    CHECK(samePath(roomy, none));
  }

  TEST("a cost layer's cells should price the reference point's cell and bar "
       "every ground sample of the footprint over a barred cell, the "
       "trailer's included")
  {
    // A barred patch from x 10 to 14 across y -10 .. 10; the truck's body
    // reaches 3.87 m ahead of its reference point and 1.11 m behind.
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40.0f, 0.0f}, 0.0f});
    q.vehicle.trailer = Towed{
        .boxes = {{.back = -2.0f, .front = 3.0f, .half = 1.2f, .top = 3.0f}},
        .drawbar = 4.0f,
        .forwardLimit = 1.4f,
        .hitchBehind = 1.0f};
    q.cost = std::make_shared<PatchCells>(
        Rect{{10.0f, -10.0f}, {14.0f, 10.0f}}, 0.0f, 0.0f);

    {
      const RigCheck rig(q);
      // Its nose over the patch, then only its trailer, then clear of it.
      CHECK(!std::isfinite(rig.groundAt({{7.5f, 0.0f}, 0.0f}, std::nullopt)));
      CHECK(std::isfinite(rig.groundAt({{19.0f, 0.0f}, 0.0f}, std::nullopt)));
      CHECK(!std::isfinite(rig.groundAt({{19.0f, 0.0f}, 0.0f}, 0.0f)));
      CHECK(rig.groundAt({{25.0f, 0.0f}, 0.0f}, 0.0f) == 1.0f);
      // The dearer strip is paid where the reference point is.
      CHECK(rig.groundAt({{0.0f, 22.0f}, 0.0f}, 0.0f) == 1.5f);
    }

    CHECK(groundAt(q, {{0.0f, 22.0f}, 0.0f}, 0.0f) == 1.5f);

    // A plan round the patch goes round it, its trailer too.
    q.goals = {{.pose = {{30.0f, 0.0f}, 0.0f}}};
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    const RigCheck rig(q);

    for (const PathPoint& p : r.path.points)
      CHECK(std::isfinite(rig.groundAt(p.pose, p.hitch)));
  }

  TEST("cheap ground off a plan's way should leave the way it takes "
       "uncrossed and its cost as it was")
  {
    // A towing rig turning about, in a world wide enough to hold a strip of
    // cheaper ground 70 m off, which no way that could beat its way crosses.
    const std::vector<Shape> posts = {post({-90.0f, -90.0f}, 0.5f, 1, 2.0f),
                                      post({90.0f, 100.0f}, 0.5f, 2, 2.0f)};
    PlanRequest q = request(posts, {{0.0f, 0.0f}, 0.0f}, {{0.0f, 12.0f}, PI});
    q.vehicle.trailer = Towed{
        .boxes = {{.back = -2.0f, .front = 3.0f, .half = 1.2f, .top = 3.0f}},
        .drawbar = 4.0f,
        .forwardLimit = 1.4f,
        .hitchBehind = 1.0f};
    q.cost = std::make_shared<CheapStrip>(1.0f, 0.0f, 0.0f);
    const PlanResult plain = planNow(q);
    q.cost = std::make_shared<CheapStrip>(0.5f, 82.0f, 84.0f);
    const PlanResult worn = planNow(q);
    CHECK(plain.state == PlanState::Found);
    CHECK(worn.state == PlanState::Found);
    float highest = -INF;

    for (const PathPoint& p : worn.path.points)
      highest = std::max(highest, p.pose.position.y);

    std::printf("  plain %.2f, worn %.2f, worn's way at most y %.1f\n",
                plain.cost,
                worn.cost,
                highest);
    CHECK(highest < 82.0f - 10.0f);
    CHECK(std::abs(worn.cost - plain.cost) <= 0.02f * plain.cost);
  }

  TEST("a footprint starting over barred cells should get off them by the "
       "escape rule and no other way")
  {
    // Started with its nose in the patch: with an escape price it backs out
    // dearly; with none the ground boxes it in.
    PlanRequest q = request({}, {{8.0f, 0.0f}, 0.0f}, {{-10.0f, 0.0f}, 0.0f});
    q.cost = std::make_shared<PatchCells>(
        Rect{{10.0f, -10.0f}, {14.0f, 10.0f}}, 5.0f, 0.0f);

    {
      const RigCheck rig(q);
      CHECK(rig.groundAt(q.from, std::nullopt) == 6.0f);
      // Deeper in it, or past the escape reach, it's barred.
      CHECK(!std::isfinite(rig.groundAt({{11.0f, 0.0f}, 0.0f}, std::nullopt)));
      CHECK(!std::isfinite(rig.groundAt({{12.0f, 9.0f}, 0.0f}, std::nullopt)));
    }

    const PlanResult out = planNow(q);
    CHECK(out.state == PlanState::Found);

    q.cost = std::make_shared<PatchCells>(
        Rect{{10.0f, -10.0f}, {14.0f, 10.0f}}, 0.0f, 0.0f);
    q.nodeBudget = 2000;
    q.budgetCap = 2000;
    const PlanResult held = planNow(q);
    CHECK(held.state != PlanState::Found);
  }

  TEST("an overhanging box should reach over barred cells at its price, the "
       "rest of the footprint kept off them")
  {
    // A low hedge, x 10 to 11, that a part out front clears.
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40.0f, 0.0f}, 0.0f});
    q.vehicle.boxes.push_back(
        {.back = 3.87f, .front = 6.0f, .half = 1.5f, .top = 3.0f});
    q.cost = std::make_shared<PatchCells>(
        Rect{{10.0f, -10.0f}, {11.0f, 10.0f}}, 0.0f, 2.0f);
    const Pose2 over{{5.5f, 0.0f}, 0.0f};
    CHECK(!std::isfinite(RigCheck(q).groundAt(over, std::nullopt)));
    q.overhangs = 1u << 1;
    CHECK(RigCheck(q).groundAt(over, std::nullopt) == 3.0f);
    CHECK(!std::isfinite(
        RigCheck(q).groundAt({{7.0f, 0.0f}, 0.0f}, std::nullopt)));
  }

  TEST("a cost layer's cells should be filled a tile at a time as they're "
       "read, the same as read one by one, and bounded below for the "
       "heuristic")
  {
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40.0f, 0.0f}, 0.0f});
    auto cells = std::make_shared<PatchCells>(
        Rect{{10.0f, -10.0f}, {14.0f, 10.0f}}, 0.0f, 0.0f);
    q.cost = cells;
    const RigCheck rig(q);
    uint32_t seed = 11u;
    const auto next = [&seed]
    {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };
    int differ = 0;

    for (int k = 0; k < 2000; ++k)
    {
      const Pose2 p{
          {-20.0f + 60.0f * next(), -20.0f + 40.0f * next()}, TWO_PI * next()};
      // The reference point's own cell, read on its own.
      const glm::ivec2 c(glm::floor((p.position + 100.0f) / 0.5f));
      const float own = cells->at(c);
      const float priced = rig.groundAt(p, std::nullopt);

      if (std::isfinite(priced) && priced != own)
        ++differ;
    }

    CHECK(differ == 0);
    // Tiles of 32 by 32 cells: far fewer fills than reads.
    CHECK(cells->fills.load() < 200);

    std::vector<float> bounds;
    const glm::vec2 origin{-20.0f, -20.0f};
    rig.groundBounds(origin, 1.0f, 60, 40, bounds);
    int over = 0;

    for (int k = 0; k < 2000; ++k)
    {
      const Pose2 p{
          {-20.0f + 60.0f * next(), -20.0f + 40.0f * next()}, TWO_PI * next()};
      const glm::ivec2 at(glm::floor(p.position - origin));
      const float bound = bounds[static_cast<std::size_t>(at.y * 60 + at.x)];

      if (bound > rig.groundAt(p, std::nullopt))
        ++over;
    }

    CHECK(over == 0);
    // Wholly in the barred patch, the bound is infinite.
    CHECK(!std::isfinite(bounds[static_cast<std::size_t>(25 * 60 + 31)]));
  }

  TEST("a car facing a wall just through a narrow gateway should turn round "
       "and drive out through it, changing direction, touching nothing")
  {
    // A fence along y = 0 with a gateway 3 m wide and a wall 6 m beyond it:
    // the car stands in the gateway facing the wall, the strip too shallow
    // to turn round in driving forward, and its goal is back out through the
    // gateway, facing away, come to forward.
    VehicleModel car;
    car.boxes = {{.back = -1.0f, .front = 3.6f, .half = 0.95f, .top = 1.6f}};
    car.minRadius = 5.0f;
    car.wheelbase = 2.7f;
    car.steerRate = 1.4f;
    car.topSpeed = 6.0f;
    const std::vector<Shape> yard = {
        box({-16.5f, 0.0f}, {15.0f, 0.1f}, 1, 1.2f),
        box({16.5f, 0.0f}, {15.0f, 0.1f}, 2, 1.2f),
        box({0.0f, 6.15f}, {31.5f, 0.15f}, 3, 2.0f)};
    PlanRequest q =
        request(yard, {{0.0f, -1.0f}, 0.5f * PI}, {{0.0f, -15.0f}, -0.5f * PI});
    q.vehicle = car;
    q.goals[0].arriveGear = 1;
    CHECK(!touches(q, q.from, std::nullopt).has_value());
    const PlanResult r = planNow(q);
    std::printf("  out of the gateway: state %d, %d cusps, %u nodes, %.1f m\n",
                static_cast<int>(r.state),
                r.path.cusps(),
                r.stats.nodes,
                r.path.length());
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() >= 1);
    CHECK(lastGear(r.path.segments) == 1);
    CHECK(!touchesAlong(q, q.from, 0.0f, r.path.segments).has_value());
    CHECK(clearAll(q, r.path));
    CHECK(glm::length(r.path.end().position - glm::vec2(0.0f, -15.0f)) < 0.03f);
  }

  TEST("a gateway approached at 0, 30, 60 and 90 degrees to its wall's "
       "normal should be driven through, touching nothing, from each")
  {
    // A gap 60 cm wider than the truck, its goal 15 m past it; each start 15
    // m back from a point 12 m before the gap along its angle, so at 90
    // degrees the truck runs along the fence and turns through.
    const std::vector<Shape> fence = fenceWithGap(2.62f + 0.6f);
    int found = 0;

    for (const float degrees : {0.0f, 30.0f, 60.0f, 90.0f})
    {
      const float angle = degrees * PI / 180.0f;
      const glm::vec2 heading{std::cos(angle), std::sin(angle)};
      const Pose2 from{glm::vec2(8.0f, 0.0f) - 15.0f * heading, angle};
      const PlanRequest q = request(fence, from, {{35.0f, 0.0f}, 0.0f});
      const PlanResult r = planNow(q);
      std::printf("    at %.0f degrees: state %d, %u nodes\n",
                  degrees,
                  static_cast<int>(r.state),
                  r.stats.nodes);
      CHECK(r.state == PlanState::Found);

      if (r.state != PlanState::Found)
        continue;

      ++found;
      CHECK(!touchesAlong(q, q.from, 0.0f, r.path.segments).has_value());
      CHECK(clearAll(q, r.path));
    }

    CHECK(found == 4);
  }

  TEST("the stand-here check told to leave a solid out should let it off, "
       "and nothing else")
  {
    // Two posts under the truck where it stands: one it's to hitch on to,
    // left out, and another.
    const std::vector<Shape> posts = {
        box({43.0f, 0.0f}, {0.3f, 0.3f}, 4, 1.0f),
        box({40.0f, 1.0f}, {0.2f, 0.2f}, 5, 1.0f)};
    const Pose2 stand{{40.0f, 0.0f}, 0.0f};
    const uint64_t hitched[] = {4};
    const uint64_t other[] = {5};
    const PlanRequest one = request({posts[0]}, {{0, 0}, 0.0f}, stand);

    {
      const RigCheck rig(one);
      const std::optional<Hit> hit = rig.touches(stand, std::nullopt);
      CHECK(hit.has_value() && hit->id == 4u);
      CHECK(!rig.touches(stand, std::nullopt, hitched).has_value());
      CHECK(rig.touches(stand, std::nullopt, other).has_value());
    }

    CHECK(!touches(one, stand, std::nullopt, hitched).has_value());
    // With the other post there too, leaving the first out still finds it.
    const PlanRequest both = request(posts, {{0, 0}, 0.0f}, stand);
    const std::optional<Hit> beside =
        touches(both, stand, std::nullopt, hitched);
    CHECK(beside.has_value() && beside->id == 5u);
  }

  TEST("a trailer should fold till its body meets the vehicle, less for a "
       "shorter drawbar, and pass over what it's higher than")
  {
    VehicleModel v = truck();
    CHECK(touchingFold(v) == 0.0f);
    v.trailer = shapedTrailer(4.26f, 1.2f);
    const float close = touchingFold(v);
    v.trailer = shapedTrailer(4.26f, 2.2f);
    const float open = touchingFold(v);
    std::printf("    (folds %.1f deg with 1.2 m of drawbar bare, %.1f with "
                "2.2)\n",
                close * 180.0f / PI,
                open * 180.0f / PI);
    // The body's front face comes to the vehicle's rear corner at about 68.
    CHECK(std::abs(close - 1.185f) < 0.03f);
    CHECK(open > close + 0.1f);
    // Standing at the angle the two are apart, and a little past it they meet
    // or come nearer than the room kept.
    v.trailer = shapedTrailer(4.26f, 1.2f);
    const Footprint own = footprintOf(v.boxes.front(), {});
    const auto body = [&](float angle)
    {
      return footprintOf(
          v.trailer->boxes.front(), trailerPose(*v.trailer, {}, angle));
    };
    CHECK(!footprintsMeet(own, body(close)));
    CHECK(footprintsMeet(own, body(close + 0.12f)));
    // A deck over the vehicle never meets it.
    v.trailer->boxes = {{.back = -2.0f,
                         .bottom = 3.2f,
                         .front = 4.0f,
                         .half = 1.24f,
                         .top = 3.4f}};
    CHECK(std::abs(touchingFold(v) - 0.5f * PI) < 1e-4f);
  }

  TEST("a trailer should back at no more than full lock can bring back, with "
       "time for the wheel to get there")
  {
    VehicleModel v = truck();
    v.minRadius = 8.0f;
    v.trailer = Towed{.drawbar = 3.0f, .hitchBehind = 1.0f};
    // sin(angle) = (3 + cos(angle)) / 8 at about 29 degrees.
    const float slow = recoverableFold(v);
    CHECK(slow > 0.1f && slow < 0.51f);
    v.steerRate = 100.0f;
    const float quick = recoverableFold(v);
    CHECK(quick > slow);
    CHECK(std::abs(quick - 0.505f) < 0.02f);
    v.minRadius = 4.2f;
    v.trailer->drawbar = 4.26f;
    CHECK(recoverableFold(v) > 1.5f);
  }

  TEST("a turn held at the tightest a trailer's limit allows should bring it "
       "to the limit and never past it")
  {
    VehicleModel v = truck();
    v.trailer = shapedTrailer(4.26f, 1.2f);
    v.trailer->forwardLimit = 0.8f;
    const float k = 1.0f / heldRadius(v);
    float fold = 0.0f;

    for (int i = 0; i < 4000; ++i)
      fold = hitchStep(*v.trailer, fold, 0.02f, k);

    CHECK(std::abs(std::abs(fold) - 0.8f) < 5e-3f);
    v.trailer.reset();
    CHECK(heldRadius(v) == 0.0f);
  }

  TEST("a trailer should be backed into a shed with one door, rigs with short "
       "and long drawbars alike")
  {
    for (const auto& [name, towed] :
         {std::pair{"short drawbar", shapedTrailer(3.0f, 1.3f)},
          std::pair{"middling", shapedTrailer(4.26f, 1.2f)},
          std::pair{"long", shapedTrailer(6.0f, 1.6f)}})
    {
      // Facing out, its trailer's tail short of the back wall.
      const float nose = -(towed.drawbar + towed.hitchBehind + 2.5f);
      checkBacksIn(name,
                   towingRequest(oneDoorShed(),
                                 {{-30.0f, -20.0f}, 0.0f},
                                 {{nose, 0.0f}, PI},
                                 towed));
    }
  }

  TEST("a towing rig standing ahead of its goal in line should back straight "
       "in")
  {
    const PlanRequest q = towingRequest(oneDoorShed(),
                                        {{-25.0f, 0.1f}, PI},
                                        {{-8.1f, 0.0f}, PI},
                                        shapedTrailer(4.26f, 1.2f));
    checkBacksIn("standing ahead", q);
    CHECK(planNow(q).path.cusps() == 0);
  }

  TEST("a trailer asked to be backed onto a spot should be, though it could "
       "drive on")
  {
    PlanRequest q = towingRequest({},
                                  {{-30.0f, -20.0f}, 0.0f},
                                  {{0.0f, 0.0f}, 0.0f},
                                  shapedTrailer(4.26f, 1.2f));
    q.goals.front().arriveGear = -1;
    checkBacksIn("asked to", q);
    CHECK(lastRun(planNow(q).path.segments) >= RigCheck(q).length - 1e-2f);
  }

  TEST("a trailer should be backed round a corner into a bay off a lane, at "
       "45 and 90 degrees from both sides")
  {
    // A bay's one door opens on a lane 13 m wide with a wall along its far
    // side, too near for the rig to line up straight ahead of the bay. The
    // lane runs across the door, or at 45 degrees to it.
    for (const auto& [bar, towed] :
         {std::pair{"short drawbar", shapedTrailer(3.0f, 1.3f)},
          std::pair{"middling", shapedTrailer(4.26f, 1.2f)},
          std::pair{"long", shapedTrailer(6.0f, 1.6f)}})
      for (const float side : {1.0f, -1.0f})
        for (const float degrees : {90.0f, 45.0f})
        {
          const float turn = side * degrees * PI / 180.0f;
          const glm::vec2 lane = sfs::math::directionOf(PI - turn);
          // Across the lane, away from the bay.
          glm::vec2 across{-lane.y, lane.x};

          if (across.x > 0.0f)
            across = -across;

          std::vector<Shape> shapes = oneDoorShed();
          const glm::vec2 door{-14.0f, 0.0f};

          // Posts closer than the rig is wide stand for the wall.
          for (int i = -30; i <= 30; ++i)
            shapes.push_back(
                box(door + 13.0f * across + 2.0f * static_cast<float>(i) * lane,
                    {0.2f, 0.2f},
                    static_cast<uint64_t>(100 + i),
                    2.0f));

          const Pose2 from{door + 7.0f * across - 30.0f * lane, PI - turn};
          const float nose = -(towed.drawbar + towed.hitchBehind + 2.5f);
          checkBacksIn(
              (std::string(bar) + (degrees > 60.0f ? ", 90 deg" : ", 45 deg"))
                  .c_str(),
              towingRequest(shapes, from, {{nose, 0.0f}, PI}, towed));
        }
  }

  TEST("a trailer should be backed into a dead end round the end of a "
       "building")
  {
    // The building stands along one side of the dead end, the rig on its
    // other side.
    std::vector<Shape> shapes = oneDoorShed();
    shapes.push_back(box({-7.0f, -10.1f}, {7.0f, 7.4f}, 4, 6.0f));

    for (const float heading : {0.0f, PI})
      checkBacksIn("round a building",
                   towingRequest(shapes,
                                 {{-5.0f, -22.0f}, heading},
                                 {{-8.1f, 0.0f}, PI},
                                 shapedTrailer(4.26f, 1.2f)));
  }

  TEST("a goal a towing rig can drive onto should never be backed onto, nor "
       "any by a rig that may not back")
  {
    const Towed towed = shapedTrailer(4.26f, 1.2f);
    PlanRequest q = towingRequest(
        {}, {{-30.0f, -20.0f}, 0.0f}, {{0.0f, 0.0f}, 0.0f}, towed);
    PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(!backs(r.path.segments));

    q = towingRequest(
        oneDoorShed(), {{-30.0f, -20.0f}, 0.0f}, {{-8.1f, 0.0f}, PI}, towed);
    q.vehicle.mayReverse = false;
    r = planNow(q);
    CHECK(r.state != PlanState::Found);
    CHECK(!backs(r.path.segments));
  }

  TEST("a towing rig hemmed in ahead should back only as far as it needs and "
       "drive on, and one that may not back should have no way")
  {
    // Nose to the end of a lane 3.6 m wide, its trailer still in it, the goal
    // away behind.
    for (const float bar : {3.0f, 4.26f, 6.0f})
    {
      const std::vector<Shape> shapes{
          box({-6.0f, 1.9f}, {8.0f, 0.1f}, 1, 4.0f),
          box({-6.0f, -1.9f}, {8.0f, 0.1f}, 2, 4.0f),
          box({2.1f, 0.0f}, {0.1f, 2.0f}, 3, 4.0f)};
      PlanRequest q = towingRequest(shapes,
                                    {{-3.0f, 0.0f}, 0.0f},
                                    {{-60.0f, 20.0f}, PI},
                                    shapedTrailer(bar, 1.2f));
      const PlanResult r = planNow(q);
      float backed = 0.0f;
      bool ahead = false;
      bool backsAgain = false;

      for (const Segment& s : r.path.segments)
      {
        backed += s.gear < 0 ? s.length : 0.0f;
        backsAgain |= s.gear < 0 && ahead;
        ahead |= s.gear > 0;
      }

      std::printf("    (%.1f m drawbar: state %d, %u nodes, %.0f ms, backs "
                  "%.1f m of %.1f, %d cusps)\n",
                  bar,
                  static_cast<int>(r.state),
                  r.stats.nodes,
                  r.stats.ms,
                  backed,
                  r.path.length(),
                  r.path.cusps());
      CHECK(r.state == PlanState::Found);
      CHECK(ahead && !backsAgain);
      CHECK(r.path.cusps() == 1);
      // Out of the lane, and not on across the open ground behind it.
      CHECK(backed > 5.0f && backed < 35.0f);

      if (r.state == PlanState::Found)
        CHECK(!touchesAlong(q, q.from, q.hitch, r.path.segments));

      q.vehicle.mayReverse = false;
      CHECK(planNow(q).state != PlanState::Found);
    }
  }

  TEST("a vehicle with no trailer hemmed in ahead should back out and drive "
       "on")
  {
    // Nose to the end of a lane 3.6 m wide, the goal away behind.
    const std::vector<Shape> shapes{box({-6.0f, 1.9f}, {8.0f, 0.1f}, 1, 4.0f),
                                    box({-6.0f, -1.9f}, {8.0f, 0.1f}, 2, 4.0f),
                                    box({2.1f, 0.0f}, {0.1f, 2.0f}, 3, 4.0f)};
    PlanRequest q = towingRequest(shapes,
                                  {{-3.0f, 0.0f}, 0.0f},
                                  {{-60.0f, 20.0f}, PI},
                                  shapedTrailer(3.0f, 1.2f));
    q.vehicle.trailer.reset();
    const PlanResult r = planNow(q);
    std::printf("    (state %d, %u nodes, %.0f ms, backs %.1f m of %.1f, %d "
                "cusps)\n",
                static_cast<int>(r.state),
                r.stats.nodes,
                r.stats.ms,
                backingOf(r.path.segments),
                r.path.length(),
                r.path.cusps());
    CHECK(r.state == PlanState::Found);
    // Out of the lane and round, not backing all the way there.
    CHECK(backs(r.path.segments));
    CHECK(backingOf(r.path.segments) < 35.0f);

    if (r.state == PlanState::Found)
    {
      CHECK(r.path.segments.back().gear > 0);
      CHECK(!touchesAlong(q, q.from, q.hitch, r.path.segments));
    }

    q.vehicle.mayReverse = false;
    CHECK(planNow(q).state != PlanState::Found);
  }

  return testing::report("plannerTests");
}
