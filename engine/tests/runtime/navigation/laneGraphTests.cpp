#include "../../testHarness.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneCost.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/laneTrip.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace
{

// Corners priced at nothing.
float freeTurns(float, float, float) { return 0.0f; }

// No way there off the lanes.
float noFreeWay(float) { return FOREVER; }

// A straight line of points `step` apart from a to b.
std::vector<glm::vec2> line(glm::vec2 a, glm::vec2 b, float step = 1.0f)
{
  const int n =
      std::max(1, static_cast<int>(std::ceil(glm::distance(a, b) / step)));
  std::vector<glm::vec2> out;

  for (int k = 0; k <= n; ++k)
    out.push_back(
        glm::mix(a, b, static_cast<float>(k) / static_cast<float>(n)));

  return out;
}

// Lanes both ways between two nodes, each `side` m to the left of the middle.
void road(LaneGraph& g,
          int a,
          int b,
          float side,
          float speed = 10.0f,
          uint32_t tag = 0,
          float cost = 1.0f)
{
  const glm::vec2 pa = g.nodes()[static_cast<std::size_t>(a)];
  const glm::vec2 pb = g.nodes()[static_cast<std::size_t>(b)];
  const glm::vec2 d = glm::normalize(pb - pa);
  const glm::vec2 left(-d.y, d.x);
  g.addLane({a, b, line(pa + left * side, pb + left * side), speed, cost, tag});
  g.addLane({b, a, line(pb - left * side, pa - left * side), speed, cost, tag});
}

// The heading at the middle of a stretch's line.
float headingOf(const LaneGraph::Stretch& s)
{
  const std::size_t k = s.line.size() / 2;
  const glm::vec2 d = s.line[k] - s.line[k - 1];
  return std::atan2(d.y, d.x);
}

// A stretch's poses as they're driven, as a lane trip checks them.
std::vector<Segment> stepsOf(const LaneTrip::Stretch& s)
{
  return drivenSteps(s.poses, s.along, std::vector<int>(s.poses.size(), 1));
}

// The tags of a way's stretches, in order.
std::vector<uint32_t> tagsOf(const std::vector<LaneGraph::Stretch>& way)
{
  std::vector<uint32_t> tags;

  for (const auto& s : way)
    tags.insert(tags.end(), s.tags.begin(), s.tags.end());

  return tags;
}

// A truck the trips are planned for.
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

} // namespace

