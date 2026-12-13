#include "../../../testHarness.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/follower.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace
{

// Ordinary ground that counts the rasters asked of it, as the 2D heuristic
// asks them.
class CountedCost : public CostLayer
{
public:
  float factor(Pose2, int) const override { return 1.0f; }

  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override
  {
    ++rasters;
    CostLayer::raster(origin, cell, width, height, mode, out);
  }

  // How many rasters it has been asked for.
  mutable std::atomic<int> rasters{0};
};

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

// A fence across x = 20 with a gap `gap` wide round y = 0.
std::vector<SolidOutline> fenceWithGap(float gap)
{
  std::vector<SolidOutline> s;
  uint64_t id = 1;

  for (float sign : {-1.0f, 1.0f})
    s.push_back({.centre = {20.0f, sign * (0.5f * gap + 15.0f)},
                 .half = {0.1f, 15.0f},
                 .id = id++,
                 .top = 1.2f});

  return s;
}

// A plan for the truck among some solids, from one pose to another.
PlanRequest request(std::vector<SolidOutline> solids, Pose2 from, Pose2 to)
{
  PlanRequest q;
  q.vehicle = truck();
  q.space = std::make_shared<BoxSpace>(std::move(solids));
  q.from = from;
  q.goals = {{.pose = to}};
  return q;
}

// A pen 70 m by 20 m with its only gate at its far end, and a trip from
// inside its near end to just outside its near wall, 22 m as the crow flies
// and about 105 m by the gate, with the coarse graph of the ground round it.
PlanRequest penTrip()
{
  const std::vector<SolidOutline> pen = {
      {.centre = {25.0f, -10.0f}, .half = {35.0f, 0.15f}, .id = 1, .top = 2.0f},
      {.centre = {-10.0f, 0.0f}, .half = {0.15f, 10.0f}, .id = 2, .top = 2.0f},
      {.centre = {60.0f, 0.0f}, .half = {0.15f, 10.0f}, .id = 3, .top = 2.0f},
      {.centre = {17.5f, 10.0f}, .half = {27.5f, 0.15f}, .id = 4, .top = 2.0f},
      {.centre = {57.5f, 10.0f}, .half = {2.5f, 0.15f}, .id = 5, .top = 2.0f}};
  PlanRequest q = request(pen, {{0.0f, 0.0f}, 0.0f}, {{0.0f, 22.0f}, 3.1416f});
  q.graph =
      CoarseGraph::build(*q.space, Rect{{-40.0f, -40.0f}, {100.0f, 60.0f}});
  return q;
}

// Every point of the planned path clear by the exact boxes.
bool clearAll(const PlanRequest& q, const VehiclePath& p)
{
  auto probe = q.space->prepare(q.vehicle.boxes, 0.0f, 0.0f);

  for (const PathPoint& pt : p.points)
    if (!q.space->fits(probe.get(), pt.pose))
      return false;

  return true;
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

// The least distance from the vehicle's boxes to `solids` in their height
// band over a path's points every 20 cm, each box's outline looked at every
// 2 cm, exactly.
float leastGap(const VehicleModel& v,
               const BoxSpace& solids,
               const VehiclePath& p)
{
  float least = std::numeric_limits<float>::infinity();
  const HeightBand band = bandOf(v.boxes);
  const auto gapAt = [&](glm::vec2 at)
  {
    float gap = std::numeric_limits<float>::infinity();

    for (const SolidOutline& s : solids.solids())
      if (band.meets(s))
        gap = std::min(gap, distanceTo(s, sfs::math::directionOf(s.yaw), at));

    return gap;
  };

  for (std::size_t i = 0; i < p.points.size(); i += 4)
  {
    const Pose2 at = p.points[i].pose;
    const glm::vec2 f = sfs::math::directionOf(at.heading);
    const glm::vec2 l{-f.y, f.x};

    for (const Box3& b : v.boxes)
    {
      const glm::vec2 corners[] = {{b.back, b.shift - b.half},
                                   {b.front, b.shift - b.half},
                                   {b.front, b.shift + b.half},
                                   {b.back, b.shift + b.half}};

      for (int e = 0; e < 4; ++e)
      {
        const glm::vec2 a = corners[e];
        const glm::vec2 c = corners[(e + 1) % 4];
        const int n = static_cast<int>(std::ceil(glm::length(c - a) / 0.02f));

        for (int k = 0; k <= n; ++k)
        {
          const glm::vec2 o = a + (c - a) * (static_cast<float>(k) / n);
          least = std::min(least, gapAt(at.position + f * o.x + l * o.y));
        }
      }
    }
  }

  return least;
}

// The heading where the path's reference point first crosses x = `x`.
float headingAcross(const VehiclePath& p, float x)
{
  for (std::size_t i = 1; i < p.points.size(); ++i)
    if ((p.points[i - 1].pose.position.x - x) *
            (p.points[i].pose.position.x - x) <=
        0.0f)
      return p.points[i].pose.heading;

  return std::numeric_limits<float>::quiet_NaN();
}

// A fence across x = 20, 0.2 m thick, with an opening `width` wide round
// y = 0: its two halves.
std::vector<SolidOutline> fenceHalves(float width)
{
  return {{.centre = {20.0f, 0.5f * width + 20.0f},
           .half = {0.1f, 20.0f},
           .id = 1,
           .top = 1.2f},
          {.centre = {20.0f, -0.5f * width - 20.0f},
           .half = {0.1f, 20.0f},
           .id = 2,
           .top = 1.2f}};
}

// Requests of every kind the planner prices: over engine colliders through
// the broad phase's grid, a mounted tool's turn over a cost layer, and a
// trailer through a gate.
std::vector<PlanRequest> identityCases()
{
  std::vector<PlanRequest> out;
  std::vector<sfs::CollisionWorld3D::Body> bodies;
  uint64_t id = 1;
  const auto box = [&](glm::vec3 at, glm::vec3 size, float yaw)
  {
    sfs::CollisionWorld3D::Body b;
    b.id = id++;
    b.position = at;
    b.rotation = sfs::yawRotation(yaw);
    b.shapes.push_back({sfs::CollisionShape3D::Kind::Box, size, {}});
    bodies.push_back(b);
  };

  for (float y = -40.0f; y <= 40.0f; y += 2.0f)
    if (std::abs(y) > 3.0f)
      box({20.0f, y, 0.6f}, {0.2f, 2.0f, 1.2f}, 0.0f);

  for (int k = 0; k < 40; ++k)
    box({35.0f + 7.0f * static_cast<float>(k % 5),
         -14.0f + 7.0f * static_cast<float>(k / 5),
         1.0f},
        {0.8f, 0.8f, 2.0f},
        0.3f * static_cast<float>(k));

  box({-8.0f, -10.0f, 2.0f}, {12.0f, 0.3f, 4.0f}, 0.0f);
  auto world = std::make_shared<const sfs::CollisionWorld3D>(bodies);
  CollisionSpace::Options options;
  options.ground = [](glm::vec2 p)
  { return 0.03f * p.x + 0.4f * std::sin(0.1f * p.y); };
  const auto yard = std::make_shared<CollisionSpace>(
      std::vector<std::shared_ptr<const sfs::CollisionWorld3D>>{world},
      options);

  for (const auto& [from, to] : std::vector<std::pair<Pose2, Pose2>>{
           {{{0.0f, 0.0f}, 0.0f}, {{29.0f, 3.0f}, 0.0f}},
           {{{0.0f, 0.0f}, 3.14159f}, {{30.0f, 6.0f}, 1.5708f}},
           {{{-14.0f, -13.0f}, 0.0f}, {{10.0f, -5.0f}, 3.14159f}}})
  {
    PlanRequest q;
    q.vehicle = truck();
    q.space = yard;
    q.from = from;
    q.goals = {{.pose = to}};
    out.push_back(q);
  }

  {
    PlanRequest q;
    q.vehicle = truck();
    q.vehicle.boxes.push_back({.back = -4.5f,
                               .bottom = 0.2f,
                               .front = -1.0f,
                               .half = 1.9f,
                               .top = 1.5f});
    q.vehicle.minRadius = 6.0f;
    std::vector<SolidOutline> fence{{.centre = {45.0f, -1.0f},
                                     .half = {46.0f, 0.15f},
                                     .id = 1,
                                     .top = 1.4f},
                                    {.centre = {91.0f, 30.0f},
                                     .half = {0.15f, 31.0f},
                                     .id = 2,
                                     .top = 1.4f}};
    q.space = std::make_shared<BoxSpace>(fence);
    q.cost = std::make_shared<IdentityNoGo>(Rect{{8.0f, 9.5f}, {82.0f, 60.0f}});
    q.from = {{82.0f, 2.5f}, 0.0f};
    q.goals = {{.pose = {{82.0f, 7.5f}, PI}}};
    out.push_back(q);
  }

  {
    PlanRequest q;
    q.vehicle = truck();
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.2f,
             .bottom = 0.3f,
             .front = 3.4f,
             .half = 1.24f,
             .top = 2.1f};
    q.vehicle.trailer = t;
    q.vehicle.minRadius = 6.5f;
    std::vector<SolidOutline> s{
        {.centre = {-19.25f, 0.0f},
         .half = {20.75f, 0.15f},
         .id = 1,
         .top = 1.4f},
        {.centre = {34.25f, 0.0f},
         .half = {25.75f, 0.15f},
         .id = 2,
         .top = 1.4f},
        {.centre = {20.0f, 20.0f}, .half = {8.0f, 5.0f}, .id = 3, .top = 5.0f}};
    q.space = std::make_shared<BoxSpace>(s);
    q.from = {{-20.0f, -15.0f}, 0.0f};
    q.goals = {{.pose = {{10.0f, 18.0f}, 1.5708f}}};
    out.push_back(q);
  }

  return out;
}

// A plan's every output, bit for bit: FNV-1a over its state, stats and path.
uint64_t fingerprint(const PlanResult& r)
{
  uint64_t h = 1469598103934665603ull;
  const auto add = [&](const void* p, std::size_t n)
  {
    for (std::size_t i = 0; i < n; ++i)
    {
      h ^= static_cast<const unsigned char*>(p)[i];
      h *= 1099511628211ull;
    }
  };
  const auto value = [&](const auto& v) { add(&v, sizeof(v)); };
  value(r.state);
  value(r.seconds);
  value(r.stats.nodes);
  value(r.stats.shots);
  value(r.stats.checks);
  value(r.stats.broadChecks);
  value(r.stats.costCalls);
  value(r.stats.ways);
  value(r.stats.bestSeconds);

  for (const Segment& s : r.path.segments)
  {
    value(s.gear);
    value(s.length);
    value(s.k0);
    value(s.k1);
  }

  for (const PathPoint& p : r.path.points)
  {
    value(p.s);
    value(p.pose.position.x);
    value(p.pose.position.y);
    value(p.pose.heading);
    value(p.curvature);
    value(p.gear);
    value(p.hitch);
    value(p.speed);
    value(p.time);
  }

  return h;
}

// Whether a goal-side search from `stand` back to the start of `q`, as the
// planner runs it, proves the stand hemmed in: it grows every pose it can
// reach within the first budget, more than the stand, never leaving its area.
// It shoots first at `shots`, as the planner's shoots at its ring and the
// poses the search from the start reached near the goal.
bool goalSideProves(const PlanRequest& q, Pose2 stand, std::vector<Pose2> shots)
{
  PlanRequest back = q;
  back.from = stand;
  back.hitch = 0.0f;
  back.startSpeed = 0.0f;
  back.goals = {Goal{.pose = q.from}};
  const Motions backRig(back);
  const std::unique_ptr<ISearch> search =
      searches().make("hybridAStar",
                      SearchContext{.area = searchArea(q, {}, q.margin),
                                    .motions = backRig,
                                    .rootShots = std::move(shots)});

  if (!search)
    return false;

  const ISearch::Status st = search->run(q.nodeBudget);
  return st == ISearch::Status::Exhausted && !search->leftArea() &&
         search->grown() > 1;
}

// Posts walling in a stand entered from `mouth` by the first word there the
// rig drives forward all the way, then a straight on 1.6 m into its pocket:
// each a few centimetres off the rig all along the way in, and across its far
// end. `in` is set to the word, empty when there's none.
std::vector<SolidOutline> pocketPosts(const PlanRequest& q,
                                      Pose2 mouth,
                                      Pose2 stand,
                                      std::vector<Segment>& in)
{
  const Motions rig(q);
  in.clear();

  for (const std::vector<Segment>& word : rig.words(mouth, stand, false))
  {
    if (std::all_of(word.begin(),
                    word.end(),
                    [](const Segment& sg) { return sg.gear > 0; }))
    {
      in = word;
      break;
    }
  }

  std::vector<Segment> pocket = in;
  pocket.push_back({1, 1.6f, 0.0f, 0.0f});
  std::vector<Pose2> along{mouth};

  for (const Segment& sg : pocket)
  {
    const int n = std::max(1, static_cast<int>(std::ceil(sg.length / 0.1f)));
    const float ds = sg.length / static_cast<float>(n);

    for (int i = 0; i < n; ++i)
    {
      const float k0 =
          sg.k0 + (sg.k1 - sg.k0) * ds * static_cast<float>(i) / sg.length;
      along.push_back(
          advance(along.back(),
                  {sg.gear, ds, k0, k0 + (sg.k1 - sg.k0) * ds / sg.length},
                  ds));
    }
  }

  const Box3& body = q.vehicle.boxes[0];
  const float clear = 0.06f;
  const float post = 0.08f;
  const auto gapTo = [&](glm::vec2 p, Pose2 at)
  {
    const glm::vec2 f = sfs::math::directionOf(at.heading);
    const glm::vec2 d = p - at.position;
    const float x = glm::dot(d, f);
    const float y = glm::dot(d, glm::vec2(-f.y, f.x));
    return glm::length(
        glm::vec2(std::max({body.back - x, x - body.front, 0.0f}),
                  std::max(std::abs(y - body.shift) - body.half, 0.0f)));
  };
  std::vector<SolidOutline> walls;
  const auto wall = [&](glm::vec2 p)
  {
    for (const Pose2& at : along)
    {
      if (gapTo(p, at) < clear + post - 1e-3f)
        return;
    }

    for (const SolidOutline& w : walls)
    {
      if (glm::length(w.centre - p) < 0.12f)
        return;
    }

    walls.push_back({.centre = p,
                     .circle = true,
                     .half = {post, post},
                     .id = walls.size() + 1,
                     .top = 2.0f});
  };

  for (const Pose2& at : along)
  {
    const glm::vec2 f = sfs::math::directionOf(at.heading);
    const glm::vec2 l{-f.y, f.x};

    for (float x = body.back; x <= body.front + 1e-3f; x += 0.1f)
    {
      for (const float side : {-1.0f, 1.0f})
        wall(at.position + f * x +
             l * (body.shift + side * (body.half + clear + post)));
    }
  }

  const Pose2 end = along.back();
  const glm::vec2 ahead = sfs::math::directionOf(end.heading);

  for (float y = -body.half - clear - post; y <= body.half + clear + post;
       y += 0.1f)
    wall(end.position + ahead * (body.front + clear + post) +
         glm::vec2(-ahead.y, ahead.x) * y);

  return walls;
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
  (void)timed;
  TEST("open ground should be a continuous-curvature path, no cusps")
  {
    const PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 12}, 0.6f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(glm::length(r.path.end().position - glm::vec2(40, 12)) < 0.03f);
  }

  TEST("open ground should build the heuristic at most once; a searched "
       "way builds it once")
  {
    auto cost = std::make_shared<CountedCost>();
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 12}, 0.6f});
    q.cost = cost;
    const PlanResult plain = planNow(q);
    CHECK(plain.state == PlanState::Found);
    CHECK(cost->rasters.load() <= 1);
    const int before = cost->rasters.load();
    PlanRequest g =
        request(fenceWithGap(2.62f + 0.6f), {{0, 6}, 0.0f}, {{40, -4}, 0.0f});
    g.cost = cost;
    const PlanResult searched = planNow(g);
    CHECK(searched.state == PlanState::Found);
    CHECK(!searched.stats.plain);
    CHECK(cost->rasters.load() == before + 1);
  }

  TEST("a gate 15 cm wider than the truck should be threaded")
  {
    const PlanRequest q =
        request(fenceWithGap(2.62f + 0.15f), {{0, 6}, 0.0f}, {{40, -4}, 0.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(!r.stats.exactMiss);
  }

  TEST("a gate narrower than the truck should be proven blocked")
  {
    // A pen 16 x 16 round the start, its one gap 2.5 m, narrower than the
    // truck's 2.66.
    std::vector<SolidOutline> s = {
        {.centre = {0, 8}, .half = {8, 0.1f}, .id = 1, .top = 1.2f},
        {.centre = {0, -8}, .half = {8, 0.1f}, .id = 2, .top = 1.2f},
        {.centre = {-8, 0}, .half = {0.1f, 8}, .id = 3, .top = 1.2f},
        {.centre = {8, 1.25f + 3.375f},
         .half = {0.1f, 3.375f},
         .id = 4,
         .top = 1.2f},
        {.centre = {8, -1.25f - 3.375f},
         .half = {0.1f, 3.375f},
         .id = 5,
         .top = 1.2f}};
    const PlanRequest q = request(s, {{0, 0}, 0.0f}, {{30, 0}, 0.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    std::printf("blocked: %u nodes %.0f ms\n", r.stats.nodes, r.stats.ms);
    CHECK(r.state == PlanState::Blocked);
    CHECK(!r.blockers.empty());
  }

  TEST("a goal something stands on should be proven blocked at once")
  {
    // A parked truck's corner over the goal, open ground everywhere else: no
    // search over everything reachable, what's on the goal as the blocker.
    const std::vector<SolidOutline> truck = {
        {.centre = {41.0f, 2.5f}, .half = {3.8f, 1.4f}, .id = 7, .top = 4.0f}};
    const PlanRequest q = request(truck, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.stats.nodes == 0u);
    CHECK(r.blockers.size() == 1u);
    CHECK(!r.blockers.empty() && r.blockers.front().id == 7u);
    // Moved off it, the same goal's found.
    const PlanRequest clear = request(
        {{.centre = {41.0f, 4.0f}, .half = {3.8f, 1.4f}, .id = 7, .top = 4.0f}},
        {{0, 0}, 0.0f},
        {{40, 0}, 0.0f});
    CHECK(planNow(clear).state == PlanState::Found);
    // Starting touching it, within getting out of it, it isn't refused.
    const PlanRequest escape =
        request(truck, {{40, 0.3f}, 0.0f}, {{40, 0}, 0.0f});
    const PlanResult e = planNow(escape);
    CHECK(e.why.find("where it's to stop") == std::string::npos);
  }

  TEST("a route dump should plan again as it was planned: its request and "
       "world made again from it")
  {
    // A BoxSpace world, a trailer and a goal's hitch are replayed exactly.
    const std::vector<SolidOutline> posts = {{.centre = {12.0f, 4.0f},
                                              .half = {0.4f, 0.4f},
                                              .id = 3,
                                              .top = 1.5f,
                                              .yaw = 0.3f},
                                             {.centre = {20.0f, -3.0f},
                                              .circle = true,
                                              .half = {0.5f, 0.5f},
                                              .id = 4,
                                              .top = 1.0f}};
    PlanRequest q = request(posts, {{0, 0}, 0.0f}, {{34, 2}, 0.2f});
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.2f,
             .bottom = 0.3f,
             .front = 3.4f,
             .half = 1.24f,
             .top = 2.1f};
    q.vehicle.trailer = t;
    q.vehicle.minRadius = 6.5f;
    q.goals[0].hitch = 0.0f;
    q.startSpeed = 1.5f;
    const PlanResult r = planNow(q);
    const nlohmann::json dump = routeJson(q, &r);
    const std::optional<PlanRequest> again = routeRequest(dump);
    CHECK(again.has_value());

    if (again)
    {
      CHECK(routeJson(*again)["request"] == dump["request"]);
      CHECK(routeJson(*again)["world"] == dump["world"]);
      const PlanResult replayed = planNow(*again);
      CHECK(r.state == PlanState::Found);
      CHECK(replayed.state == r.state);
      CHECK(replayed.seconds == r.seconds);
      CHECK(replayed.stats.nodes == r.stats.nodes);
    }

    // A cost layer is captured at the heuristic's cells and replayed from
    // them, its raster and floor too: the replay plans the same.
    PlanRequest costly = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    costly.cost =
        std::make_shared<IdentityNoGo>(Rect{{15.0f, -4.0f}, {25.0f, 4.0f}});
    const PlanResult costlyFirst = planNow(costly);
    const nlohmann::json costlyDump = routeJson(costly);
    const std::optional<PlanRequest> costlyAgain = routeRequest(costlyDump);
    CHECK(costlyAgain.has_value());

    if (costlyAgain)
    {
      CHECK(routeJson(*costlyAgain)["world"] == costlyDump["world"]);
      const PlanResult round = planNow(*costlyAgain);
      CHECK(round.state == PlanState::Found);
      CHECK(round.seconds == costlyFirst.seconds);
      CHECK(round.stats.nodes == costlyFirst.stats.nodes);
      CHECK(!touches(costly,
                     round.path.points[round.path.points.size() / 2].pose,
                     std::nullopt)
                 .has_value());
    }

    // A dump that can't be read, or one with a goal region, which isn't
    // captured, is refused, never thrown out of.
    nlohmann::json broken = dump;
    broken["request"].erase("vehicle");
    CHECK(!routeRequest(broken).has_value());
    CHECK(!routeRequest(nlohmann::json::array({1, 2})).has_value());
    nlohmann::json wrongType = dump;
    wrongType["request"]["mode"] = "travel";
    CHECK(!routeRequest(wrongType).has_value());
    PlanRequest region = q;
    region.goalTest = [](Pose2) { return false; };
    CHECK(!routeRequest(routeJson(region)).has_value());

    // Every dump in SFS_ROUTE_REPLAY planned again: what it found then and
    // now, for a dump a game captured with SFS_ROUTE_DUMP.
    if (const char* folder = std::getenv("SFS_ROUTE_REPLAY"))
      for (const auto& file : std::filesystem::directory_iterator(folder))
      {
        if (file.path().extension() != ".json")
          continue;

        std::ifstream in(file.path());
        const nlohmann::json d = nlohmann::json::parse(in, nullptr, false);

        if (d.is_discarded() || !d.contains("request"))
          continue;

        const std::optional<PlanRequest> replay = routeRequest(d);

        if (!replay)
        {
          std::printf(
              "  %s: refused\n", file.path().filename().string().c_str());
          continue;
        }

        const PlanResult now = planNow(*replay);
        const nlohmann::json then = d.value("result", nlohmann::json::object());
        std::printf("  %s: then state %d %.2f s %d nodes; now state %d %.2f s "
                    "%u nodes %s\n",
                    file.path().filename().string().c_str(),
                    then.value("state", -1),
                    then.value("seconds", 0.0f),
                    then.value("nodes", 0),
                    static_cast<int>(now.state),
                    now.seconds,
                    now.stats.nodes,
                    now.why.c_str());
      }
  }

  TEST("a goal on ground the cost layer bars should be proven blocked at "
       "once")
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

  TEST("the goal-side proof should prove a pocket from the rasters the search "
       "made, and a goal no motion leaves should be no proof")
  {
    // A closed pen 9 m by 5 m round the goal, the start outside: proven from
    // the goal's side over the area the search from the start covered, its
    // ground rastered once.
    const std::vector<SolidOutline> pen = {
        {.centre = {40.0f, 2.6f}, .half = {4.6f, 0.1f}, .id = 1, .top = 2.0f},
        {.centre = {40.0f, -2.6f}, .half = {4.6f, 0.1f}, .id = 2, .top = 2.0f},
        {.centre = {35.4f, 0.0f}, .half = {0.1f, 2.6f}, .id = 3, .top = 2.0f},
        {.centre = {44.6f, 0.0f}, .half = {0.1f, 2.6f}, .id = 4, .top = 2.0f}};
    auto cost = std::make_shared<CountedCost>();
    PlanRequest q = request(pen, {{0, 0}, 0.0f}, {{39.0f, 0.0f}, 0.0f});
    q.cost = cost;
    q.nodeBudget = 3000;
    const PlanResult r = planNow(q);
    std::printf("  pocket: %u nodes, %d rasters, %s\n",
                r.stats.nodes,
                cost->rasters.load(),
                r.why.c_str());
    CHECK(r.state == PlanState::Blocked);
    CHECK(r.why.find("the goal can be reached from") != std::string::npos);
    CHECK(cost->rasters.load() == 1);
    // Boxed in so close no motion of the search gets out, a stand only a
    // gentler curve or a shorter straight than its motions could come into,
    // standing clear: never proven from its side.
    const std::vector<SolidOutline> tight = {
        {.centre = {40.0f, 1.45f}, .half = {4.0f, 0.1f}, .id = 1, .top = 2.0f},
        {.centre = {40.0f, -1.45f}, .half = {4.0f, 0.1f}, .id = 2, .top = 2.0f},
        {.centre = {37.5f, 0.0f}, .half = {0.1f, 1.6f}, .id = 3, .top = 2.0f},
        {.centre = {44.15f, 0.0f}, .half = {0.1f, 1.6f}, .id = 4, .top = 2.0f}};
    PlanRequest t = request(tight, {{0, 0}, 0.0f}, {{39.0f, 0.0f}, 0.0f});
    t.nodeBudget = 1000;
    t.budgetCap = 2000;
    CHECK(!touches(t, t.goals[0].pose, std::nullopt).has_value());
    const PlanResult boxed = planNow(t);
    CHECK(boxed.state != PlanState::Found);
    CHECK(boxed.why.find("the goal can be reached from") == std::string::npos);

    // A stand with one short motion out, a straight on into its pocket,
    // entered only by a curve none of the search's motions follows: walled
    // in by posts a few centimetres off the rig all along the way in, from
    // where it lines up two tightest turns off, a pose on the goal-side
    // search's ring. A search from the stand that grows the straight and
    // nothing more proves nothing, as the search from the start comes in by
    // the curve with a shot.
    const Pose2 stand{{40.0f, 0.0f}, 0.0f};
    PlanRequest c = request({}, {{0.0f, -25.0f}, 0.0f}, stand);
    const float radius = Motions(c).minRadius;
    const Pose2 mouth{
        stand.position - glm::vec2(2.0f * radius, 0.0f), 0.25f * PI};
    std::vector<Segment> in;
    const std::vector<SolidOutline> walls = pocketPosts(c, mouth, stand, in);
    CHECK(!in.empty());
    c.space = std::make_shared<BoxSpace>(walls);
    c.nodeBudget = 300;
    c.budgetCap = 1200;
    CHECK(!touches(c, stand, std::nullopt).has_value());
    CHECK(std::isfinite(priceOf(c, mouth, 0.0f, in, true)));
    // The search from the stand is hemmed in by its own motions, and gets out
    // once it shoots at the ring pose the way in comes from.
    CHECK(goalSideProves(c, stand, {}));
    CHECK(!goalSideProves(c, stand, {mouth}));
    const PlanResult curved = planNow(c);
    std::printf("  a stand entered by a curve: %zu posts, state %d, %u nodes, "
                "%s\n",
                walls.size(),
                static_cast<int>(curved.state),
                curved.stats.nodes,
                curved.why.c_str());
    CHECK(curved.why.find("the goal can be reached from") == std::string::npos);
  }

  TEST("the goal-side proof should shoot at the poses the search from the "
       "start reached near the goal, so a stand entered off its ring is no "
       "proof")
  {
    // The way in comes from three tightest turns off, facing 30 degrees off
    // the stand's heading: off the ring, whose poses are two and four turns
    // off, facing the goal or away from it or 45 degrees either side.
    const Pose2 stand{{40.0f, 0.0f}, 0.0f};
    PlanRequest c = request({}, {{0.0f, 0.0f}, 0.0f}, stand);
    const float radius = Motions(c).minRadius;
    const Pose2 mouth{
        stand.position - glm::vec2(3.0f * radius, 0.0f), PI / 6.0f};
    std::vector<Segment> in;
    c.space = std::make_shared<BoxSpace>(pocketPosts(c, mouth, stand, in));
    CHECK(!in.empty());
    CHECK(!touches(c, stand, std::nullopt).has_value());
    // The search from the start sets off one of its 1.5 m straights short of
    // the mouth, so the first pose it grows forward is the mouth.
    c.from = {mouth.position - 1.5f * sfs::math::directionOf(mouth.heading),
              mouth.heading};
    c.nodeBudget = 300;
    c.budgetCap = 1200;
    CHECK(!touches(c, c.from, std::nullopt).has_value());
    const Motions rig(c);
    const std::unique_ptr<ISearch> forward = searches().make(
        "hybridAStar",
        SearchContext{.area = searchArea(c, {}, c.margin), .motions = rig});
    CHECK(forward != nullptr);

    if (forward)
    {
      CHECK(forward->run(1) == ISearch::Status::Budget);
      const std::vector<Pose2> reached =
          forward->reachedNear(stand.position, 4.0f * radius, 64);
      CHECK(std::any_of(reached.begin(),
                        reached.end(),
                        [&](const Pose2& p) { return arrives(p, mouth); }));
      // Hemmed in by its own motions, the search from the stand proves
      // nothing once it shoots at those poses.
      CHECK(goalSideProves(c, stand, {}));
      CHECK(!goalSideProves(c, stand, reached));
    }

    const PlanResult r = planNow(c);
    std::printf("  a stand entered off the ring: state %d, %u nodes, %s\n",
                static_cast<int>(r.state),
                r.stats.nodes,
                r.why.c_str());
    CHECK(r.why.find("the goal can be reached from") == std::string::npos);
  }

  TEST("pulling away should be priced at the time the speed profile takes "
       "to reach the first motion's own speed, and less on the move")
  {
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const Motions rig(q, false);
    const Segment straight{1, 5.0f, 0.0f, 0.0f};
    const Segment bend{1, 5.0f, 0.2f, 0.2f};
    const Segment backing{-1, 5.0f, 0.0f, 0.0f};
    const auto start = [](const Motions& m, const Segment& s)
    {
      Motions::Walk w;
      m.startOn(s, w);
      return w.cost;
    };
    const auto pullTo = [&](const Segment& s)
    {
      return q.vehicle.pullAwaySeconds(
          rig.speedFor(s.gear, std::abs(s.k0), (s.k1 - s.k0) / s.length));
    };
    CHECK(std::abs(start(rig, straight) - pullTo(straight)) < 1e-5f);
    CHECK(std::abs(start(rig, bend) - pullTo(bend)) < 1e-5f);
    CHECK(std::abs(start(rig, backing) - pullTo(backing)) < 1e-5f);
    CHECK(start(rig, bend) < start(rig, straight));

    // The speed profile loses that time pulling away to top speed on a long
    // straight, and the stop's at its end.
    VehiclePath line;
    line.start = q.from;
    line.segments = {{1, 80.0f, 0.0f, 0.0f}};
    sample(line, 0.05f);
    profile(line, q.vehicle);
    const float top = q.vehicle.topSpeed;
    const float lost = line.duration() - 80.0f / top;
    std::printf("  pulling away and stopping lose %.3f s by the profile, "
                "%.3f s priced\n",
                lost,
                start(rig, straight) + q.vehicle.stopSeconds(top));
    CHECK(std::abs(lost - start(rig, straight) - q.vehicle.stopSeconds(top)) <
          0.02f);

    // Rolling forward at top speed, nothing is lost pulling away; a little
    // slower, the rest of it; backing first, stopping and a change of
    // direction's stand.
    PlanRequest fast = q;
    fast.startSpeed = top;
    const Motions rolling(fast, false);
    CHECK(start(rolling, straight) == 0.0f);
    CHECK(std::abs(start(rolling, backing) -
                   q.vehicle.reverseSeconds(
                       top, rig.speedFor(-1, 0.0f, 0.0f))) < 1e-5f);
    PlanRequest slow = q;
    slow.startSpeed = 0.5f * top;
    const Motions slower(slow, false);
    CHECK(start(slower, straight) > 0.0f &&
          start(slower, straight) < start(rig, straight));
  }

  TEST("a plan setting off rolling the other way should take the stop and "
       "change of direction its search priced its start at")
  {
    const PlanRequest stand = request({}, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    PlanRequest backing = stand;
    backing.startSpeed = -2.0f;
    const PlanResult fromStand = planNow(stand);
    const PlanResult rolling = planNow(backing);
    CHECK(fromStand.state == PlanState::Found);
    CHECK(rolling.state == PlanState::Found);
    CHECK(std::abs(rolling.path.length() - fromStand.path.length()) < 1e-3f);
    // What the search charges for rolling back first, over setting off from
    // a stand, priced over the same way.
    const float priced =
        priceOf(backing, backing.from, 0.0f, fromStand.path.segments, false) -
        priceOf(stand, stand.from, 0.0f, fromStand.path.segments, false);
    const float taken = rolling.seconds - fromStand.seconds;
    std::printf(
        "  rolling back first: %.3f s taken, %.3f s priced\n", taken, priced);
    CHECK(std::abs(taken - priced) < 1e-3f);
    CHECK(std::abs(taken - stand.vehicle.reverseSeconds(2.0f, 0.0f)) < 1e-3f);
  }

  TEST("touches() should be the planner's own goal check, gap included")
  {
    // The truck's left side at y 1.31; a wall's face 1 cm past it, inside
    // the 2 cm gap, then 5 cm past it.
    const auto wallAt = [](float face)
    {
      return std::vector<SolidOutline>{{.centre = {40.0f, face + 0.5f},
                                        .half = {6.0f, 0.5f},
                                        .id = 9,
                                        .top = 2.0f}};
    };
    const Pose2 goal{{40, 0}, 0.0f};
    const PlanRequest near = request(wallAt(1.32f), {{0, 0}, 0.0f}, goal);
    const std::optional<Space::Hit> hit = touches(near, goal, std::nullopt);
    CHECK(hit.has_value() && hit->id == 9u);
    CHECK(planNow(near).state == PlanState::Blocked);
    const PlanRequest off = request(wallAt(1.36f), {{0, 0}, 0.0f}, goal);
    CHECK(!touches(off, goal, std::nullopt).has_value());
    CHECK(planNow(off).state == PlanState::Found);
  }

  TEST("touchesAlong() should say where a game's own way first touches")
  {
    // A post 1 m across at x = 20 on the line; the truck's nose 3.87 m
    // ahead of its reference point, and the 2 cm gap.
    const std::vector<SolidOutline> post = {
        {.centre = {20.0f, 0.0f}, .half = {0.5f, 0.5f}, .id = 7, .top = 2.0f}};
    const PlanRequest q = request(post, {{0, 0}, 0.0f}, {{40, 0}, 0.0f});
    const std::vector<Segment> through{{1, 30.0f, 0.0f, 0.0f}};
    const std::optional<float> at =
        touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, through);
    CHECK(at.has_value());

    if (at)
      CHECK(std::abs(*at - (19.5f - 3.87f - 0.02f)) < 0.15f);

    // Beside it, 3 m off: clear.
    CHECK(!touchesAlong(q, {{0, 3.0f}, 0.0f}, 0.0f, through).has_value());
    // Backing up through it touches too: either gear is checked.
    const std::vector<Segment> back{{-1, 30.0f, 0.0f, 0.0f}};
    CHECK(touchesAlong(q, {{40, 0}, 0.0f}, 0.0f, back).has_value());
    // Starting touching it, getting out within ESCAPE_REACH: let off.
    const std::vector<Segment> out{{-1, 4.0f, 0.0f, 0.0f}};
    CHECK(!touchesAlong(q, {{17.0f, 0}, 0.0f}, 0.0f, out).has_value());
    // Only what it starts touching is let off: a rock behind it, met while
    // it's still getting out, its tail 0.99 m off the rock's face less the
    // gap, is a touch.
    std::vector<SolidOutline> rockBehind = post;
    rockBehind.push_back(
        {.centre = {14.5f, 0.0f}, .half = {0.4f, 0.4f}, .id = 8, .top = 2.0f});
    const PlanRequest behind =
        request(rockBehind, {{17.0f, 0}, 0.0f}, {{5, 0}, 0.0f});
    const std::vector<Segment> backOut{{-1, 2.0f, 0.0f, 0.0f}};
    const std::optional<float> rockAt =
        touchesAlong(behind, {{17.0f, 0}, 0.0f}, 0.0f, backOut);
    CHECK(rockAt.has_value());

    if (rockAt)
      CHECK(std::abs(*rockAt - (0.99f - 0.02f)) < 0.15f);

    // Ending against it, as onto a hitch: let off only when the way names it.
    const std::vector<Segment> onto{{1, 15.8f, 0.0f, 0.0f}};
    const uint64_t partner[] = {7};
    const uint64_t other[] = {8};
    CHECK(touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto).has_value());
    CHECK(!touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto, partner).has_value());
    CHECK(touchesAlong(q, {{0, 0}, 0.0f}, 0.0f, onto, other).has_value());
    // Something else beside where it ends, met in its last metres: a touch,
    // its partner let off or not.
    std::vector<SolidOutline> withRock = post;
    withRock.push_back({.centre = {17.3f, 1.5f},
                        .circle = true,
                        .half = {0.4f, 0.4f},
                        .id = 8,
                        .top = 1.0f});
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
    // A live look-ahead's, one check kept and longer steps swept between
    // them, finds the same contact to a step, where the step it falls in
    // ends, and misses nothing.
    PlanRequest kept = q;
    kept.vehicle.mayReverse = true;
    const Motions rig(kept);

    for (const float step : {0.1f, 0.5f, 1.0f})
    {
      const std::optional<float> coarse =
          touchesAlong(rig, {{0, 0}, 0.0f}, 0.0f, through, {}, step);
      CHECK(coarse.has_value());

      if (coarse && at)
      {
        CHECK(*coarse <= *at + step + 0.11f);
        CHECK(*coarse >= *at - step - 0.11f);
      }

      CHECK(!touchesAlong(rig, {{0, 3.0f}, 0.0f}, 0.0f, through, {}, step)
                 .has_value());
      CHECK(
          touchesAlong(rig, {{40, 0}, 0.0f}, 0.0f, back, {}, step).has_value());
    }
  }

  TEST("getting out of a touch it starts in, a way should touch only the "
       "shapes it stands against, and get no closer to any of them")
  {
    // The truck's nose reaches 3.87 m ahead of its reference point and its
    // sides 1.31 m out, and the gap round it is 2 cm. Each solid below starts
    // 1 cm inside that gap.
    const Pose2 start{{0.0f, 0.0f}, 0.0f};
    const SolidOutline wall{
        .centre = {4.03f, 0.0f}, .half = {0.15f, 3.0f}, .id = 3, .top = 2.0f};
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

    // A fence of one body: a rail along the truck's left side, and a rail
    // across its way a metre ahead of its nose, joined at the corner.
    const SolidOutline along{
        .centre = {10.0f, 1.42f}, .half = {12.0f, 0.1f}, .id = 5, .top = 2.0f};
    const SolidOutline across{
        .centre = {4.99f, -1.0f}, .half = {0.1f, 2.5f}, .id = 5, .top = 2.0f};
    const PlanRequest railOnly =
        request({along}, start, {{20.0f, -5.0f}, 0.0f});
    const PlanRequest corner =
        request({along, across}, start, {{-10.0f, 0.0f}, 0.0f});
    // The rig's own check names the rail it stands against, shape by shape.
    const Motions rig(corner, false);
    std::vector<Space::Overlap> letOff;
    rig.letOffAt(start, 0.0f, {}, letOff);
    CHECK(letOff.size() == 1u);

    if (letOff.size() == 1u)
    {
      CHECK(letOff[0].id == 5u && letOff[0].part == 0u);
      CHECK(std::abs(letOff[0].depth - 0.01f) < 2e-3f);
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
    // Sliding along it into the rail across, the same body's: a touch where
    // the nose meets it, a metre on.
    const std::optional<float> met = touchesAlong(corner, start, 0.0f, ahead);
    CHECK(met.has_value());

    if (met)
      CHECK(std::abs(*met - 1.0f) < 0.15f);

    // The same fence as one engine collider of two shapes: the same answers.
    sfs::CollisionWorld3D::Body fence;
    fence.id = 5;

    for (const SolidOutline& rail : {along, across})
      fence.shapes.push_back({sfs::CollisionShape3D::Kind::Box,
                              {2.0f * rail.half, 2.0f},
                              {rail.centre, 1.0f}});

    const std::vector<sfs::CollisionWorld3D::Body> fences{fence};
    PlanRequest collider = corner;
    collider.space = std::make_shared<const CollisionSpace>(
        std::vector<std::shared_ptr<const sfs::CollisionWorld3D>>{
            std::make_shared<const sfs::CollisionWorld3D>(fences)},
        CollisionSpace::Options{});
    const std::optional<float> metCollider =
        touchesAlong(collider, start, 0.0f, ahead);
    CHECK(metCollider.has_value());

    if (metCollider)
      CHECK(std::abs(*metCollider - 1.0f) < 0.15f);

    CHECK(touchesAlong(collider, start, 0.0f, towards).has_value());

    // A start in a pocket, walls 1 cm into the gap on three sides, still
    // backs out of it and on to its goal.
    const std::vector<SolidOutline> pocket{
        wall,
        {.centre = {3.0f, 1.47f}, .half = {1.0f, 0.15f}, .id = 6, .top = 2.0f},
        {.centre = {3.0f, -1.47f},
         .half = {1.0f, 0.15f},
         .id = 7,
         .top = 2.0f}};
    const PlanRequest out = request(pocket, start, {{-10.0f, 0.0f}, 0.0f});
    CHECK(touches(out, start, std::nullopt).has_value());
    const PlanResult r = planNow(out);
    CHECK(r.state == PlanState::Found);
    // The search judges the way out step by step as the final check does,
    // from the same start, so the check never finds what the search let by.
    CHECK(!r.stats.exactMiss);
    const PlanResult fromWall = planNow(against);
    CHECK(fromWall.state == PlanState::Found);
    CHECK(!fromWall.stats.exactMiss);
  }

  TEST("turning round in a dead-end lane should back up, not fail")
  {
    // A lane 6 m wide, closed at x = 30: in facing +x, out facing -x.
    std::vector<SolidOutline> s = {
        {.centre = {15, 3.0f + 0.5f}, .half = {20, 0.5f}, .id = 1, .top = 2},
        {.centre = {15, -3.0f - 0.5f}, .half = {20, 0.5f}, .id = 2, .top = 2},
        {.centre = {30.5f, 0}, .half = {0.5f, 4}, .id = 3, .top = 2}};
    PlanRequest q = request(s, {{22, 0}, 0.0f}, {{15, 0}, PI});
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() >= 1);
    CHECK(clearAll(q, r.path));
  }

  TEST("a short reposition should take the quickest way: backing up, not "
       "a ring")
  {
    // A corner of a lap round a fenced area, a fence 4 m ahead and 3 m to the
    // right and the next leg starting 2.5 m off, turned 60 degrees left; a
    // pass starting half a metre behind where the last ended; and a lane
    // change of half a metre. Nothing caps the turning: the way found is the
    // quickest by its speed profile, at least as quick as any clear analytic
    // word there, and none of those is a loop.
    std::vector<SolidOutline> s = {
        {.centre = {4.5f, 0}, .half = {0.1f, 20}, .id = 1, .top = 1.2f},
        {.centre = {0, -4.5f}, .half = {20, 0.1f}, .id = 2, .top = 1.2f}};
    const auto mostTurned = [](const VehiclePath& p)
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
    };

    for (const Pose2 to : {Pose2{{-1.5f, 2.0f}, 1.05f},
                           Pose2{{-0.5f, 0.1f}, -0.17f},
                           Pose2{{-5.5f, 0.5f}, 0.0f}})
    {
      const PlanRequest q = request(s, {{-6.0f, 0.0f}, 0.0f}, to);
      const PlanResult r = planNow(q);
      timed("r", r);
      CHECK(r.state == PlanState::Found);
      CHECK(clearAll(q, r.path));
      // Every clear word from the start to the goal, by its own profile.
      const Motions rig(q);
      float quickest = 1e9f;
      float loop = 1e9f;

      for (const auto& word : rig.words(q.from, to, true, 10))
      {
        Motions::Walk w;

        if (!rig.walk(q.from, word, q.tunables.exactStep, true, w) ||
            glm::length(w.end.position - to.position) > 0.1f)
          continue;

        VehiclePath p;
        p.start = q.from;
        p.segments = word;
        sample(p, 0.05f, nullptr);
        profile(p, q.vehicle);
        quickest = std::min(quickest, p.duration());

        if (mostTurned(p) >= PI * 5.0f / 3.0f)
          loop = std::min(loop, p.duration());
      }

      std::printf("    (%.1f s found, turned %.0f deg; quickest word %.1f s, "
                  "quickest loop word %.1f s)\n",
                  r.seconds,
                  mostTurned(r.path) * 180.0f / PI,
                  quickest,
                  loop);
      // Within the search's pricing of a way against its profile's.
      CHECK(r.seconds <= quickest * 1.03f);
      CHECK(r.seconds < loop);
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
    PlanRequest q =
        request(fenceWithGap(2.8f), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 1u << 20;
    const PlanResult whole = planNow(q);
    timed("whole", whole);
    q.nodeBudget = 64;
    int partials = 0;
    const PlanResult split = planNow(q, [&](const PlanResult&) { ++partials; });
    CHECK(whole.state == PlanState::Found);
    CHECK(split.state == PlanState::Found);
    CHECK(partials > 0);
    CHECK(std::abs(whole.seconds - split.seconds) < 1e-3f);
  }

  TEST("a request asked again with a larger budget cap should go on with the "
       "search it left at its cap, ending as one search with that cap would")
  {
    PlanRequest q =
        request(fenceWithGap(2.8f), {{0, 8}, 1.0f}, {{40, -6}, 0.0f});
    q.nodeBudget = 64;
    q.budgetCap = 1u << 20;
    const PlanResult whole = planNow(q);
    q.budgetCap = 128;
    q.resumeKey = 7;
    const PlanResult capped = planNow(q);
    q.budgetCap = 1u << 20;
    const PlanResult resumed = planNow(q);
    std::printf("      room reads: whole %llu, capped %llu, then %llu\n",
                static_cast<unsigned long long>(whole.stats.roomReads),
                static_cast<unsigned long long>(capped.stats.roomReads),
                static_cast<unsigned long long>(resumed.stats.roomReads));
    CHECK(whole.state == PlanState::Found);
    CHECK(capped.state == PlanState::Partial);
    CHECK(resumed.state == PlanState::Found);
    CHECK(resumed.stats.nodes == whole.stats.nodes);
    CHECK(resumed.stats.rounds == whole.stats.rounds);
    CHECK(std::abs(resumed.seconds - whole.seconds) < 1e-3f);
    // Going on, it grows only the poses past the cap.
    CHECK(resumed.stats.roomReads < whole.stats.roomReads);

    // Without a key, or asked from elsewhere, it starts over.
    q.budgetCap = 128;
    planNow(q);
    q.from.position.x += 0.5f;
    q.budgetCap = 1u << 20;
    const PlanResult elsewhere = planNow(q);
    q.resumeKey = 0;
    const PlanResult fresh = planNow(q);
    CHECK(elsewhere.state == PlanState::Found);
    CHECK(elsewhere.stats.nodes == fresh.stats.nodes);
    CHECK(elsewhere.stats.roomReads == fresh.stats.roomReads);
  }

  TEST("a trailer should be backed into a bay within its reversing limit")
  {
    VehicleModel v = truck();
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.2f,
             .bottom = 0.3f,
             .front = 3.4f,
             .half = 1.24f,
             .top = 2.1f};
    v.trailer = t;
    v.minRadius = 6.5f;
    std::vector<SolidOutline> s = {
        {.centre = {0, 4.2f}, .half = {6, 1.0f}, .id = 1, .top = 3},
        {.centre = {0, -4.2f}, .half = {6, 1.0f}, .id = 2, .top = 3}};
    PlanRequest q;
    q.vehicle = v;
    q.space = std::make_shared<BoxSpace>(s);
    q.from = {{-20, 14}, 0.0f};
    q.goals = {{.hitch = 0.0f, .hitchTolerance = 0.12f, .pose = {{2, 0}, PI}}};
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    float worst = 0;

    for (const PathPoint& p : r.path.points)
      if (p.gear < 0)
        worst = std::max(worst, std::abs(p.hitch));

    CHECK(worst <= t.reverseLimit + 0.02f);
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

  TEST("a trailer backed past a post should be clear checked as it's driven "
       "(its points' steps), the very check a game's look-ahead makes")
  {
    VehicleModel v = truck();
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 3.3f;
    t.box = {.back = -2.7f,
             .bottom = 0.3f,
             .front = 3.7f,
             .half = 1.23f,
             .top = 2.2f};
    v.trailer = t;
    v.minRadius = 6.5f;
    // Hemmed in ahead, it must back up first, past a post behind it.
    std::vector<SolidOutline> s = {
        {.centre = {9.0f, 0.0f}, .half = {0.2f, 6.0f}, .id = 1, .top = 1.2f},
        {.centre = {-9.5f, -2.6f}, .half = {0.3f, 0.3f}, .id = 2, .top = 3.0f}};
    PlanRequest q;
    q.vehicle = v;
    q.space = std::make_shared<BoxSpace>(s);
    q.from = {{0, 0}, 0.0f};
    q.hitch = 0.15f;
    q.goals = {{.pose = {{-2, 9}, PI * 0.5f}}};
    const PlanResult r = planNow(q);
    timed("r", r);
    CHECK(r.state == PlanState::Found);
    CHECK(!r.stats.exactMiss);
    PlanRequest check = q;
    check.vehicle.mayReverse = true;
    CHECK(!touchesAlong(check, q.from, q.hitch, drivenSteps(r.path)));
  }

  // A goal may say with Goal::arriveGear how it's come to, as a parking spot a
  // rig is reversed into.
  TEST("a towing rig told to arrive backing should reverse into a drive-"
       "through bay it would otherwise drive straight into")
  {
    VehicleModel v = truck();
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.2f,
             .bottom = 0.3f,
             .front = 3.4f,
             .half = 1.24f,
             .top = 2.1f};
    v.trailer = t;
    v.minRadius = 6.5f;
    // A bay 6 m wide between two sheds, open at both ends.
    std::vector<SolidOutline> s = {
        {.centre = {0, 5.0f}, .half = {8, 2.0f}, .id = 1, .top = 3},
        {.centre = {0, -5.0f}, .half = {8, 2.0f}, .id = 2, .top = 3}};
    PlanRequest q;
    q.vehicle = v;
    q.space = std::make_shared<BoxSpace>(s);
    q.from = {{-30, 0}, 0.0f};
    q.goals = {
        {.hitch = 0.0f, .hitchTolerance = 0.12f, .pose = {{2, 0}, 0.0f}}};
    const PlanResult in = planNow(q);
    CHECK(in.state == PlanState::Found);
    CHECK(in.path.cusps() == 0);
    CHECK(lastGear(in.path.segments) > 0);
    q.goals[0].arriveGear = -1;
    const PlanResult r = planNow(q);
    timed("backing in", r);
    CHECK(r.state == PlanState::Found);
    CHECK(lastGear(r.path.segments) < 0);
    CHECK(!r.path.points.empty() && r.path.points.back().gear < 0);
    // Backed in over the whole rig's length, 3.87 m nose and 7.46 m to the
    // trailer's tail, not driven in and shuffled back at the end.
    CHECK(lastRun(r.path.segments) >= 11.3f);
    CHECK(glm::length(r.path.end().position - glm::vec2(2, 0)) < 0.03f);
    CHECK(std::abs(sfs::math::wrapAngle(r.path.end().heading)) < 0.01f);
    CHECK(std::abs(r.path.points.back().hitch) <= 0.12f + 0.02f);
    CHECK(!r.stats.exactMiss);
    CHECK(r.stats.nodes < 20000);
    float worst = 0;

    for (const PathPoint& p : r.path.points)
      if (p.gear < 0)
        worst = std::max(worst, std::abs(p.hitch));

    CHECK(worst <= t.reverseLimit + 0.02f);
    // Its speed profile stands at the end, backing.
    CHECK(r.path.points.back().speed == 0.0f);
    // Followed, it gets there.
    Follower f;
    f.setPath(r.path);

    for (int i = 0; i < 20000 && !f.step(0.05f).done; ++i)
    {
    }

    CHECK(glm::length(f.pose().position - glm::vec2(2, 0)) < 0.05f);
    std::printf("    (backing in: %u nodes, %.0f ms, %.1f m, %d cusps)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.path.cusps());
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
    f.setDrive({q.vehicle.shuttleSeconds, q.vehicle.accel, brake});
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
      f.setDrive({0.5f, q.vehicle.accel, brake});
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
    CHECK(hardest > Follower::kCreep);
  }

  TEST("a cusp should be priced at its real time: the shuttle standing plus "
       "the time lost braking and pulling away")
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
      f.setDrive({0.5f, accel, brake});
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
       "lined-up pose, found within a small search")
  {
    // A shed bay 4 m wide, 8 m deep, open to the east; the goal facing east
    // in it, backed in, the truck coming from the south facing north.
    std::vector<SolidOutline> bay = {
        {.centre = {-4.0f, 2.1f}, .half = {4.1f, 0.1f}, .id = 1, .top = 3.0f},
        {.centre = {-4.0f, -2.1f}, .half = {4.1f, 0.1f}, .id = 2, .top = 3.0f},
        {.centre = {-8.2f, 0.0f}, .half = {0.1f, 2.2f}, .id = 3, .top = 3.0f}};
    PlanRequest q = request(bay, {{14, -18}, 1.5708f}, {{-3.8f, 0.0f}, 0.0f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(!r.path.points.empty() && r.path.points.back().gear < 0);
    CHECK(r.stats.nodes < 20000);
    std::printf(
        "    (bay: %u nodes, %u shots)\n", r.stats.nodes, r.stats.shots);
  }

  TEST("a way into a bay should never go round a loop to line up, from any "
       "side")
  {
    // The bay above, open to the east, approached from all round it close
    // by, where the lined-up approach is shot: no way turns a full circle.
    std::vector<SolidOutline> bay = {
        {.centre = {-4.0f, 2.1f}, .half = {4.1f, 0.1f}, .id = 1, .top = 3.0f},
        {.centre = {-4.0f, -2.1f}, .half = {4.1f, 0.1f}, .id = 2, .top = 3.0f},
        {.centre = {-8.2f, 0.0f}, .half = {0.1f, 2.2f}, .id = 3, .top = 3.0f}};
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

  // The search's flood: goals that face back, or are reached only by
  // going round, priced by the heading-aware heuristic's motions among the
  // obstacles, the search grows few poses.
  TEST("a towing rig whose goal faces back behind buildings should find its "
       "way round them within a small search")
  {
    // A forward-only truck and trailer heading west, the goal 60 m west
    // facing east; buildings north of the goal's lane and a fence 9 m south
    // of it leave no room to turn round there.
    std::vector<SolidOutline> yard = {
        {.centre = {-12.0f, -1.0f}, .half = {6.0f, 9.0f}, .id = 1, .top = 4.0f},
        {.centre = {5.0f, -19.0f},
         .half = {45.0f, 0.2f},
         .id = 2,
         .top = 1.2f}};
    PlanRequest q =
        request(yard, {{45.0f, -10.5f}, 3.14159265f}, {{-16.0f, -14.3f}, 0.0f});
    q.vehicle.minRadius = 4.57f;
    q.vehicle.topSpeed = 6.0f;
    q.vehicle.mayReverse = false;
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.04f, .front = 4.39f, .half = 1.235f, .top = 3.0f};
    t.forwardLimit = 1.43f;
    q.vehicle.trailer = t;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(r.stats.nodes < 20000);
    std::printf("    (round the buildings: %u nodes, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length());
  }

  // The heading-aware heuristic turns as the search's own turns do, in and
  // out of lock rather than held at full lock, and checks the rig's outline,
  // its corners, and the trailer's, swung as a turn leaves it.
  TEST("a towing rig turning round in a yard too narrow for its turns should "
       "go round where there's room within a small search")
  {
    // Heading west in a lane 10 m wide between a shed to the north and a thin
    // fence to the south, the goal 26 m east facing east: a U-turn there looks
    // as if it fits at full lock, not as it's driven.
    std::vector<SolidOutline> yard = {{.centre = {-30.0f, 10.0f},
                                       .half = {14.0f, 6.0f},
                                       .id = 1,
                                       .top = 4.0f},
                                      {.centre = {-20.0f, -6.05f},
                                       .half = {34.0f, 0.05f},
                                       .id = 2,
                                       .top = 1.2f}};
    PlanRequest q =
        request(yard, {{-26.8f, 0.0f}, 3.14159265f}, {{-0.8f, 0.0f}, 0.0f});
    q.vehicle.minRadius = 4.57f;
    q.vehicle.topSpeed = 6.0f;
    q.vehicle.mayReverse = false;
    Trailer t;
    t.hitchBehind = 1.0f;
    t.drawbar = 4.26f;
    t.box = {.back = -2.04f, .front = 4.39f, .half = 1.235f, .top = 3.0f};
    t.forwardLimit = 1.43f;
    q.vehicle.trailer = t;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.path.cusps() == 0);
    CHECK(r.stats.nodes < 20000);
    std::printf("    (turning round: %u nodes, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length());
  }

  TEST("a goal in a shed facing away from the start should be found within a "
       "small search")
  {
    // A shed open to the west, the goal nose in facing east; the start 50 m
    // south facing east, a wall between with one gap.
    std::vector<SolidOutline> shed = {
        {.centre = {10.0f, 31.5f}, .half = {5.0f, 0.2f}, .id = 1, .top = 4.0f},
        {.centre = {10.0f, 25.0f}, .half = {5.0f, 0.2f}, .id = 2, .top = 4.0f},
        {.centre = {15.2f, 28.25f},
         .half = {0.2f, 3.45f},
         .id = 3,
         .top = 4.0f},
        {.centre = {-20.0f, 0.0f}, .half = {20.0f, 0.3f}, .id = 4, .top = 2.0f},
        {.centre = {28.0f, 0.0f}, .half = {20.0f, 0.3f}, .id = 5, .top = 2.0f}};
    PlanRequest q =
        request(shed, {{-14.0f, -21.0f}, 0.0f}, {{7.5f, 28.25f}, 0.0f});
    q.vehicle.minRadius = 5.28f;
    q.vehicle.boxes = {
        {.back = -1.5f, .front = 6.0f, .half = 1.6f, .top = 3.5f}};
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(r.stats.nodes < 20000);
    std::printf("    (into the shed: %u nodes, %.0f ms, %.1f m, %d cusps)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.path.cusps());
  }

  TEST("a way round a wall whose end is beyond the first area searched should "
       "be found after widening it, within a small search")
  {
    // A wall 140 m long between start and goal, its end 70 m off: the
    // heading-aware heuristic finds no way in the first area and runs into its
    // edge, so the area's widened at once, not flooded.
    std::vector<SolidOutline> wall = {
        {.centre = {0.0f, 15.0f}, .half = {70.0f, 0.3f}, .id = 1, .top = 2.0f}};
    const PlanRequest q =
        request(wall, {{0.0f, 0.0f}, 1.5708f}, {{0.0f, 30.0f}, 1.5708f});
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.stats.widened >= 1);
    CHECK(r.stats.nodes < 20000);
    std::printf("    (round the wall: %u nodes, %.0f ms, %.1f m, %d widened)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.stats.widened);
  }

  TEST("a way out of a pen whose only gate is beyond the start and goal's "
       "area should be found in the first area, along the coarse way")
  {
    // 22 m as the crow flies and about 105 m by the gate: a long trip, kept to
    // the coarse way, which must bring the gate into the area searched.
    PlanRequest q = penTrip();
    q.corridorFrom = 20.0f;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(clearAll(q, r.path));
    CHECK(r.stats.widened == 0);
    CHECK(r.stats.rounds == 0);
    CHECK(r.stats.nodes < 1000);
    std::printf("    (out of the pen: %u nodes, %.0f ms, %.1f m, %d widened, "
                "%d rounds)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length(),
                r.stats.widened,
                r.stats.rounds);
  }

  TEST("a short hop as the crow flies that's long by the coarse way should "
       "be a long trip, kept to the coarse way")
  {
    // The way is kept to the coarse way: the trip is a long one from 20 m by
    // either measure, and from 80 m only by the coarse way's length.
    PlanRequest q = penTrip();
    q.corridorFrom = 20.0f;
    const PlanResult kept = planNow(q);
    q.corridorFrom = 80.0f;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.stats.widened == 0);
    CHECK(r.stats.nodes == kept.stats.nodes);
    CHECK(std::abs(r.path.length() - kept.path.length()) < 1e-4f);
  }

  TEST("once a shot has found a way, a quicker one is looked for only so "
       "long (Tunables::improveNodes), never the whole budget")
  {
    // A long trip round a block: a shot finds a way early, and the search may
    // look for a quicker one, then takes the best it has.
    std::vector<SolidOutline> block = {
        {.centre = {30.0f, 0.0f}, .half = {8.0f, 8.0f}, .id = 1, .top = 2.0f}};
    PlanRequest q = request(block, {{0.0f, 0.0f}, 0.0f}, {{70.0f, 0.0f}, 0.0f});
    q.nodeBudget = 1000000;
    q.budgetCap = 1000000;
    const PlanResult r = planNow(q);
    CHECK(r.state == PlanState::Found);
    CHECK(r.stats.nodes < 20000);
    CHECK(clearAll(q, r.path));
    std::printf("    (round the block: %u nodes, %.0f ms, %.1f m)\n",
                r.stats.nodes,
                r.stats.ms,
                r.path.length());
  }

  TEST("plans over engine colliders should be the same with the broad phase "
       "as without (every query its exact answer), and the same again (the "
       "heading map made on its own thread)")
  {
    // A yard: a fence across x = 20 with a gap, trees, a parked box, a shed's
    // walls; rolling ground.
    std::vector<sfs::CollisionWorld3D::Body> bodies;
    uint64_t id = 1;
    const auto box = [&](glm::vec3 at, glm::vec3 size, float yaw)
    {
      sfs::CollisionWorld3D::Body b;
      b.id = id++;
      b.position = at;
      b.rotation = sfs::yawRotation(yaw);
      b.shapes.push_back({sfs::CollisionShape3D::Kind::Box, size, {}});
      bodies.push_back(b);
    };

    for (float y = -40.0f; y <= 40.0f; y += 2.0f)
      if (std::abs(y) > 3.0f)
        box({20.0f, y, 0.6f}, {0.2f, 2.0f, 1.2f}, 0.0f);

    for (int k = 0; k < 40; ++k)
    {
      sfs::CollisionWorld3D::Body t;
      t.id = id++;
      t.position = {35.0f + 7.0f * static_cast<float>(k % 5),
                    -14.0f + 7.0f * static_cast<float>(k / 5) +
                        2.0f * static_cast<float>(k % 2),
                    0.0f};
      t.shapes.push_back({sfs::CollisionShape3D::Kind::Capsule,
                          {0.4f, 6.0f, 0.0f},
                          {0.0f, 0.0f, 3.0f}});
      bodies.push_back(t);
    }

    box({5.0f, 12.0f, 1.5f}, {6.0f, 2.5f, 3.0f}, 0.4f);
    box({-8.0f, -10.0f, 2.0f}, {12.0f, 0.3f, 4.0f}, 0.0f);
    box({-8.0f, -16.0f, 2.0f}, {12.0f, 0.3f, 4.0f}, 0.0f);
    auto world = std::make_shared<const sfs::CollisionWorld3D>(bodies);
    CollisionSpace::Options on;
    on.ground = [](glm::vec2 p)
    { return 0.03f * p.x + 0.4f * std::sin(0.1f * p.y); };
    CollisionSpace::Options off = on;
    off.broadPhase = false;
    const auto broad = std::make_shared<CollisionSpace>(
        std::vector<std::shared_ptr<const sfs::CollisionWorld3D>>{world}, on);
    const auto exact = std::make_shared<CollisionSpace>(
        std::vector<std::shared_ptr<const sfs::CollisionWorld3D>>{world}, off);
    const std::vector<std::pair<Pose2, Pose2>> trips{
        {{{0.0f, 0.0f}, 0.0f}, {{40.0f, 0.0f}, 0.0f}},
        {{{0.0f, 0.0f}, 3.14159f}, {{30.0f, 6.0f}, 1.5708f}},
        {{{-14.0f, -13.0f}, 0.0f}, {{10.0f, -5.0f}, 3.14159f}},
        {{{25.0f, -20.0f}, 1.5708f}, {{70.0f, 20.0f}, 0.0f}},
        {{{2.0f, 20.0f}, -1.5708f}, {{8.0f, 20.0f}, 1.5708f}}};
    int same = 0;
    int found = 0;
    double msBroad = 0.0;
    double msExact = 0.0;
    const CheckStats before = checkStats();

    for (const auto& [from, to] : trips)
    {
      PlanRequest q;
      q.vehicle = truck();
      q.from = from;
      q.goals = {{.pose = to}};
      q.space = broad;
      const PlanResult a = planNow(q);
      const PlanResult again = planNow(q);
      q.space = exact;
      const PlanResult b = planNow(q);
      msBroad += a.stats.ms + again.stats.ms;
      msExact += 2.0 * b.stats.ms;
      const auto key = [](const PlanResult& r)
      {
        std::vector<float> k{static_cast<float>(r.state),
                             static_cast<float>(r.stats.nodes),
                             r.seconds};

        for (const Segment& sg : r.path.segments)
          k.insert(
              k.end(), {static_cast<float>(sg.gear), sg.length, sg.k0, sg.k1});

        return k;
      };
      same += key(a) == key(b) && key(a) == key(again);
      found += a.state == PlanState::Found;
    }

    const CheckStats& after = checkStats();
    CHECK(same == static_cast<int>(trips.size()));
    CHECK(found == static_cast<int>(trips.size()));
    // And most of its queries were settled without Jolt.
    CHECK(after.broad - before.broad > 1000u);
    std::printf("  %d of %zu plans the same, %llu queries settled by the "
                "broad phase, %llu exact; %.0f ms with it, %.0f without\n",
                same,
                trips.size(),
                static_cast<unsigned long long>(after.broad - before.broad),
                static_cast<unsigned long long>(after.exact - before.exact),
                0.5 * msBroad,
                0.5 * msExact);
  }

  TEST("a shot's least time should never be more than walk() prices it at "
       "(a shot that can't beat the way found is never walked: the same plans)")
  {
    // Ground dearer here and there, never under its floor.
    class Patchy : public CostLayer
    {
    public:
      float factor(Pose2 p, int) const override
      {
        return 0.85f + 0.5f * std::abs(std::sin(0.3f * p.position.x) *
                                       std::cos(0.2f * p.position.y));
      }
      float floor() const override { return 0.85f; }
    };
    PlanRequest q = request({}, {{0, 0}, 0.0f}, {{10, 0}, 0.0f});
    q.cost = std::make_shared<Patchy>();
    const Motions rig(q);
    uint32_t seed = 7u;
    const auto next = [&seed]
    {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };
    int words = 0;
    int under = 0;

    for (int k = 0; k < 200; ++k)
    {
      const Pose2 a{
          {40.0f * next() - 20.0f, 40.0f * next() - 20.0f}, 6.2832f * next()};
      const Pose2 b{
          {40.0f * next() - 20.0f, 40.0f * next() - 20.0f}, 6.2832f * next()};

      for (const auto& word : rig.words(a, b, true, 2))
      {
        Motions::Walk w;

        if (!rig.walk(a, word, q.tunables.checkStep, false, w))
          continue;

        ++words;
        under += rig.leastTime(word) <= w.cost * 1.0001f &&
                 rig.leastTime(a.position, b.position) <=
                     rig.leastTime(word) * 1.0001f;
      }
    }

    CHECK(words > 500);
    CHECK(under == words);
    std::printf("  %d of %d words' least times under their walked times\n",
                under,
                words);
  }

  // The heuristic's 2D map is a true lower bound; the turning and
  // heading-aware maps are guides that can overstate, counted and printed.
  TEST("with no room kept, the heuristic's 2D map should never be more than "
       "the time a found way takes from there, and should be consistent")
  {
    std::vector<SolidOutline> s = {
        {.centre = {20, 20}, .half = {8, 5}, .id = 1, .top = 5},
        {.centre = {-15, 25}, .half = {6, 9}, .id = 2, .top = 5, .yaw = 0.3f},
        {.centre = {30, -20}, .half = {10, 4}, .id = 3, .top = 5},
        {.centre = {-19.25f, 0}, .half = {20.75f, 0.15f}, .id = 4, .top = 1.4f},
        {.centre = {34.25f, 0}, .half = {25.75f, 0.15f}, .id = 5, .top = 1.4f},
        {.centre = {-30, -12},
         .circle = true,
         .half = {0.5f, 0.5f},
         .id = 6,
         .top = 8},
        {.centre = {-12, -12},
         .circle = true,
         .half = {0.5f, 0.5f},
         .id = 7,
         .top = 8},
        {.centre = {6, -9},
         .circle = true,
         .half = {0.5f, 0.5f},
         .id = 8,
         .top = 8}};
    const auto space = std::make_shared<BoxSpace>(s);
    uint32_t seed = 11;
    const auto next = [&]
    {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };
    int cases = 0;
    int points = 0;
    int over2d = 0;
    int overTurning = 0;
    int overHeading = 0;
    int pairs = 0;
    int inconsistent = 0;
    float worstHeading = 0.0f;

    while (cases < 12)
    {
      PlanRequest q;
      q.vehicle = truck();

      if (cases % 3 == 2)
      {
        Trailer t;
        t.hitchBehind = 1.0f;
        t.drawbar = 4.26f;
        t.box = {.back = -2.2f,
                 .bottom = 0.3f,
                 .front = 3.4f,
                 .half = 1.24f,
                 .top = 2.1f};
        q.vehicle.trailer = t;
        q.vehicle.minRadius = 6.5f;
      }

      q.space = space;
      q.from = {{90 * next() - 35, 75 * next() - 35}, 6.2832f * next()};
      const Pose2 to{{90 * next() - 35, 75 * next() - 35}, 6.2832f * next()};

      if (glm::length(to.position - q.from.position) < 10.0f ||
          touches(q, q.from, 0.0f) || touches(q, to, 0.0f))
        continue;

      q.goals = {{.pose = to}};
      // Keeping room, a cell down the middle of a narrow gap may be priced
      // more than a pose there pays: no longer a strict lower bound.
      q.tunables.room = 0.0f;
      const PlanResult r = planNow(q);

      if (r.state != PlanState::Found)
        continue;

      ++cases;
      std::vector<Pose2> at;
      std::vector<float> left;

      for (std::size_t i = 0; i < r.path.points.size(); i += 20)
      {
        at.push_back(r.path.points[i].pose);
        left.push_back(r.path.duration() - r.path.points[i].time);
      }

      const std::vector<HeuristicParts> h = heuristicAt(q, at);

      for (std::size_t i = 0; i < at.size(); ++i)
      {
        if (h[i].twoD >= UNKNOWN)
          continue;

        // The map is a raster: a point anywhere is priced as its cell, up to
        // a cell's diagonal from it, so it may overstate by that diagonal at
        // top speed.
        ++points;
        over2d += h[i].twoD >
                  left[i] +
                      1.4143f * q.tunables.heuristicCell / q.vehicle.topSpeed +
                      1e-3f;
        overTurning += h[i].turning > left[i] + 1e-3f;
        overHeading += h[i].heading > left[i] + 1e-3f;

        if (left[i] > 1.0f)
          worstHeading = std::max(worstHeading, h[i].heading / left[i]);
      }

      // Consistency of the 2D map: between poses a metre or less apart its
      // values differ by no more than going straight between them flat out,
      // and a cell either end, as it's a raster.
      std::vector<Pose2> near;

      for (int k = 0; k < 60; ++k)
      {
        const Pose2 a{{90 * next() - 35, 75 * next() - 35}, 0.0f};
        const float ang = 6.2832f * next();
        const float d = next();
        near.push_back(a);
        near.push_back(
            {a.position + d * glm::vec2(std::cos(ang), std::sin(ang)), 0.0f});
      }

      const std::vector<HeuristicParts> hn = heuristicAt(q, near);
      const float top = q.vehicle.topSpeed;
      const float cell = q.tunables.heuristicCell;

      for (std::size_t k = 0; k + 1 < near.size(); k += 2)
      {
        if (hn[k].twoD >= UNKNOWN || hn[k + 1].twoD >= UNKNOWN)
          continue;

        ++pairs;
        const float d = glm::length(near[k].position - near[k + 1].position);
        inconsistent += std::abs(hn[k].twoD - hn[k + 1].twoD) >
                        (1.0824f * d + 2.0f * 1.4143f * cell) / top + 1e-4f;
      }
    }

    std::printf("  %d ways, %d points: over the time left: 2D %d, turning %d, "
                "heading-aware %d (at most x%.2f); 2D pairs %d, %d "
                "inconsistent\n",
                cases,
                points,
                over2d,
                overTurning,
                overHeading,
                worstHeading,
                pairs,
                inconsistent);
    CHECK(points > 100);
    CHECK(over2d == 0);
    CHECK(pairs > 300);
    CHECK(inconsistent == 0);
  }

  TEST("a way through a wide opening should give its posts the room, read "
       "as often as it's asked; with no room kept it passes a post at under "
       "half that")
  {
    // A 12 m opening, a 3.6 m tool, a goal off to the far side's flank, just
    // past the fence. However often the room is read along the way, the shape
    // the rig sweeps along each stretch's arc is read, so the post it turns
    // past is given its room.
    const std::vector<SolidOutline> fence = fenceHalves(12.0f);
    const BoxSpace posts(fence);
    PlanRequest q =
        request(fence, {{0.0f, 0.0f}, 0.0f}, {{28.0f, -12.0f}, -1.5708f});
    q.vehicle = truckWithTool();

    for (const float step : {0.6f, 1.0f, 2.0f})
    {
      q.tunables.roomStep = step;
      const PlanResult roomy = planNow(q);
      CHECK(roomy.state == PlanState::Found);
      const float roomyGap = leastGap(q.vehicle, posts, roomy.path);
      std::printf("  room %.1f m read every %.1f m: gap %.2f m, crossing at "
                  "%.1f deg, %.1f s, %u nodes\n",
                  q.tunables.room,
                  step,
                  roomyGap,
                  headingAcross(roomy.path, 20.0f) * 57.2958f,
                  roomy.seconds,
                  roomy.stats.nodes);
      CHECK(roomyGap >= 0.9f * q.tunables.room);
    }

    q.tunables.room = 0.0f;
    const PlanResult tight = planNow(q);
    CHECK(tight.state == PlanState::Found);
    const float tightGap = leastGap(q.vehicle, posts, tight.path);
    std::printf("  none: gap %.2f m, %.1f s, %u nodes\n",
                tightGap,
                tight.seconds,
                tight.stats.nodes);
    CHECK(tightGap < 0.5f * Tunables{}.room);
  }

  TEST("an opening only just wider than the rig should still be threaded "
       "down its middle, at no cost for the room it hasn't")
  {
    const VehicleModel v = truckWithTool();
    const std::vector<SolidOutline> fence = fenceHalves(3.6f + 0.1f);
    PlanRequest q = request(fence, {{0.0f, 0.0f}, 0.0f}, {{45.0f, 0.0f}, 0.0f});
    q.vehicle = v;
    const PlanResult roomy = planNow(q);
    PlanRequest none = q;
    none.tunables.room = 0.0f;
    const PlanResult tight = planNow(none);
    CHECK(roomy.state == PlanState::Found);
    CHECK(tight.state == PlanState::Found);
    const float left = leastGap(v, BoxSpace({fence[0]}), roomy.path);
    const float right = leastGap(v, BoxSpace({fence[1]}), roomy.path);
    // Priced with the room and without, the same way costs the same.
    const float priced = priceOf(q, q.from, 0.0f, roomy.path.segments, true);
    const float plain =
        priceOf(none, none.from, 0.0f, roomy.path.segments, true);
    std::printf("  gaps %.3f | %.3f m; %.2f s against %.2f s; priced %.2f "
                "against %.2f\n",
                left,
                right,
                roomy.seconds,
                tight.seconds,
                priced,
                plain);
    CHECK(std::abs(left - right) <= 0.01f);
    CHECK(roomy.seconds <= 1.02f * tight.seconds);
    CHECK(priced <= 1.03f * plain);
  }

  TEST("on open ground with nothing within the room, keeping it should "
       "change nothing: the same way, poses grown, checks and time")
  {
    const std::vector<SolidOutline> far = {
        {.centre = {20.0f, 40.0f}, .half = {5.0f, 1.0f}, .id = 1, .top = 2.0f}};
    PlanRequest q = request(far, {{0, 0}, 0.0f}, {{40, 12}, 0.6f});
    const PlanResult roomy = planNow(q);
    q.tunables.room = 0.0f;
    const PlanResult none = planNow(q);
    CHECK(roomy.state == PlanState::Found);
    CHECK(roomy.stats.nodes == none.stats.nodes);
    CHECK(roomy.stats.checks + roomy.stats.broadChecks ==
          none.stats.checks + none.stats.broadChecks);
    CHECK(roomy.seconds == none.seconds);
    CHECK(roomy.path.points.size() == none.path.points.size());
    bool same = roomy.path.segments.size() == none.path.segments.size();

    for (std::size_t i = 0; same && i < roomy.path.segments.size(); ++i)
    {
      const Segment& a = roomy.path.segments[i];
      const Segment& b = none.path.segments[i];
      same = a.gear == b.gear && a.length == b.length && a.k0 == b.k0 &&
             a.k1 == b.k1;
    }

    CHECK(same);
  }

  TEST("with no room kept, every plan should be the planner's from before "
       "the room was priced, bit for bit: way, poses grown, checks, time")
  {
    // Each case's fingerprint(), poses grown and exact checks with no room
    // kept, recorded with GCC on Linux: the planner's with a way's first
    // motion priced at the time the speed profile loses pulling away to that
    // motion's own speed, and the goal-side proof's poses counted against a
    // plan's budget. With no room kept, priceSteps() prices step by step as a
    // planner without the room term does, so these are that planner's too. A
    // change meant to alter the plans made with no room kept records them
    // again from the lines this test prints, checked against a build without
    // the room term with the same change, and says why every plan with no
    // room kept changes.
    struct Before
    {
      uint64_t print;
      uint32_t nodes;
      uint64_t checks;
    };
    const Before before[] = {
        {0xa0c463eee4b67a34ull, 153, 3548},
        {0xe298dd43c6fc558bull, 300, 573},
        {0x81f843808ea6098dull, 300, 4680},
        {0xd8952c3a181bfb50ull, 300, 0},
        {0xbc678367935858fdull, 3062, 0},
    };
    std::vector<PlanRequest> cases = identityCases();
    CHECK(cases.size() == std::size(before));

    for (std::size_t i = 0; i < cases.size() && i < std::size(before); ++i)
    {
      cases[i].tunables.room = 0.0f;
      const PlanResult r = planNow(cases[i]);
      std::printf("  {0x%016llxull, %u, %llu},\n",
                  static_cast<unsigned long long>(fingerprint(r)),
                  r.stats.nodes,
                  static_cast<unsigned long long>(r.stats.checks));
      CHECK(r.stats.nodes == before[i].nodes);
      CHECK(r.stats.checks == before[i].checks);
#if defined(__GNUC__) && !defined(__clang__) && defined(__linux__)
      CHECK(fingerprint(r) == before[i].print);
#endif
    }
  }

  return testing::report("plannerTests");
}