int main()
{
  TEST("a trip along one road should keep to the lane going its way")
  {
    LaneGraph g;
    const int a = g.addNode({0, 0});
    const int b = g.addNode({400, 0});
    road(g, a, b, 1.5f);
    LaneGraph::Options o;
    const auto east = g.route({20, -10}, {380, -10}, o, noFreeWay, freeTurns);
    CHECK(east.has_value());

    if (east)
    {
      CHECK(east->size() == 1u);
      // Going east, it keeps on the left, at y = +1.5.
      CHECK(std::abs(east->front().line[10].y - 1.5f) < 0.01f);
      CHECK(std::abs(headingOf(east->front())) < 0.01f);
      // It's driven from `lead` on from where it gets on, to `lead` short of
      // where it gets off.
      const LaneGraph::Stretch& s = east->front();
      const std::vector<float> along = cumulativeLength(s.line);
      CHECK(std::abs(pointAlong(s.line, along, s.from).x - (20.0f + o.lead)) <
            0.01f);
      CHECK(std::abs(pointAlong(s.line, along, s.to).x - (380.0f - o.lead)) <
            0.01f);
    }

    const auto west = g.route({380, 10}, {20, 10}, o, noFreeWay, freeTurns);
    CHECK(west.has_value());

    if (west)
      CHECK(std::abs(west->front().line[10].y + 1.5f) < 0.01f);
  }

  TEST("the quickest way through the network should be taken by A*")
  {
    // A square: west-south-east the long way, a cheap diagonal across.
    LaneGraph g;
    const int sw = g.addNode({0, 0});
    const int se = g.addNode({200, 0});
    const int ne = g.addNode({200, 200});
    const int nw = g.addNode({0, 200});
    road(g, sw, se, 0.0f, 10.0f, 1);
    road(g, se, ne, 0.0f, 10.0f, 2);
    road(g, sw, nw, 0.0f, 10.0f, 3);
    road(g, nw, ne, 0.0f, 10.0f, 4);
    LaneGraph::Options o;
    const auto r = g.route({100, -5}, {205, 100}, o, noFreeWay, freeTurns);
    CHECK(r.has_value());

    if (r)
    {
      const std::vector<uint32_t> tags = tagsOf(*r);
      CHECK(tags.size() == 2u);

      if (tags.size() == 2)
      {
        CHECK(tags[0] == 1u);
        CHECK(tags[1] == 2u);
      }

      // The corner at the south-east makes two stretches, each cut back for
      // it.
      CHECK(r->size() == 2u);

      if (r->size() == 2)
      {
        const LaneGraph::Stretch& before = r->front();
        const LaneGraph::Stretch& after = r->back();
        CHECK(pointAlong(before.line, cumulativeLength(before.line), before.to)
                  .x < 200.0f - o.radius);
        CHECK(
            pointAlong(after.line, cumulativeLength(after.line), after.from).y >
            o.radius);
      }
    }

    // A dearer lane is avoided: the south road at 3x cost sends it round the
    // north, to a point on the east road nearer the north-east corner.
    LaneGraph h;
    const int sw2 = h.addNode({0, 0});
    const int se2 = h.addNode({200, 0});
    const int ne2 = h.addNode({200, 200});
    const int nw2 = h.addNode({0, 200});
    road(h, sw2, se2, 0.0f, 10.0f, 1, 3.0f);
    road(h, se2, ne2, 0.0f, 10.0f, 2);
    road(h, sw2, nw2, 0.0f, 10.0f, 3);
    road(h, nw2, ne2, 0.0f, 10.0f, 4);
    const auto round = h.route({-5, 20}, {205, 120}, o, noFreeWay, freeTurns);
    CHECK(round.has_value());

    if (round)
      CHECK(round->front().tags.front() == 3u);
  }

  TEST("a trip not worth taking the lanes for, or out of their reach, should "
       "be none")
  {
    LaneGraph g;
    const int a = g.addNode({0, 0});
    const int b = g.addNode({400, 0});
    road(g, a, b, 1.5f);
    LaneGraph::Options o;
    // Straight there is quicker: 30 m off the lanes against getting on and
    // off over 23.5 m each way.
    const auto straightThere = [&](float) { return 30.0f / o.offSpeed; };
    CHECK(!g.route({100, -25}, {130, -25}, o, straightThere, freeTurns)
               .has_value());
    // The same trip with nothing quicker off the lanes takes them.
    CHECK(g.route({100, -25}, {130, -25}, o, noFreeWay, freeTurns).has_value());
    // The start is out of reach.
    CHECK(
        !g.route({100, -60}, {300, -10}, o, noFreeWay, freeTurns).has_value());
    LaneGraph empty;
    CHECK(!empty.route({0, 0}, {100, 0}, o, noFreeWay, freeTurns).has_value());
    // A one-way lane the wrong way: no way through.
    LaneGraph one;
    const int c = one.addNode({0, 0});
    const int d = one.addNode({400, 0});
    one.addLane({c, d, line({0, 0}, {400, 0}), 10.0f, 1.0f, 0});
    CHECK(one.route({20, 5}, {380, 5}, o, noFreeWay, freeTurns).has_value());
    CHECK(!one.route({380, 5}, {20, 5}, o, noFreeWay, freeTurns).has_value());
  }

  TEST("lanes should be priced by time: a longer fast road beats a short "
       "slow track, and the lanes against going off them in seconds")
  {
    // A slow track straight across (tag 1) and a fast road round three sides
    // of a rectangle (tags 2, 3, 4), from west to east.
    LaneGraph g;
    const int w = g.addNode({0, 0});
    const int e = g.addNode({300, 0});
    const int nw = g.addNode({0, 60});
    const int ne = g.addNode({300, 60});
    road(g, w, e, 0.0f, 3.0f, 1);
    road(g, w, nw, 0.0f, 20.0f, 2);
    road(g, nw, ne, 0.0f, 20.0f, 3);
    road(g, ne, e, 0.0f, 20.0f, 4);
    LaneGraph::Options o;
    o.endSlack = 0.0f;
    // By metres the track is shorter (300 m against 420 m); by time the road
    // is quicker (21 s against 100 s).
    const auto quick = g.route({-5, -2}, {305, -2}, o, noFreeWay, freeTurns);
    CHECK(quick.has_value());

    if (quick)
      CHECK(tagsOf(*quick) == (std::vector<uint32_t>{2, 3, 4}));

    // Held to the track's speed on every lane, the track is quicker again.
    LaneGraph::Options slow = o;
    slow.topSpeed = 3.0f;
    const auto held = g.route({-5, -2}, {305, -2}, slow, noFreeWay, freeTurns);
    CHECK(held.has_value());

    if (held)
      CHECK(tagsOf(*held) == (std::vector<uint32_t>{1}));

    // Going 20 m/s off the lanes too, there in 20 s is quicker than the
    // road's 21 s and more: none.
    LaneGraph::Options fast = o;
    fast.offSpeed = 20.0f;
    const auto quicker = [](float) { return 20.0f; };
    CHECK(!g.route({-5, -2}, {305, -2}, fast, quicker, freeTurns).has_value());
    // Never asked when the lanes beat straight there off them: 310 m at
    // offSpeed is 62 s.
    int asked = 0;
    const auto counted = [&](float)
    {
      ++asked;
      return 0.0f;
    };
    CHECK(g.route({-5, -2}, {305, -2}, o, counted, freeTurns).has_value());
    CHECK(asked == 0);
  }

  TEST("corners should be priced by their angle, and never a U-turn at a "
       "node")
  {
    // A 2 x 2 grid of 100 m squares, from its south-west corner to its
    // north-east: every way along it is 400 m, an L with one corner or a
    // staircase with more.
    LaneGraph g;
    int n[3][3];

    for (int y = 0; y < 3; ++y)
      for (int x = 0; x < 3; ++x)
        n[y][x] = g.addNode(
            {100.0f * static_cast<float>(x), 100.0f * static_cast<float>(y)});

    uint32_t tag = 0;

    for (int y = 0; y < 3; ++y)
      for (int x = 0; x < 3; ++x)
      {
        if (x < 2)
          road(g, n[y][x], n[y][x + 1], 0.0f, 10.0f, tag++);

        if (y < 2)
          road(g, n[y][x], n[y + 1][x], 0.0f, 10.0f, tag++);
      }

    LaneGraph::Options o;
    o.endSlack = 0.0f;
    int corners = 0;
    float angle = 0.0f;
    const auto priced = [&](float turn, float in, float out)
    {
      ++corners;
      angle = turn;
      CHECK(in == 10.0f);
      CHECK(out == 10.0f);
      return 20.0f * turn;
    };
    const auto r = g.route({-5, 0}, {200, 205}, o, noFreeWay, priced);
    CHECK(r.has_value());
    CHECK(corners > 0);
    CHECK(std::abs(angle - 0.5f * PI) < 0.01f);

    // One corner: two stretches, either side of it.
    if (r)
      CHECK(r->size() == 2u);

    // A dead end: on the lane going east, the goal behind it on the lane going
    // west. Turning back at the end is never taken, so there's no way...
    LaneGraph dead;
    const int a = dead.addNode({0, 0});
    const int b = dead.addNode({400, 0});
    road(dead, a, b, 1.5f);
    CHECK(
        !dead.route({300, 4}, {100, -4}, o, noFreeWay, freeTurns).has_value());
    // ...till a loop at the end takes it round.
    const int c = dead.addNode({450, 50});
    const int d = dead.addNode({450, -50});
    dead.addLane({b, c, line({400, 0}, {450, 50}), 10.0f, 1.0f, 7});
    dead.addLane({c, d, line({450, 50}, {450, -50}), 10.0f, 1.0f, 8});
    dead.addLane({d, b, line({450, -50}, {400, 0}), 10.0f, 1.0f, 9});
    const auto loop = dead.route({300, 4}, {100, -4}, o, noFreeWay, freeTurns);
    CHECK(loop.has_value());

    if (loop)
    {
      const std::vector<uint32_t> tags = tagsOf(*loop);
      CHECK(std::find(tags.begin(), tags.end(), 8u) != tags.end());
    }
  }

  TEST("the nearest lane should be the same as a scan of every segment of "
       "every lane")
  {
    // A 12 x 12 grid of roads, and points all over it and round it.
    LaneGraph g;
    int n[12][12];

    for (int y = 0; y < 12; ++y)
      for (int x = 0; x < 12; ++x)
        n[y][x] = g.addNode(
            {40.0f * static_cast<float>(x), 40.0f * static_cast<float>(y)});

    for (int y = 0; y < 12; ++y)
      for (int x = 0; x < 12; ++x)
      {
        if (x < 11)
          road(g, n[y][x], n[y][x + 1], 1.5f);

        if (y < 11)
          road(g, n[y][x], n[y + 1][x], 1.5f);
      }

    int checked = 0;
    int same = 0;

    for (int i = 0; i < 400; ++i)
    {
      const glm::vec2 p{-100.0f + 2.13f * static_cast<float>(i % 300),
                        -80.0f + 1.71f * static_cast<float>((i * 37) % 400)};
      LaneGraph::Spot scan;
      scan.distance = FOREVER;

      for (std::size_t l = 0; l < g.lanes().size(); ++l)
      {
        const std::vector<glm::vec2>& ln = g.lanes()[l].line;
        float along = 0.0f;

        for (std::size_t k = 0; k + 1 < ln.size(); ++k)
        {
          const float t = projectOnSegment(p, ln[k], ln[k + 1]);
          const float dist = glm::distance(p, glm::mix(ln[k], ln[k + 1], t));

          if (dist < scan.distance)
            scan = {static_cast<int>(l),
                    along + t * glm::distance(ln[k], ln[k + 1]),
                    dist};

          along += glm::distance(ln[k], ln[k + 1]);
        }
      }

      const LaneGraph::Spot got = g.nearest(p, FOREVER);
      ++checked;
      same += got.lane == scan.lane && got.distance == scan.distance &&
              std::abs(got.along - scan.along) < 1.0e-3f;
    }

    CHECK(same == checked);
  }

  TEST("a lane trip should join its stretches with searched windows, one "
       "model, each window setting off as fast as the part before left it")
  {
    LaneGraph g;
    const int a = g.addNode({0, 0});
    const int b = g.addNode({200, 0});
    const int c = g.addNode({200, 200});
    road(g, a, b, 1.5f);
    road(g, b, c, 1.5f);
    LaneTripRequest q;
    q.plan.vehicle = truck();
    q.plan.from = {{10, -6}, 0.0f};
    q.plan.startSpeed = 1.0f;
    q.plan.goals = {{.pose = {{206, 180}, 1.5708f}}};
    q.lanes.radius = 6.0f;
    q.lanes.lead = 1.6f * 6.0f + 4.0f;
    std::vector<float> starts;
    q.search = [&](const PlanRequest& r, LaneTripRequest::Window)
    {
      starts.push_back(r.startSpeed);
      return planNow(r);
    };
    const auto trip = planLaneTrip(g, q);
    CHECK(trip.has_value());

    if (trip)
    {
      CHECK(trip->state == PlanState::Found);
      CHECK(trip->stretches == 2);
      // Getting on, the corner, and getting off.
      CHECK(starts.size() == 3u);

      // Getting on, it rolls as the trip starts; leaving each straight lane,
      // at the lane's 10 m/s cut to the truck's top speed.
      if (starts.size() == 3)
      {
        CHECK(starts[0] == 1.0f);
        CHECK(starts[1] == 8.0f);
        CHECK(starts[2] == 8.0f);
      }

      CHECK(trip->parts.size() == 5u);

      if (trip->parts.size() == 5)
      {
        CHECK(trip->parts[0].window == LaneTripRequest::Window::On);
        CHECK(trip->parts[2].window == LaneTripRequest::Window::Corner);
        CHECK(trip->parts[4].window == LaneTripRequest::Window::Off);
        // Each window ends where the next part starts.
        CHECK(glm::distance(trip->parts[0].found.path.end().position,
                            trip->parts[1].stretch.poses.front().position) <
              0.1f);
        CHECK(glm::distance(trip->parts[4].found.path.end().position,
                            glm::vec2(206, 180)) < 0.1f);
        // A corner is driven forward.
        CHECK(trip->parts[2].found.path.cusps() == 0);
      }

      CHECK(trip->laneMetres > 300.0f);
      std::printf("  trip: graph %.2f ms, windows %.0f ms\n",
                  trip->graphMs,
                  trip->windowMs);
    }

    // A window with no way ends the trip there, the parts before it good.
    LaneTripRequest blocked = q;
    blocked.search = {};
    blocked.plan.map = Costmap::build({{.centre = {206.0f, 180.0f, 1.0f},
                                        .entity = 7,
                                        .half = {3.0f, 3.0f, 1.0f},
                                        .top = 2.0f}});
    const auto stopped = planLaneTrip(g, blocked);
    CHECK(stopped.has_value());

    if (stopped)
    {
      CHECK(stopped->state == PlanState::Blocked);
      CHECK(stopped->parts.back().window == LaneTripRequest::Window::Off);
    }

    // With no lanes worth taking there's no trip, and it's planned as any
    // other way.
    LaneTripRequest near = q;
    near.plan.goals = {{.pose = {{20, -6}, 0.0f}}};
    CHECK(!planLaneTrip(g, near).has_value());
  }

  TEST("a way by the lanes should be one way that never stops at its joins, "
       "at the lanes' speed on them and the vehicle's own off them")
  {
    auto g = std::make_shared<LaneGraph>();
    const int a = g->addNode({0, 0});
    const int b = g->addNode({200, 0});
    const int c = g->addNode({200, 200});
    // Preferred, as straight across is about as quick.
    road(*g, a, b, 1.5f, 20.0f, 0, 0.5f);
    road(*g, b, c, 1.5f, 20.0f, 0, 0.5f);
    PlanRequest q;
    q.vehicle = truck();
    q.vehicle.trailer = Towed{.boxes = {{.back = -2.0f,
                                         .bottom = 0.5f,
                                         .front = 2.0f,
                                         .half = 1.2f,
                                         .top = 2.0f}},
                              .drawbar = 4.0f,
                              .hitchBehind = 1.0f};
    q.from = {{10, -20}, 0.0f};
    q.goals = {{.pose = {{220, 180}, 1.5708f}}};
    const PlanResult r = planByLanes(g, q, 12.0f);
    CHECK(r.state == PlanState::Found);
    CHECK(r.stats.laneMetres > 250.0f);
    CHECK(r.goal == 0);

    const std::vector<PathPoint>& p = r.path.points;
    float gap = 0.0f;
    float fold = 0.0f;
    float slowest = FOREVER;
    float offLanes = 0.0f;
    float fastest = 0.0f;

    for (std::size_t k = 1; k < p.size(); ++k)
    {
      // How far its poses are from as far apart as it says it drives.
      gap = std::max(
          gap,
          std::abs(glm::distance(p[k].pose.position, p[k - 1].pose.position) -
                   (p[k].s - p[k - 1].s)));
      fold = std::max(fold, std::abs(p[k].hitch - p[k - 1].hitch));
      fastest = std::max(fastest, p[k].speed);

      if (g->laneUnder(p[k].pose.position) < 0)
        offLanes = std::max(offLanes, p[k].speed);

      if (p[k].s > 10.0f && p[k].s < r.path.length() - 10.0f)
        slowest = std::min(slowest, p[k].speed);
    }

    std::printf("  by lanes: %.0f of %.0f m, %.1f s, gap %.4f m, fold %.4f, "
                "%.2f to %.2f m/s, %.2f off\n",
                r.stats.laneMetres,
                r.path.length(),
                r.seconds,
                gap,
                fold,
                slowest,
                fastest,
                offLanes);
    CHECK(gap < 0.02f);
    CHECK(fold < 0.05f);
    CHECK(slowest > 1.0f);
    CHECK(fastest > 11.5f && fastest <= 12.0f);
    CHECK(offLanes <= q.vehicle.topSpeed + 0.01f);
    CHECK(glm::distance(r.path.end().position, {220, 180}) < 0.02f);
    CHECK(std::abs(r.seconds - r.path.duration()) < 1.0e-3f);

    // Lanes no quicker than its own way there, or a goal it can't stand at,
    // leave it to be planned as any other way.
    PlanRequest near = q;
    near.goals = {{.pose = {{40, -20}, 0.0f}}};
    CHECK(planByLanes(g, near, 12.0f).state == PlanState::Pending);
    PlanRequest blocked = q;
    blocked.map = Costmap::build({{.centre = {220.0f, 180.0f, 1.0f},
                                   .entity = 7,
                                   .half = {3.0f, 3.0f, 1.0f},
                                   .top = 2.0f}});
    const PlanResult none = planByLanes(g, blocked, 12.0f);
    CHECK(none.state == PlanState::Pending);
    CHECK(none.stats.lanesFailed);
  }

  TEST("a lane passing too near a collider: the trip leaves the lane round "
       "it with a Round window, no stretch it hands back touches anything, and "
       "planning it again never gives the blocked way")
  {
    LaneGraph g;
    const int a = g.addNode({0, 0});
    const int b = g.addNode({200, 0});
    const int c = g.addNode({200, 200});
    road(g, a, b, 1.5f);
    road(g, b, c, 1.5f);
    LaneTripRequest q;
    q.plan.vehicle = truck();
    // A tree beside the lane going east, its trunk 0.1 m into the rig's side
    // as the rig drives the lane's line.
    q.plan.map = Costmap::build({{.centre = {100.0f, 3.2f, 2.0f},
                                  .entity = 38,
                                  .half = {0.5f, 0.5f, 2.0f},
                                  .top = 4.0f}});
    q.plan.from = {{10, -6}, 0.0f};
    q.plan.goals = {{.pose = {{206, 180}, 1.5708f}}};
    q.lanes.radius = 6.0f;
    q.lanes.lead = 1.6f * 6.0f + 4.0f;
    std::vector<float> starts;
    q.search = [&](const PlanRequest& r, LaneTripRequest::Window)
    {
      starts.push_back(r.startSpeed);
      return planNow(r);
    };
    // The lane line itself does touch it.
    const std::vector<Segment> straight{{1, 40.0f, 0.0f, 0.0f}};
    CHECK(touchesAlong(q.plan, {{80.0f, 1.5f}, 0.0f}, 0.0f, straight)
              .has_value());
    const auto trip = planLaneTrip(g, q);
    CHECK(trip.has_value());

    if (trip)
    {
      CHECK(trip->state == PlanState::Found);
      CHECK(trip->rounds >= 1);
      int rounds = 0;
      std::size_t window = 0;
      bool afterStretch = false;

      for (const LaneTrip::Part& part : trip->parts)
      {
        if (part.window)
        {
          // A window round the tree sets off at the straight lane's speed cut
          // to the truck's top speed when a stretch was driven up to it, and
          // from a stand when it follows another window.
          if (*part.window == LaneTripRequest::Window::Round)
          {
            ++rounds;
            // It goes round forward.
            CHECK(part.found.path.cusps() == 0);
            CHECK(window < starts.size() &&
                  starts[window] == (afterStretch ? 8.0f : 0.0f));
          }

          ++window;
          afterStretch = false;
          continue;
        }

        // Each stretch, checked as it's driven, is clear.
        CHECK(!touchesAlong(q.plan,
                            part.stretch.poses.front(),
                            0.0f,
                            stepsOf(part.stretch))
                   .has_value());
        afterStretch = true;
      }

      CHECK(rounds == trip->rounds);
      CHECK(window == starts.size());
      // The same again: the same trip, never the blocked way.
      const auto again = planLaneTrip(g, q);
      CHECK(again.has_value() && again->parts.size() == trip->parts.size() &&
            again->state == PlanState::Found);
      std::printf("  round the tree: %d round, %d stretches, windows %.0f ms\n",
                  trip->rounds,
                  trip->stretches,
                  trip->windowMs);
    }
  }

  TEST("a lane stretch should be driven fitted with clothoids: a lane drawn "
       "as a polygon round a circle is driven round the circle itself, its "
       "curvature steady, with no kinks at the polygon's corners")
  {
    // A lane round 120 degrees of a circle of 50 m, drawn with a point every
    // 6 degrees: a kink of 0.105 rad at each.
    constexpr float RADIUS = 50.0f;
    LaneGraph g;
    std::vector<glm::vec2> arc;

    for (int k = 0; k <= 20; ++k)
    {
      const float a = -0.5f * PI + static_cast<float>(k) * PI / 30.0f;
      arc.push_back(RADIUS * glm::vec2(std::cos(a), std::sin(a)));
    }

    const int a = g.addNode(arc.front());
    const int b = g.addNode(arc.back());
    g.addLane({a, b, arc, 10.0f, 1.0f, 0});
    LaneTripRequest q;
    q.plan.vehicle = truck();
    q.plan.from = {arc.front() + glm::vec2(-12.0f, -4.0f), 0.0f};
    q.plan.goals = {{.pose = {arc.back() + glm::vec2(-10.0f, 4.0f), PI}}};
    q.lanes.radius = 6.0f;
    q.lanes.lead = 10.0f;
    const auto trip = planLaneTrip(g, q);
    CHECK(trip.has_value());

    if (trip)
    {
      CHECK(trip->state == PlanState::Found);
      CHECK(trip->stretches == 1);
      float offCircle = 0.0f;
      float offCurvature = 0.0f;
      float mostTurn = 0.0f;

      for (const LaneTrip::Part& part : trip->parts)
      {
        const LaneTrip::Stretch& s = part.stretch;

        for (std::size_t k = 0; k < s.poses.size(); ++k)
        {
          offCircle = std::max(
              offCircle, std::abs(glm::length(s.poses[k].position) - RADIUS));
          offCurvature =
              std::max(offCurvature, std::abs(s.curvature[k] - 1.0f / RADIUS));

          if (k > 0)
            mostTurn =
                std::max(mostTurn,
                         std::abs(sfs::math::wrapAngle(
                             s.poses[k].heading - s.poses[k - 1].heading)));
        }
      }

      // On the circle to a centimetre, and as curved as it everywhere; each
      // half-metre step turns the circle's own 0.01 rad, never a corner's.
      CHECK(offCircle < 0.01f);
      CHECK(offCurvature < 0.02f / RADIUS);
      CHECK(mostTurn < 0.011f);
      std::printf("  round the circle: %.4f m off it, %.5f 1/m off its "
                  "curvature, %.4f rad the most a step turns\n",
                  offCircle,
                  offCurvature,
                  mostTurn);
    }
  }

  TEST("beside() should find each lane near a point once, at its nearest "
       "spot, its side by the way it's driven, and laneUnder() the lane "
       "whose strip it's in")
  {
    LaneGraph g;
    const int a = g.addNode({0, 0});
    const int b = g.addNode({100, 0});
    road(g, a, b, 1.75f);
    std::array<LaneGraph::Beside, 8> near;
    const std::size_t count = g.beside({50.0f, 1.0f}, 10.0f, near);
    CHECK(count == 2u);

    for (std::size_t k = 0; k < count; ++k)
    {
      const bool east = near[k].lane == 0;
      CHECK(std::abs(near[k].distance - (east ? 0.75f : 2.75f)) < 1e-4f);
      CHECK(std::abs(near[k].across - (east ? -0.75f : -2.75f)) < 1e-4f);
      CHECK(std::abs(near[k].along - (east ? 50.0f : 50.0f)) < 1e-3f);
    }

    CHECK(g.laneUnder({50.0f, 1.0f}) == 0);
    CHECK(g.laneUnder({50.0f, -1.0f}) == 1);
    CHECK(g.laneUnder({50.0f, 5.0f}) == -1);
    CHECK(g.widest() == 3.5f);
  }

  TEST("a lane cost layer should price its own lane cheapest, the lane "
       "beside it going the other way dearer toward it, the verge dearer "
       "than open ground, and a crossing all its cheapest lane")
  {
    auto g = std::make_shared<LaneGraph>();
    const int a = g->addNode({0, 0});
    const int b = g->addNode({100, 0});
    road(*g, a, b, 1.75f);
    const LaneCost::Prices prices;
    const LaneCost lanes(g, 5.0f, 20.0f, prices);
    const auto at = [&](float x, float y, float heading) {
      return lanes.factor({{x, y}, heading}, 0);
    };

    CHECK(std::abs(at(50.0f, 1.75f, 0.0f) - 0.5f) < 1e-4f);
    CHECK(std::abs(at(50.0f, 0.0f, 0.0f) - 0.62f) < 1e-4f);
    CHECK(std::abs(at(50.0f, -1.75f, 0.0f) - 0.74f) < 1e-4f);
    CHECK(std::abs(at(50.0f, -1.75f, PI) - 0.5f) < 1e-4f);
    CHECK(std::abs(at(50.0f, 5.0f, 0.0f) - 1.3f) < 1e-4f);
    CHECK(at(50.0f, 10.0f, 0.0f) == 1.0f);
    CHECK(lanes.floor() == 0.5f);

    // A quicker road crossing it: where both are under it, it's the
    // crossing road's lane price, whichever way it faces.
    const int c = g->addNode({50, -50});
    const int d = g->addNode({50, 50});
    road(*g, c, d, 1.75f, 20.0f);
    const LaneCost crossed(g, 5.0f, 20.0f, prices);
    CHECK(std::abs(crossed.factor({{50.0f, 1.0f}, 0.0f}, 0) - 0.25f) < 1e-4f);
    CHECK(crossed.floor() == 0.25f);

    // Just off the crossing road, in the other lane: its own lane and the
    // other are still those of the road it's on, not the crossing road's.
    CHECK(std::abs(crossed.factor({{54.0f, -1.75f}, 0.0f}, 0) - 0.74f) < 1e-4f);

    // Its raster never bounds a cell above what a pose in it pays.
    std::vector<float> bounds;
    const glm::vec2 origin{0.0f, -20.0f};
    crossed.raster(origin, 0.5f, 200, 80, 0, bounds);
    uint32_t seed = 3u;
    const auto next = [&seed]
    {
      seed = seed * 1664525u + 1013904223u;
      return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };
    int over = 0;

    for (int k = 0; k < 5000; ++k)
    {
      const Pose2 p{
          {100.0f * next(), -20.0f + 40.0f * next()}, TWO_PI * next()};
      const glm::ivec2 cell(glm::floor((p.position - origin) / 0.5f));
      const float bound =
          bounds[static_cast<std::size_t>(cell.y * 200 + cell.x)];

      if (bound > crossed.factor(p, 0) + 1e-6f)
        ++over;
    }

    CHECK(over == 0);
  }

  return testing::report("laneGraphTests");
}
