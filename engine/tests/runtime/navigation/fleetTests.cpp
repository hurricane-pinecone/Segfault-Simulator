#include "../../testHarness.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/vehicle/follower.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs::nav;

namespace
{
/**
 * Nowhere to wait in a rectangle, such as a gateway and the room in front of
 * it.
 */
class NoWaitIn : public CostLayer
{
public:
  /**
   * A cost layer with nowhere to wait in a rectangle.
   * @param r The rectangle.
   */
  explicit NoWaitIn(Rect r) : m_zone(r) {}

  float factor(Pose2, int) const override { return 1.0f; }

  bool noWait(glm::vec2 p) const override { return m_zone.contains(p); }

private:
  Rect m_zone;
};

/**
 * A registry for a test's agents: entities 0 to 7, each with a
 * NavAgentComponent, so the ids tests use are ready to add.
 */
struct AgentEntities
{
  AgentEntities()
  {
    for (int i = 0; i < 8; ++i)
      registry.createEntity().addComponent<sfs::NavAgentComponent>();

    registry.flushEntities();
  }

  /** The agents' registry. */
  sfs::Registry registry;
};

/**
 * A fleet over a registry of its own, with reads of its agents' states as a
 * test asks them.
 */
class TestFleet : private AgentEntities, public Fleet
{
public:
  explicit TestFleet(Fleet::Settings settings,
                     std::shared_ptr<PlanScheduler> scheduler = nullptr)
      : Fleet(registry, settings, std::move(scheduler))
  {
  }

  float along(AgentId id) const { return stateOf(id).along(); }

  std::vector<sfs::nav::Hit> blockers(AgentId id) const
  {
    return stateOf(id).blockers;
  }

  void cooperate(AgentId a, AgentId b, bool on)
  {
    const sfs::Entity x = registry.getEntity(a);
    const sfs::Entity y = registry.getEntity(b);

    if (on)
      x.addRelation<sfs::NavPairedWith>(y);
    else
      x.removeRelation<sfs::NavPairedWith>();
  }

  AgentCounters counters(AgentId id) const { return stateOf(id).counters; }

  std::vector<Footprint> footprint(AgentId id) const
  {
    return has(id) ? stateOf(id).footprint() : std::vector<Footprint>{};
  }

  std::vector<AgentGoal> goals(AgentId id) const { return stateOf(id).goals; }

  bool handDriven(AgentId id) const { return stateOf(id).handDriven(); }

  float hitch(AgentId id) const { return stateOf(id).hitchNow(); }

  std::vector<AgentId> ids()
  {
    std::vector<AgentId> out;

    for (const sfs::Entity& entity :
         registry.query<sfs::With<sfs::NavAgentState>>())
      out.push_back(entity.getId());

    return out;
  }

  const AgentPath* path(AgentId id) const { return stateOf(id).path(); }

  bool planningAhead(AgentId id) const
  {
    return stateOf(id).aheadJob != nullptr;
  }

  Pose2 pose(AgentId id) const { return stateOf(id).where(); }

  void setPriority(AgentId id, int priority)
  {
    registry.getEntity(id).getComponent<sfs::NavAgentComponent>()->priority =
        priority;
  }

  void setSpeedCap(AgentId id, float cap)
  {
    registry.getEntity(id).getComponent<sfs::NavAgentComponent>()->speedCap =
        cap;
  }

  const AgentSpec* spec(AgentId id) const
  {
    return has(id) ? &stateOf(id).spec : nullptr;
  }

  float speed(AgentId id) const { return stateOf(id).speed(); }

  float speedCap(AgentId id) const
  {
    return std::max(const_cast<sfs::Registry&>(registry)
                        .getEntity(id)
                        .getComponent<const sfs::NavAgentComponent>()
                        ->speedCap,
                    0.0f);
  }

  AgentStatus state(AgentId id) const
  {
    return has(id) ? stateOf(id).status : AgentStatus::Idle;
  }

  std::vector<Event> takeEvents()
  {
    std::vector<Event> out;
    Fleet::takeEvents(out);
    return out;
  }

  std::optional<Pose2> towedPose(AgentId id) const
  {
    return stateOf(id).towedPose();
  }

private:
  const sfs::NavAgentState& stateOf(AgentId id) const
  {
    return *const_cast<sfs::Registry&>(registry)
                .getEntity(id)
                .getComponent<const sfs::NavAgentState>();
  }
};

/**
 * A car: 4.6 x 1.9 m, its rear axle 1 m from its back.
 * @return Its spec.
 */
AgentSpec car()
{
  AgentSpec s;
  s.boxes = {{.back = -1.0f, .front = 3.6f, .half = 0.95f, .top = 1.6f}};
  s.minRadius = 5.0f;
  s.wheelbase = 2.7f;
  s.steerRate = 1.4f;
  s.topSpeed = 6.0f;
  return s;
}

/**
 * A wall 2 m tall over a rectangle.
 * @param lo The rectangle's lowest corner.
 * @param hi Its highest corner.
 * @param id The entity it belongs to.
 * @return The wall.
 */
Shape wall(glm::vec2 lo, glm::vec2 hi, uint64_t id)
{
  return {.bottom = 0.0f,
          .centre = glm::vec3(0.5f * (lo + hi), 1.0f),
          .entity = id,
          .half = glm::vec3(0.5f * (hi - lo), 1.0f),
          .kind = ShapeKind::Box,
          .top = 2.0f};
}

/**
 * The least distance from footprints to solids at any height, their outlines
 * looked at every 5 cm, exactly.
 * @param feet The footprints.
 * @param solids The solids.
 * @return Metres.
 */
float gapOf(const std::vector<Footprint>& feet, std::span<const Shape> solids)
{
  float least = std::numeric_limits<float>::infinity();
  const auto gapAt = [&](glm::vec2 at)
  {
    float gap = std::numeric_limits<float>::infinity();

    // Each wall stands upright, so its distance at its middle's height is
    // its outline's on the ground.
    for (const Shape& s : solids)
      gap = std::min(gap, distanceTo(obbOf(s), glm::vec3(at, s.centre.z)));

    return gap;
  };

  for (const Footprint& p : feet)
  {
    const glm::vec2 f = sfs::math::directionOf(p.heading);
    const glm::vec2 l = sfs::math::leftOf(f);
    const glm::vec2 corners[] = {
        -p.half, {p.half.x, -p.half.y}, p.half, {-p.half.x, p.half.y}};

    for (int e = 0; e < 4; ++e)
    {
      const glm::vec2 a = corners[e];
      const glm::vec2 b = corners[(e + 1) % 4];
      const int n = static_cast<int>(std::ceil(glm::length(b - a) / 0.05f));

      for (int k = 0; k <= n; ++k)
      {
        const glm::vec2 o = a + (b - a) * (static_cast<float>(k) / n);
        least = std::min(least, gapAt(p.centre + f * o.x + l * o.y));
      }
    }
  }

  return least;
}

/**
 * Settings for a fleet with no scheduler, its plans run in update(), the same
 * every run.
 * @return The settings.
 */
Fleet::Settings deterministic() { return Fleet::Settings{}; }

/**
 * Whether two agents' boxes touch.
 * @param f The fleet.
 * @param a One agent.
 * @param b The other.
 * @return True when they touch.
 */
bool touching(const TestFleet& f, AgentId a, AgentId b)
{
  for (const Footprint& p : f.footprint(a))
    for (const Footprint& q : f.footprint(b))
      if (footprintsMeet(p, q))
        return true;

  return false;
}

/**
 * Runs a fleet till every agent has arrived or is blocked, or `seconds` pass.
 * @param f The fleet.
 * @param seconds The most seconds it runs.
 * @param events Where its events go; null to drop them.
 * @return Frames where any two agents touch.
 */
int run(TestFleet& f,
        float seconds,
        std::vector<Fleet::Event>* events = nullptr)
{
  int touches = 0;
  const std::vector<AgentId> ids = f.ids();

  for (float t = 0.0f; t < seconds; t += 1.0f / 30.0f)
  {
    f.update(1.0 / 30.0);

    for (Fleet::Event& e : f.takeEvents())
      if (events)
        events->push_back(std::move(e));

    bool all = true;

    for (std::size_t i = 0; i < ids.size(); ++i)
    {
      const AgentStatus st = f.state(ids[i]);
      all = all && (st == AgentStatus::Arrived || st == AgentStatus::Blocked);

      for (std::size_t j = i + 1; j < ids.size(); ++j)
        touches += touching(f, ids[i], ids[j]);
    }

    if (all)
      break;
  }

  return touches;
}

/**
 * A straight path a game made along x, profiled for a car.
 * @param x0 Where it starts along x.
 * @param x1 Where it ends.
 * @param y Its line.
 * @return The path.
 */
std::shared_ptr<const AgentPath> straightPath(float x0, float x1, float y)
{
  vehicle::VehiclePath p;

  for (float x = x0; x <= x1 + 1.0e-4f; x += 0.1f)
  {
    vehicle::PathPoint q;
    q.s = x - x0;
    q.pose = {{x, y}, 0.0f};
    p.points.push_back(q);
  }

  p.start = p.points.front().pose;
  vehicle::profile(p, vehicle::modelOf(car()));
  return std::make_shared<vehicle::VehicleAgentPath>(std::move(p));
}

/**
 * A straight path a game made, profiled for a car.
 * @param from Where it starts.
 * @param heading Radians it heads along.
 * @param length Its length in metres.
 * @return The path.
 */
std::shared_ptr<const AgentPath>
linePath(glm::vec2 from, float heading, float length)
{
  vehicle::VehiclePath p;
  const glm::vec2 dir = sfs::math::directionOf(heading);

  for (float s = 0.0f; s <= length + 1.0e-4f; s += 0.1f)
  {
    vehicle::PathPoint q;
    q.s = s;
    q.pose = {from + dir * s, heading};
    p.points.push_back(q);
  }

  p.start = p.points.front().pose;
  vehicle::profile(p, vehicle::modelOf(car()));
  return std::make_shared<vehicle::VehicleAgentPath>(std::move(p));
}

/**
 * The rest of a game's path as a fresh stretch: a game hands its route over a
 * stretch at a time, each a new path.
 * @param path The path.
 * @param spec The spec it's profiled for.
 * @param s Metres along it the rest starts.
 * @param speed The speed it's driven at there, in m/s.
 * @return The rest; null when it isn't a vehicle's path or too little is
 *   left.
 */
std::shared_ptr<const AgentPath>
restOf(const AgentPath& path, const AgentSpec& spec, float s, float speed)
{
  const auto* v = dynamic_cast<const vehicle::VehicleAgentPath*>(&path);

  if (!v)
    return nullptr;

  vehicle::VehiclePath p;

  for (const vehicle::PathPoint& q : v->path.points)
    if (q.s >= s - 1.0e-4f)
    {
      vehicle::PathPoint r = q;
      r.s -= s;
      p.points.push_back(r);
    }

  if (p.points.size() < 2)
    return nullptr;

  p.start = p.points.front().pose;
  p.startHitch = p.points.front().hitch;
  vehicle::profile(p,
                   vehicle::modelOf(spec),
                   std::numeric_limits<float>::infinity(),
                   std::abs(speed));
  return std::make_shared<vehicle::VehicleAgentPath>(std::move(p));
}

/**
 * A game's path: straight, a turn, then straight again.
 * @param spec The spec it's profiled for.
 * @param from Where it starts.
 * @param heading Radians it heads along at its start.
 * @param first Metres straight first, backing up when below 0.
 * @param radius The turn's radius in metres.
 * @param angle The turn in radians, positive to the left.
 * @param then Metres straight after the turn.
 * @return The path.
 */
std::shared_ptr<const AgentPath> turnPath(const AgentSpec& spec,
                                          glm::vec2 from,
                                          float heading,
                                          float first,
                                          float radius,
                                          float angle,
                                          float then)
{
  vehicle::VehiclePath p;
  glm::vec2 at = from;
  float h = heading;
  float s = 0.0f;
  const float step = 0.1f;
  const int gear = first < 0.0f ? -1 : 1;
  first = std::abs(first);
  const auto put = [&](float curvature)
  {
    vehicle::PathPoint q;
    q.s = s;
    q.pose = {at, h};
    q.curvature = curvature;
    q.gear = gear;
    p.points.push_back(q);
  };
  put(0.0f);
  const float turn = std::abs(angle) * radius;
  const float k = (angle < 0.0f ? -1.0f : 1.0f) / radius;

  for (float d = step; d <= first + turn + then + 1.0e-4f; d += step)
  {
    const bool turning = d > first && d <= first + turn;

    if (turning)
      h += k * step;

    at += float(gear) * step * sfs::math::directionOf(h);
    s += step;
    put(turning ? k : 0.0f);
  }

  p.start = p.points.front().pose;
  vehicle::profile(p, vehicle::modelOf(spec));
  return std::make_shared<vehicle::VehicleAgentPath>(std::move(p));
}

/**
 * A towing rig: a 5 m truck and a trailer on a 4.4 m drawbar, slow to brake at
 * 0.85 m/s^2 for its 10.5 m/s top speed.
 * @return Its spec.
 */
AgentSpec rig()
{
  AgentSpec s;
  s.boxes = {{.back = -1.1f, .front = 3.86f, .half = 1.31f, .top = 3.56f}};
  s.trailer = Towed{};
  s.trailer->hitchBehind = 1.1f;
  s.trailer->drawbar = 4.4f;
  s.trailer->boxes = {
      {.back = -2.7f, .front = 3.73f, .half = 1.24f, .top = 2.21f}};
  s.minRadius = 6.0f;
  s.wheelbase = 2.62f;
  s.topSpeed = 10.5f;
  s.accel = 1.0f;
  s.brake = 0.85f;
  return s;
}

/**
 * A road a game laid along x: its top speed, then slow from a point on, as for
 * a slow way off it.
 * @param spec The spec it's profiled for.
 * @param x0 Where it starts along x.
 * @param x1 Where it ends.
 * @param slowFrom Where along x it slows.
 * @param slow The speed from there on, in m/s.
 * @return The path.
 */
std::shared_ptr<const AgentPath>
road(const AgentSpec& spec, float x0, float x1, float slowFrom, float slow)
{
  vehicle::VehiclePath p;
  std::vector<float> limits;

  for (float x = x0; x <= x1 + 1.0e-4f; x += 0.1f)
  {
    vehicle::PathPoint q;
    q.s = x - x0;
    q.pose = {{x, 0.0f}, 0.0f};
    p.points.push_back(q);
    limits.push_back(x >= slowFrom ? slow : 1.0e9f);
  }

  p.start = p.points.front().pose;
  vehicle::profile(p,
                   vehicle::modelOf(spec),
                   std::numeric_limits<float>::infinity(),
                   0.0f,
                   &limits);
  return std::make_shared<vehicle::VehicleAgentPath>(std::move(p));
}

/**
 * The least gap between two agents' boxes.
 * @param f The fleet.
 * @param a One agent.
 * @param b The other.
 * @return Metres; 0 when they touch.
 */
float gapBetween(const TestFleet& f, AgentId a, AgentId b)
{
  float lo = 0.0f;
  float hi = 50.0f;

  for (int i = 0; i < 24; ++i)
  {
    const float m = 0.5f * (lo + hi);
    bool near = false;

    for (const Footprint& p : f.footprint(a))
      for (const Footprint& q : f.footprint(b))
        near = near || footprintsMeet(p, q, m);

    (near ? hi : lo) = m;
  }

  return lo;
}
} // namespace

int main()
{
  // The kinds a fleet's scene has, as NavigationSystem keeps them.
  PlanningState kinds;
  vehicle::addKind(kinds);

  TEST("the vehicle kind should be registered, and unknown kinds refused")
  {
    CHECK(kinds.kinds().find("vehicle") != nullptr);
    TestFleet f(deterministic());
    AgentSpec walker = car();
    walker.kind = "walker";
    CHECK(!f.add(1, walker, {}));
    CHECK(f.add(2, car(), {}));
  }

  TEST("the vehicle kind should hand a plan's held start on, so a plan from "
       "a stand a little further in keeps the first one's depth, and add its "
       "footprint to a list kept")
  {
    const std::shared_ptr<const AgentKind> kind = kinds.kinds().find("vehicle");
    CHECK(kind != nullptr);

    if (kind)
    {
      // The car's nose is 3.6 m ahead: it stands 1 cm into the wall.
      PlanAsk ask;
      ask.from = {{0.0f, 0.0f}, 0.0f};
      ask.goals = {{.pose = {{-10.0f, 0.0f}, 0.0f}}};
      ask.world = {.map = Costmap::build(std::vector<Shape>{
                       wall({3.59f, -3.0f}, {3.89f, 3.0f}, 1)})};
      const AgentPlan first = kind->plan(car(), ask, {});
      CHECK(first.state == PlanState::Found);
      CHECK(first.startIn != nullptr);
      ask.from.position.x += 0.0005f;
      const AgentPlan loose = kind->plan(car(), ask, {});
      ask.startIn = first.startIn;
      const AgentPlan held = kind->plan(car(), ask, {});
      CHECK(held.state == PlanState::Found);

      if (first.startIn && loose.startIn && held.startIn &&
          !first.startIn->empty() && !loose.startIn->empty() &&
          !held.startIn->empty())
      {
        CHECK(loose.startIn->front().depth > first.startIn->front().depth);
        CHECK(held.startIn->front().depth == first.startIn->front().depth);
      }

      std::vector<Footprint> kept;
      kind->footprintInto(car(), ask.from, 0.0f, kept);
      kind->footprintInto(car(), ask.from, 0.0f, kept);
      CHECK(kept.size() == 2u);
      CHECK(kind->footprint(car(), ask.from, 0.0f).size() == 1u);
    }
  }

  TEST("one agent should plan, drive and arrive at its goal")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({10.0f, -3.0f}, {11.0f, 3.0f}, 7)})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{22.0f, 0.0f}, 0.0f}});
    std::vector<Fleet::Event> events;
    run(f, 60.0f, &events);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(glm::length(f.pose(1).position - glm::vec2(22.0f, 0.0f)) < 0.05f);
    CHECK(!events.empty() && events.back().kind == AgentEvent::Kind::Arrived);
    CHECK(f.counters(1).plans == 1);
  }

  TEST("an agent whose search runs out of its budget should say so once, "
       "never that it's blocked, and stand")
  {
    Fleet::Settings settings = deterministic();
    settings.nodeBudget = 1;
    settings.budgetCap = 1;
    settings.mostDoublings = 0;
    TestFleet f(settings);
    // A deep dead end it stands nose in, too narrow to turn round in, so no
    // single curve gets it out.
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({5.0f, -3.0f}, {6.0f, 3.0f}, 7),
                    wall({-25.0f, 2.0f}, {6.0f, 3.0f}, 8),
                    wall({-25.0f, -3.0f}, {6.0f, -2.0f}, 9)})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{22.0f, 0.0f}, 0.0f}});
    std::vector<Fleet::Event> events;
    run(f, 10.0f, &events);
    const auto heard = [&events](AgentEvent::Kind kind)
    {
      return std::count_if(events.begin(),
                           events.end(),
                           [kind](const Fleet::Event& e)
                           { return e.kind == kind; });
    };
    CHECK(heard(AgentEvent::Kind::GaveUp) == 1);
    CHECK(heard(AgentEvent::Kind::Blocked) == 0);
    CHECK(glm::length(f.pose(1).position) < 0.05f);
  }

  TEST("an agent shut in a pen should be reported blocked, with blockers")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({20.0f, -6.0f}, {21.0f, 6.0f}, 1),
                    wall({33.0f, -6.0f}, {34.0f, 6.0f}, 2),
                    wall({20.0f, -7.0f}, {34.0f, -6.0f}, 3),
                    wall({20.0f, 6.0f}, {34.0f, 7.0f}, 4)})});
    f.add(1, car(), {{25.0f, 0.0f}, 0.0f});
    std::vector<Fleet::Event> events;
    f.requestGoal(1, {.pose = {{0.0f, 0.0f}, 0.0f}});
    run(f, 30.0f, &events);
    CHECK(f.state(1) == AgentStatus::Blocked);
    CHECK(!f.blockers(1).empty());
  }

  TEST("the stand-here query should count another agent standing about only "
       "when asked to, and the scene's solids either way")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({30.0f, -3.0f}, {31.0f, 3.0f}, 9)})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    // Standing with nothing to do: a solid to the others' plans.
    f.add(2, car(), {{12.0f, 0.0f}, 0.0f});
    CHECK(f.solid(2));
    StandAsk ask;
    const Pose2 onOther{{13.0f, 0.5f}, 0.0f};
    const Pose2 onWall{{28.0f, 0.0f}, 0.0f};
    CHECK(f.standHit(1, onOther, ask).has_value());
    CHECK(f.standHit(1, onWall, ask).has_value());
    // Where it stands itself, and open ground, are clear.
    CHECK(!f.standHit(1, f.pose(1), ask).has_value());
    CHECK(!f.standHit(1, {{0.0f, 10.0f}, 0.0f}, ask).has_value());
    // The check made once to ask on any thread says the same.
    const StandCheck withOthers = f.standCheck(1, ask);
    CHECK(!withOthers(onOther));
    CHECK(withOthers({{0.0f, 10.0f}, 0.0f}));

    // Without the others, as a look ahead along its way asks: only the wall.
    ask.others = false;
    CHECK(!f.standHit(1, onOther, ask).has_value());
    const std::optional<Hit> wallHit = f.standHit(1, onWall, ask);
    CHECK(wallHit.has_value() && wallHit->id == 9u);
    const StandCheck alone = f.standCheck(1, ask);
    CHECK(alone(onOther));
    CHECK(!alone(onWall));
    // No such agent: nothing touched, every pose clear.
    CHECK(!f.standHit(7, onWall, ask).has_value());
    CHECK(f.standCheck(7, ask)(onWall));
  }

  TEST("crossing a working machine's way: the other keeps out of its "
       "reservation, the working one never stops")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{-20.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{0.0f, -16.0f}, PI / 2});
    f.setPriority(2, 5);
    f.requestGoal(1, {.pose = {{25.0f, 0.0f}, 0.0f}});
    f.requestGoal(2, {.pose = {{0.0f, 25.0f}, PI / 2}});
    const int touches = run(f, 90.0f);
    CHECK(touches == 0);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);
    CHECK(f.counters(2).heldSeconds == 0.0f);
    CHECK(f.counters(2).replans == 0);
  }

  TEST("head-on in a lane with a bay: the lower one waits in the bay, "
       "nobody touches, both arrive, at most one wait spot each")
  {
    // A lane 4.4 m wide along x, a bay 10 m long opening off it at y > 2.2.
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(
                    std::vector<Shape>{wall({-40.0f, -3.2f}, {40.0f, -2.2f}, 1),
                                       wall({-40.0f, 2.2f}, {-5.0f, 3.2f}, 2),
                                       wall({5.0f, 2.2f}, {40.0f, 3.2f}, 3),
                                       wall({-5.0f, 9.0f}, {5.0f, 10.0f}, 4),
                                       wall({-6.0f, 2.2f}, {-5.0f, 10.0f}, 5),
                                       wall({5.0f, 2.2f}, {6.0f, 10.0f}, 6)})});
    f.add(1, car(), {{-30.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{30.0f, 0.0f}, PI});
    f.requestGoal(1, {.pose = {{30.0f, 0.0f}, 0.0f}});
    f.requestGoal(2, {.pose = {{-30.0f, 0.0f}, PI}});
    const int touches = run(f, 200.0f);
    CHECK(touches == 0);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);

    // Sent to a wait spot at most once, and planned again for traffic at
    // most three times: the wait spot, its way on, and round the other where
    // it arrived.
    for (const AgentId id : {AgentId{1}, AgentId{2}})
    {
      CHECK(f.counters(id).waitSpots <= 1);
      CHECK(f.counters(id).replans <= 3);
    }

    // The higher one never is.
    CHECK(f.counters(1).waitSpots == 0);
  }

  TEST("a game's path should be held to its speed cap: 0 stands it, none "
       "lets it on to the end")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.setPath(1, straightPath(0.0f, 30.0f, 0.0f));
    f.setSpeedCap(1, 0.0f);

    for (int i = 0; i < 90; ++i)
      f.update(1.0 / 30.0);

    CHECK(f.along(1) < 0.2f);
    f.setSpeedCap(1, 2.0f);
    float fastest = 0.0f;

    for (int i = 0; i < 300; ++i)
    {
      f.update(1.0 / 30.0);
      fastest = std::max(fastest, std::abs(f.speed(1)));
    }

    CHECK(fastest <= 2.0f + 1.0e-3f);
    f.setSpeedCap(1, std::numeric_limits<float>::infinity());
    run(f, 60.0f);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.counters(1).plans == 0);
  }

  TEST("a game's path held by one parked on it should be handed back "
       "(NeedsPlan), the fleet planning nothing itself")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    // Parked on its way.
    f.add(2, car(), {{20.0f, 0.0f}, 0.0f});
    f.setPriority(2, 5);
    f.setPath(1, straightPath(0.0f, 40.0f, 0.0f));
    std::vector<Fleet::Event> events;

    for (int i = 0; i < 30 * 30; ++i)
    {
      f.update(1.0 / 30.0);

      for (Fleet::Event& e : f.takeEvents())
        events.push_back(std::move(e));
    }

    bool handedBack = false;

    for (const Fleet::Event& e : events)
      handedBack = handedBack || (e.kind == AgentEvent::Kind::NeedsPlan &&
                                  e.agent == 1 && e.other == 2);

    CHECK(handedBack);
    CHECK(f.counters(1).plans == 0);
    CHECK(!touching(f, 1, 2));
  }

  // One with nothing to do, parked, put away or idle, is a static solid from
  // the moment it stops, never traffic: no giving way to it, no waiting on
  // it.
  TEST("one standing with nothing to do on the only lane: the other plans "
       "round it at once, nobody gives way")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({-10.0f, 4.0f}, {50.0f, 5.0f}, 100),
                    wall({-10.0f, -5.0f}, {50.0f, -4.0f}, 101)})});
    // Parked over half the lane; its priority never counts.
    f.add(2, car(), {{15.0f, -2.0f}, 0.0f});
    f.setPriority(2, 5);
    CHECK(f.solid(2));
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{35.0f, 0.0f}, 0.0f}});
    std::vector<Fleet::Event> events;
    const int touches = run(f, 60.0f, &events);
    int yielding = 0;

    for (const Fleet::Event& e : events)
      yielding += e.kind == AgentEvent::Kind::Yielding;

    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(yielding == 0);
    CHECK(f.counters(1).heldSeconds == 0.0f);
    // Round it in its first plan.
    CHECK(f.counters(1).replans == 0);
    CHECK(touches == 0);
    // Arrived, with nothing to do: a solid at once.
    CHECK(f.solid(1));
  }

  TEST("a game's path through one that has stopped with nothing to do: "
       "handed back at once (NeedsPlan), no giving way, stood short of it")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{20.0f, 0.0f}, 0.0f});
    f.setPath(1, straightPath(0.0f, 40.0f, 0.0f));
    // A path to drive: traffic.
    CHECK(!f.solid(1));
    std::vector<Fleet::Event> events;
    int frames = 0;
    bool handedBack = false;

    for (; frames < 30 * 30 && !handedBack; ++frames)
    {
      f.update(1.0 / 30.0);

      for (Fleet::Event& e : f.takeEvents())
      {
        handedBack = handedBack || (e.kind == AgentEvent::Kind::NeedsPlan &&
                                    e.agent == 1 && e.other == 2);
        events.push_back(std::move(e));
      }

      CHECK(!touching(f, 1, 2));
    }

    int yielding = 0;

    for (const Fleet::Event& e : events)
      yielding += e.kind == AgentEvent::Kind::Yielding;

    CHECK(handedBack);
    CHECK(yielding == 0);
    // Braked to a stand, never waited on.
    CHECK(frames < 30 * 10);
    CHECK(f.counters(1).heldSeconds == 0.0f);
    // Stood for its game's plan: not idle.
    CHECK(!f.solid(1));
  }

  TEST("one its game is planning a way for is about to move: never a solid "
       "meanwhile, a solid again once it isn't")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{8.0f, 0.0f}, 0.0f});
    // Its game holds it while it plans.
    f.setSpeedCap(1, 0.0f);
    f.update(1.0 / 30.0);
    CHECK(f.solid(1));
    f.setPlanning(1, true);

    for (int frame = 0; frame < 30 * 5; ++frame)
      // Stood past parkedAfter.
      f.update(1.0 / 30.0);

    CHECK(!f.solid(1));
    f.setPlanning(1, false);
    f.update(1.0 / 30.0);
    CHECK(f.solid(1));
  }

  // Mutual hold: the one giving way stands on the other's way still holding
  // its path, held by its game with a speed cap of 0 so it neither clears out
  // nor goes on, and the one with the right of way waits for its body. Never
  // both hold: once it has stood parkedAfter, the one with the right of way
  // plans round it, or, driving a game's path, hands it back to plan.
  TEST("a pair waiting on each other (the one giving way held on the other's "
       "way, its path kept): the one with the right of way plans round it")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    // Across 2's way.
    f.add(1, car(), {{0.0f, -1.8f}, PI / 2});
    f.setPath(1, linePath({0.0f, -1.8f}, PI / 2, 25.0f));
    f.setSpeedCap(1, 0.0f);
    f.add(2, car(), {{-30.0f, 0.0f}, 0.0f});
    f.setPriority(2, 5);
    f.requestGoal(2, {.pose = {{30.0f, 0.0f}, 0.0f}});
    int touches = 0;

    for (int i = 0; i < 30 * 90 && f.state(2) != AgentStatus::Arrived; ++i)
    {
      f.update(1.0 / 30.0);
      f.takeEvents();
      touches += touching(f, 1, 2);
    }

    CHECK(f.state(2) == AgentStatus::Arrived);
    CHECK(f.counters(2).roundSolid >= 1);
    CHECK(touches == 0);
  }

  TEST("a pair waiting on each other, the one with the right of way on a "
       "game's path: it's handed back (NeedsPlan), never left waiting")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, -1.8f}, PI / 2});
    f.setPath(1, linePath({0.0f, -1.8f}, PI / 2, 25.0f));
    f.setSpeedCap(1, 0.0f);
    f.add(2, car(), {{-30.0f, 0.0f}, 0.0f});
    f.setPriority(2, 5);
    f.setPath(2, straightPath(-30.0f, 30.0f, 0.0f));
    bool handedBack = false;

    for (int i = 0; i < 30 * 60 && !handedBack; ++i)
    {
      f.update(1.0 / 30.0);

      for (const Fleet::Event& e : f.takeEvents())
        handedBack = handedBack || (e.kind == AgentEvent::Kind::NeedsPlan &&
                                    e.agent == 2 && e.other == 1);
    }

    CHECK(handedBack);
    CHECK(!touching(f, 1, 2));
  }

  // Two machines on their games' paths, both heading for the same ground,
  // one with a wide bucket on its front: each new stretch a game hands over
  // is a new claim, and either may be handed back with NeedsPlan and planned
  // again from where it stands. However often the right of way changes
  // hands, they never close in on each other.
  TEST("two game-led machines giving way to each other (fresh stretches, "
       "handed back and planned again) never touch, a front bucket too")
  {
    for (int variant = 0; variant < 6; ++variant)
    {
      TestFleet f(deterministic());
      f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
      AgentSpec loader = car();
      loader.boxes.push_back({.back = 3.6f,
                              .bottom = 0.6f,
                              .front = 4.8f,
                              .half = 2.0f,
                              .top = 1.6f});
      f.add(1, loader, {{-25.0f, 0.0f}, 0.0f});
      f.add(2, car(), {{0.0f, -22.0f + 1.5f * variant}, PI / 2});
      const std::map<AgentId, AgentGoal> goals{
          {1, {.pose = {{25.0f, 0.0f}, 0.0f}}},
          {2, {.pose = {{0.0f, 22.0f}, PI / 2}}}};
      f.setPath(1, straightPath(-25.0f, 25.0f, 0.0f));
      f.setPath(
          2,
          linePath(
              {0.0f, -22.0f + 1.5f * variant}, PI / 2, 44.0f - 1.5f * variant));
      float least = 1.0e9f;
      float every = 0.0f;
      bool arrived1 = false;
      bool arrived2 = false;

      for (int i = 0; i < 30 * 120 && !(arrived1 && arrived2); ++i)
      {
        f.update(1.0 / 30.0);

        for (const Fleet::Event& e : f.takeEvents())
        {
          if (e.kind == AgentEvent::Kind::NeedsPlan)
          {
            PlanAsk ask;
            ask.from = f.pose(e.agent);
            ask.goals = {goals.at(e.agent)};
            const AgentPlan plan = f.planNow(e.agent, ask);

            if (plan.path)
              f.setPath(e.agent, plan.path);
          }

          if (e.kind == AgentEvent::Kind::Arrived)
            (e.agent == 1 ? arrived1 : arrived2) = true;
        }

        every += 1.0f / 30.0f;

        if (every >= 1.0f)
        {
          // A game handing its route over a stretch at a time.
          every = 0.0f;

          for (AgentId id : {AgentId(1), AgentId(2)})
            if (const AgentPath* p = f.path(id);
                p && f.state(id) == AgentStatus::Moving &&
                p->length() - f.along(id) > 2.0f)
              if (auto rest = restOf(*p, *f.spec(id), f.along(id), f.speed(id)))
                f.setPath(id, rest);
        }

        least = std::min(least, gapBetween(f, 1, 2));
      }

      CHECK(least > 0.0f);
      CHECK(arrived1 && arrived2);
    }
  }

  // A loader with a wide bucket stands waiting for its route; a truck's
  // game path runs along its way, just clear of the bucket's side, as the
  // planner passes one standing. The loader then sets off along its way with
  // the truck still beside it: it may pass the truck once it stands, but never
  // touching it, bucket included.
  TEST("one setting off beside another's body passes it without touching it, a "
       "front bucket too")
  {
    for (int variant = 0; variant < 4; ++variant)
    {
      TestFleet f(deterministic());
      f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
      AgentSpec loader = car();
      loader.boxes = {{.back = -6.38f,
                       .front = 2.34f,
                       .half = 1.76f,
                       .shift = 0.1f,
                       .top = 4.0f},
                      {.back = 2.09f,
                       .bottom = 0.6f,
                       .front = 4.78f,
                       .half = 3.17f,
                       .top = 1.6f}};
      AgentSpec truck = car();
      truck.boxes = {
          {.back = -1.0f, .front = 3.96f, .half = 1.31f, .top = 3.5f}};
      f.add(1, loader, {{7.8f, 28.3f}, 0.0f});
      // Its side is 2 to 5 cm off the bucket's side.
      const float y = 28.3f - 3.17f - 1.31f - 0.02f - 0.01f * variant;
      f.add(2, truck, {{-5.0f, y}, 0.0f});
      f.setPath(2, linePath({-5.0f, y}, 0.0f, 19.0f));
      float least = 1.0e9f;
      bool set = false;
      bool arrived1 = false;

      for (int i = 0; i < 30 * 90 && !arrived1; ++i)
      {
        f.update(1.0 / 30.0);

        for (const Fleet::Event& e : f.takeEvents())
          if (e.kind == AgentEvent::Kind::Arrived && e.agent == 1)
            arrived1 = true;

        if (!set && f.pose(2).position.x > 2.0f)
        {
          // Its route comes as the truck's front draws level.
          set = true;
          f.setPath(1, straightPath(7.8f, 40.0f, 28.3f));
        }

        if (set && std::abs(f.speed(1)) > 0.01f)
          least = std::min(least, gapBetween(f, 1, 2));
      }

      CHECK(least > 0.0f);
    }
  }

  // A kerb under its body but between its wheels doesn't lean a vehicle.
  TEST("a vehicle is leaned by the ground under its wheels, not its sides")
  {
    const auto kerb = std::make_shared<FunctionGround>(
        [](glm::vec2 at) { return at.y > 1.1f ? 0.18f : 0.0f; });
    const BoxBounds body{.back = -1.0f, .front = 4.0f, .half = 1.3f};
    const BoxBounds wheels{.back = 0.0f, .front = 2.6f, .half = 0.9f};
    CHECK(stanceOf({}, body, kerb.get()).roll > 0.05f);
    CHECK(stanceOf({}, wheels, kerb.get()).roll == 0.0f);
  }

  TEST("a stand check counting those on the move finds one that's about to "
       "come past")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{12.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{0.0f, 3.0f}, 0.0f});
    f.setPath(2, straightPath(0.0f, 30.0f, 3.0f));

    for (int i = 0; i < 15; ++i)
      f.update(1.0 / 30.0);

    // As it would stand made wide enough to reach over the other's way.
    AgentSpec wide = car();
    wide.boxes.front().half = 2.9f;
    StandAsk ask;
    ask.spec = wide;
    CHECK(!f.standHit(1, f.pose(1), ask).has_value());
    ask.moving = true;
    const std::optional<Hit> hit = f.standHit(1, f.pose(1), ask);
    CHECK(hit && hit->id == 2);
    ask.spec.reset();
    CHECK(!f.standHit(1, f.pose(1), ask).has_value());
  }

  // A tight curve sweeps a body's corners out between two places it's looked
  // at, more the further apart they are: one turning past a standing one has to
  // be looked at closely enough to see it.
  TEST("one turning past a standing one, at any distance off it, never "
       "touches it")
  {
    int touches = 0;

    for (int step = 0; step < 120; ++step)
    {
      TestFleet f(deterministic());
      f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
      AgentSpec truck = car();
      truck.boxes = {
          {.back = -1.0f, .front = 3.96f, .half = 1.31f, .top = 3.5f}};
      f.add(1, truck, {{0.0f, 0.0f}, 0.0f});
      f.setPath(
          1, turnPath(truck, {0.0f, 0.0f}, 0.0f, 1.0f, 5.0f, -3.0f, 4.0f));
      const Pose2 stood{{9.0f + 0.01f * static_cast<float>(step), -5.0f}, 1.6f};
      f.add(2, truck, stood);

      if (touching(f, 1, 2))
        continue;

      for (int i = 0; i < 30 * 12; ++i)
      {
        f.update(1.0 / 30.0);
        f.takeEvents();
        touches += touching(f, 1, 2);
      }
    }

    CHECK(touches == 0);
  }

  // A loader with a bucket on its front stands waiting for its route while a
  // truck's game path crosses in front of it; the route comes with the
  // truck's front in its way. The loader ranks higher but stands for the
  // truck's body, so it reserves only up to there: the truck, already in
  // front of it, carries on through, never stands in front of the bucket and
  // is never a solid there; the loader is never handed back to plan round it
  // and never stands for a reservation.
  TEST("a truck crossing in front of a bucket carries on through: the "
       "loader stands for its body only, nobody plans round anybody")
  {
    Fleet::Settings settings = deterministic();
    settings.parkedAfter = 0.05f;
    TestFleet f(settings);
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    AgentSpec loader = car();
    loader.boxes = {{.back = -6.38f,
                     .front = 2.34f,
                     .half = 1.76f,
                     .shift = 0.1f,
                     .top = 4.0f},
                    {.back = 1.92f,
                     .bottom = 0.25f,
                     .front = 4.96f,
                     .half = 3.17f,
                     .top = 2.97f}};
    AgentSpec truck = car();
    truck.boxes = {{.back = -1.0f, .front = 3.96f, .half = 1.31f, .top = 3.5f}};
    f.add(1, loader, {{7.8f, 28.3f}, 0.0f});
    // The loader goes about first.
    f.setPriority(1, 1);
    const glm::vec2 from{10.0f, 15.0f};
    const float heading = 1.05f;
    f.add(2, truck, {from, heading});
    f.setPath(2, linePath(from, heading, 26.0f));
    const std::map<AgentId, AgentGoal> goals{
        {1, {.pose = {{40.0f, 28.3f}, 0.0f}}},
        {2,
         {.pose = {from + 26.0f * sfs::math::directionOf(heading), heading}}}};
    bool set = false;
    bool arrived1 = false;
    bool arrived2 = false;
    bool solidWhileGiving = false;
    bool loaderHanded = false;
    int loaderYields = 0;
    int truckYields = 0;
    float least = 1.0e9f;

    for (int i = 0; i < 30 * 120 && !(arrived1 && arrived2); ++i)
    {
      f.update(1.0 / 30.0);

      for (const Fleet::Event& e : f.takeEvents())
      {
        if (e.kind == AgentEvent::Kind::NeedsPlan)
        {
          loaderHanded = loaderHanded || (e.agent == 1 && e.other == 2);
          PlanAsk ask;
          ask.from = f.pose(e.agent);
          ask.goals = {goals.at(e.agent)};
          const AgentPlan plan = f.planNow(e.agent, ask);

          if (plan.path)
            f.setPath(e.agent, plan.path);
        }

        if (e.kind == AgentEvent::Kind::Yielding)
          ++(e.agent == 1 ? loaderYields : truckYields);

        if (e.kind == AgentEvent::Kind::Arrived)
          (e.agent == 1 ? arrived1 : arrived2) = true;
      }

      if (!set && f.pose(2).position.y > 22.0f)
      {
        // Its route comes with the truck's front in its way.
        set = true;
        f.setPath(1, straightPath(7.8f, 40.0f, 28.3f));
      }

      solidWhileGiving = solidWhileGiving ||
                         (f.state(2) == AgentStatus::Yielding && f.solid(2));
      least = std::min(least, gapBetween(f, 1, 2));
    }

    CHECK(set);
    CHECK(!solidWhileGiving);
    CHECK(!loaderHanded);
    CHECK(f.counters(1).roundSolid == 0);
    CHECK(f.counters(1).waitSpots == 0);
    CHECK(f.counters(2).waitSpots == 0);
    CHECK(loaderYields == 0);
    CHECK(least > 0.0f);
    CHECK(arrived1 && arrived2);
  }

  // Head-on through a gateway, a 5 m gap in a long wall: the gap is a narrow
  // place, a zone, held by one at a time and found from the statics, nothing
  // placed by hand.
  TEST("head-on in a gateway: one at a time through it, nobody touches, "
       "both arrive, no flip-flop")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({-1.0f, -60.0f}, {1.0f, -2.5f}, 1),
                    wall({-1.0f, 2.5f}, {1.0f, 60.0f}, 2)})});
    f.add(1, car(), {{-25.0f, -8.0f}, 0.0f});
    f.add(2, car(), {{25.0f, 8.0f}, PI});
    f.requestGoal(1, {.pose = {{25.0f, -8.0f}, 0.0f}});
    f.requestGoal(2, {.pose = {{-25.0f, 8.0f}, PI}});
    std::vector<Fleet::Event> events;
    bool bothIn = false;
    int touches = 0;

    for (int i = 0; i < 30 * 200; ++i)
    {
      f.update(1.0 / 30.0);

      for (Fleet::Event& e : f.takeEvents())
        events.push_back(std::move(e));

      touches += touching(f, 1, 2);
      bothIn = bothIn || (std::abs(f.pose(1).position.x) < 3.0f &&
                          std::abs(f.pose(2).position.x) < 3.0f);

      if (f.state(1) == AgentStatus::Arrived &&
          f.state(2) == AgentStatus::Arrived)
        break;
    }

    int yields = 0;

    for (const Fleet::Event& e : events)
      yields += e.kind == AgentEvent::Kind::Yielding;

    CHECK(touches == 0);
    CHECK(!bothIn);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);
    // Stood for the other once or twice, no flip-flop.
    CHECK(yields <= 2);
  }

  // A truck coming to meet a working loader on its game path along a pass:
  // it keeps out of the loader's reservation, crossing behind it, and
  // arrives beside the way the loader has passed.
  TEST("a truck meeting a working loader keeps out of its reservation: "
       "the loader never stands, nobody touches")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    AgentSpec loader = car();
    loader.boxes.push_back({.back = 3.6f,
                            .bottom = 0.6f,
                            .front = 4.8f,
                            .half = 3.0f,
                            .top = 1.6f});
    f.add(1, loader, {{-20.0f, 0.0f}, 0.0f});
    f.setPriority(1, 4);
    f.setPath(1, straightPath(-20.0f, 30.0f, 0.0f));
    f.add(2, car(), {{0.0f, -25.0f}, PI / 2});
    f.setPriority(2, 3);
    f.requestGoal(2, {.pose = {{0.0f, 12.0f}, PI / 2}});
    const int touches = run(f, 120.0f);
    CHECK(touches == 0);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);
    CHECK(f.counters(1).heldSeconds == 0.0f);
    CHECK(f.counters(1).hardStops == 0);
  }

  // A semi parks half across a lane after the loader coming along it was
  // planned: a static obstacle, planned round at once, never waited on.
  TEST("a semi parked on the lane after the other was planned: planned "
       "round, never waited on, nobody touches")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({-30.0f, 6.0f}, {60.0f, 7.0f}, 100),
                    wall({-30.0f, -7.0f}, {60.0f, -6.0f}, 101)})});
    AgentSpec semi = car();
    semi.boxes = {{.back = -1.5f, .front = 14.5f, .half = 1.25f, .top = 4.0f}};
    semi.minRadius = 12.0f;
    semi.wheelbase = 6.0f;
    f.add(2, semi, {{5.0f, -3.5f}, 0.0f});
    f.add(1, car(), {{-25.0f, 0.0f}, 0.0f});
    f.setPriority(1, 1);
    f.requestGoal(1, {.pose = {{50.0f, 0.0f}, 0.0f}});
    // Planned with the semi elsewhere, then it parks here.
    f.update(1.0 / 30.0);
    f.requestGoal(2, {.pose = {{15.0f, -2.5f}, 0.0f}});
    const int touches = run(f, 120.0f);
    CHECK(touches == 0);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);
    CHECK(f.solid(2));
    CHECK(f.counters(1).waitSpots == 0);
  }

  // Deadlocks. A one-lane yard lane, closed at its east end, a bay off its
  // north side near its west end and a shed bay off its south side at its
  // east end, where the higher one is going. Two coming head-on along it
  // can't pass: the lower one has nowhere clear of the higher one's way, all
  // the lane on east of it and the shed bay, so each stands for the other: a
  // wait-for cycle. The next lowest that can, the higher one, backs into the
  // north bay clear of the other's way, lets it through, and goes on: two
  // drivers in a yard, one backs off to somewhere actually clear.
  // Its walls: the south side west and east of the shed bay, the north side
  // west and east of the north bay, the east end, the west being open, the
  // north bay, and the shed bay, one wide.
  const auto yardLane = []
  {
    return Costmap::build(
        std::vector<Shape>{wall({-61.0f, -3.2f}, {32.0f, -2.2f}, 1),
                           wall({36.0f, -3.2f}, {40.0f, -2.2f}, 9),
                           wall({-61.0f, 2.2f}, {-32.0f, 3.2f}, 2),
                           wall({-22.0f, 2.2f}, {40.0f, 3.2f}, 3),
                           wall({39.0f, -3.2f}, {40.0f, 3.2f}, 5),
                           wall({-33.0f, 2.2f}, {-32.0f, 11.0f}, 6),
                           wall({-22.0f, 2.2f}, {-21.0f, 11.0f}, 7),
                           wall({-33.0f, 10.0f}, {-21.0f, 11.0f}, 8),
                           wall({31.0f, -12.0f}, {32.0f, -2.2f}, 10),
                           wall({36.0f, -12.0f}, {37.0f, -2.2f}, 11),
                           wall({31.0f, -12.0f}, {37.0f, -11.0f}, 12)});
  };
  // The higher one's goal: in the shed bay, facing in.
  const AgentGoal shed{.pose = {{34.0f, -5.0f}, -PI / 2}};
  // Runs till all arrive or `seconds` pass: touches, and whether all arrived.
  const auto runAll = [](TestFleet& f, float seconds, int& touches)
  {
    touches = 0;
    const std::vector<AgentId> ids = f.ids();

    for (float t = 0.0f; t < seconds; t += 1.0f / 30.0f)
    {
      f.update(1.0 / 30.0);
      f.takeEvents();
      bool all = true;

      for (std::size_t i = 0; i < ids.size(); ++i)
      {
        all = all && f.state(ids[i]) == AgentStatus::Arrived;

        for (std::size_t j = i + 1; j < ids.size(); ++j)
          touches += touching(f, ids[i], ids[j]);
      }

      if (all)
        return true;
    }

    return false;
  };

  TEST("a 2-agent yard deadlock (head-on in a closed lane, the lower one "
       "with nowhere to go): the higher backs into the bay, both arrive")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = yardLane()});
    f.add(1, car(), {{-10.0f, 0.0f}, 0.0f});
    f.setPriority(1, 5);
    f.add(2, car(), {{10.0f, 0.0f}, PI});
    f.requestGoal(1, shed);
    f.requestGoal(2, {.pose = {{-72.0f, 0.0f}, PI}});
    int touches = 0;
    const bool arrived = runAll(f, 240.0f, touches);
    CHECK(arrived);
    CHECK(touches == 0);
    const Fleet::DeadlockStats d = f.deadlockStats();
    CHECK(d.found >= 1);
    CHECK(d.broken == d.found);
    CHECK(d.longest <= 10.0f);
    // The lower one tried first and couldn't; the higher one gave way once.
    CHECK(f.counters(2).waitSpots >= 1);
    CHECK(f.counters(2).deadlockYields == 0);
    CHECK(f.counters(1).deadlockYields == 1);
  }

  TEST("a 3-agent yard deadlock (two in a queue meeting one head-on): the "
       "lowest in the cycle can't, the next yields clear of the whole "
       "queue, all arrive, nobody touches")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = yardLane()});
    f.add(1, car(), {{-10.0f, 0.0f}, 0.0f});
    f.setPriority(1, 5);
    f.add(2, car(), {{8.0f, 0.0f}, PI});
    f.setPriority(2, 3);
    f.add(3, car(), {{18.0f, 0.0f}, PI});
    f.requestGoal(1, shed);
    f.requestGoal(2, {.pose = {{-72.0f, 5.0f}, PI}});
    f.requestGoal(3, {.pose = {{-72.0f, -5.0f}, PI}});
    int touches = 0;
    const bool arrived = runAll(f, 300.0f, touches);
    CHECK(arrived);
    CHECK(touches == 0);
    const Fleet::DeadlockStats d = f.deadlockStats();
    CHECK(d.found >= 1);
    CHECK(d.broken == d.found);
    CHECK(d.longest <= 10.0f);
    CHECK(f.counters(1).deadlockYields == 1);
    CHECK(f.counters(2).deadlockYields == 0);
    CHECK(f.counters(3).deadlockYields == 0);
  }

  TEST("a 2-agent yard deadlock where the lowest can get out of the way: "
       "it yields, the higher one never does")
  {
    // The bay is east of both: the lower one, coming from the east, can back
    // into it; the higher one, west of the lower one, can't reach it.
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({-46.0f, -3.2f}, {61.0f, -2.2f}, 1),
                    wall({-46.0f, 2.2f}, {22.0f, 3.2f}, 2),
                    wall({32.0f, 2.2f}, {61.0f, 3.2f}, 3),
                    wall({-46.0f, -3.2f}, {-45.0f, 3.2f}, 4),
                    wall({60.0f, -3.2f}, {61.0f, 3.2f}, 5),
                    wall({21.0f, 2.2f}, {22.0f, 11.0f}, 6),
                    wall({32.0f, 2.2f}, {33.0f, 11.0f}, 7),
                    wall({21.0f, 10.0f}, {33.0f, 11.0f}, 8)})});
    f.add(1, car(), {{-10.0f, 0.0f}, 0.0f});
    f.setPriority(1, 5);
    f.add(2, car(), {{10.0f, 0.0f}, PI});
    f.requestGoal(1, {.pose = {{50.0f, 0.0f}, 0.0f}});
    f.requestGoal(2, {.pose = {{-35.0f, 0.0f}, PI}});
    int touches = 0;
    const bool arrived = runAll(f, 240.0f, touches);
    CHECK(arrived);
    CHECK(touches == 0);
    CHECK(f.counters(1).deadlockYields == 0);
    CHECK(f.counters(1).waitSpots == 0);
    CHECK(f.counters(2).waitSpots >= 1);
    CHECK(f.deadlockStats().longest <= 10.0f);
  }

  TEST("crossing a higher one's way it will have cleared in time: the lower "
       "one eases off and drives through behind it, never standing")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{-30.0f, 0.0f}, 0.0f});
    f.setPriority(1, 5);
    f.setPath(1, straightPath(-30.0f, 40.0f, 0.0f));
    f.add(2, car(), {{0.0f, -30.0f}, PI / 2});
    f.setPath(2, linePath({0.0f, -30.0f}, PI / 2, 60.0f));
    float slowest = 1.0e9f;
    float fastest = 0.0f;
    bool eased = false;
    int touches = 0;

    for (int i = 0; i < 30 * 60; ++i)
    {
      f.update(1.0 / 30.0);
      f.takeEvents();
      touches += touching(f, 1, 2);
      const float v = std::abs(f.speed(2));
      eased = eased || std::isfinite(f.traffic().scheduleOf(2).easeTo);

      if (fastest > 1.0f && f.pose(2).position.y < 5.0f)
        slowest = std::min(slowest, v);

      fastest = std::max(fastest, v);

      if (f.state(1) == AgentStatus::Arrived &&
          f.state(2) == AgentStatus::Arrived)
        break;
    }

    CHECK(eased);
    CHECK(touches == 0);
    CHECK(slowest > 0.5f);
    // Only its first frame, at rest before it set off.
    CHECK(f.counters(2).heldSeconds < 0.05f);
    CHECK(f.state(2) == AgentStatus::Arrived);
  }

  TEST("the speed profile should keep to a caller's limit per point")
  {
    vehicle::VehiclePath p;
    std::vector<float> limits;

    for (int i = 0; i <= 400; ++i)
    {
      vehicle::PathPoint q;
      q.s = 0.1f * static_cast<float>(i);
      q.pose = {{q.s, 0.0f}, 0.0f};
      p.points.push_back(q);
      limits.push_back(q.s > 15.0f && q.s < 25.0f ? 1.0f : 100.0f);
    }

    vehicle::profile(p,
                     vehicle::modelOf(car()),
                     std::numeric_limits<float>::infinity(),
                     0.0f,
                     &limits);
    bool kept = true;
    bool faster = false;

    for (std::size_t i = 0; i < p.points.size(); ++i)
    {
      kept = kept && p.points[i].speed <= limits[i] + 1.0e-4f;
      faster = faster || p.points[i].speed > 2.0f;
    }

    CHECK(kept);
    CHECK(faster);
  }

  // --- Driven by hand, as by a player at the wheel ---

  TEST("by hand, the throttle should pull away at the derived accel to the "
       "gear's top speed, and the wheel turn at its steer rate to full lock")
  {
    vehicle::HandDrive d;
    const vehicle::VehicleModel m = vehicle::modelOf(car());
    d.setModel(m);
    d.start({{0.0f, 0.0f}, 0.0f}, 0.0f, 0.0f);
    Controls c;
    c.throttle = 1.0f;
    const float dt = 1.0f / 60.0f;

    for (int i = 0; i < 60; ++i)
      d.step(c, dt);

    // A second at its accel, straight ahead.
    CHECK(std::abs(d.speed() - m.accel) < 0.05f);
    CHECK(d.pose().position.x > 0.4f && std::abs(d.pose().position.y) < 1e-3f);

    for (int i = 0; i < 60 * 20; ++i)
      d.step(c, dt);

    CHECK(std::abs(d.speed() - m.topSpeed) < 1.0e-3f);
    // Full lock asked: the wheel gets there at steerRate, no faster.
    c.steer = 1.0f;
    d.step(c, 0.1f);
    CHECK(std::abs(d.steerAngle() - m.steerRate * 0.1f) < 1.0e-4f);

    for (int i = 0; i < 60 * 5; ++i)
      d.step(c, dt);

    CHECK(std::abs(d.steerAngle() - d.fullLock()) < 1.0e-4f);
    CHECK(std::abs(1.0f / d.curvature() - m.minRadius) < 0.01f);
    // On full lock, no faster than the speed profile's own limit there.
    CHECK(d.speed() <= m.speedAt(1, d.curvature(), 0.0f) + 1.0e-3f);
    CHECK(d.speed() < m.topSpeed);
  }

  TEST("by hand, letting off should slow it at its accel, the brake add its "
       "brake rate, and a cap hold it")
  {
    vehicle::HandDrive d;
    const vehicle::VehicleModel m = vehicle::modelOf(car());
    d.setModel(m);
    d.start({{0.0f, 0.0f}, 0.0f}, 0.0f, 4.0f);
    Controls c;
    d.step(c, 0.5f);
    CHECK(std::abs(d.speed() - (4.0f - 0.5f * m.accel)) < 1.0e-3f);
    c.brake = 1.0f;
    d.step(c, 0.5f);
    CHECK(std::abs(d.speed() -
                   std::max(0.0f, 4.0f - m.accel - 0.5f * m.brake)) < 1e-3f);
    c = {};
    c.throttle = 1.0f;

    for (int i = 0; i < 600; ++i)
      d.step(c, 1.0f / 60.0f, 2.5f);

    CHECK(std::abs(d.speed() - 2.5f) < 1.0e-3f);
  }

  TEST("by hand, the other gear should brake it to a stand, stand its "
       "shuttle, then drive it the other way")
  {
    vehicle::HandDrive d;
    vehicle::VehicleModel m = vehicle::modelOf(car());
    m.shuttleSeconds = 0.5f;
    d.setModel(m);
    d.start({{0.0f, 0.0f}, 0.0f}, 0.0f, 3.0f);
    Controls c;
    c.gear = -1;
    c.throttle = 1.0f;
    float t = 0.0f;
    float stoodAt = -1.0f;
    float lowest = 1.0f;
    const float dt = 1.0f / 60.0f;

    for (; t < 10.0f; t += dt)
    {
      d.step(c, dt);
      lowest = std::min(lowest, d.speed());

      if (stoodAt < 0.0f && std::abs(d.speed()) < 1.0e-6f)
        stoodAt = t;

      if (d.speed() < -0.05f)
        break;
    }

    CHECK(stoodAt > 0.0f);
    // It stood the shuttle before backing off.
    CHECK(t - stoodAt >= 0.5f - 2.0f * dt);
    CHECK(d.speed() < 0.0f);

    for (int i = 0; i < 600; ++i)
      d.step(c, dt);

    CHECK(std::abs(d.speed() + m.reverseSpeed) < 1.0e-3f);
    // It came back past where it stood.
    CHECK(d.pose().position.x < 3.0f);
  }

  TEST("by hand, a trailer should swing on its hitch as its paths' trailers "
       "do, within its limit")
  {
    vehicle::HandDrive d;
    vehicle::VehicleModel m = vehicle::modelOf(car());
    m.trailer = Towed{};
    d.setModel(m);
    d.start({{0.0f, 0.0f}, 0.0f}, 0.0f, 0.0f);
    Controls c;
    c.throttle = 0.3f;
    c.steer = 1.0f;

    for (int i = 0; i < 60 * 20; ++i)
      d.step(c, 1.0f / 60.0f);

    CHECK(d.hitch() > 0.2f);
    CHECK(d.hitch() <= m.trailer->forwardLimit + 1.0e-5f);
  }

  TEST("a fleet agent driven by hand should go by its controls, be solid to "
       "the others, and stand where it is handed back")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{30.0f, 0.0f}, 0.0f}});
    CHECK(f.takeWheel(1));
    CHECK(f.handDriven(1));
    CHECK(f.goals(1).empty());
    Controls c;
    c.throttle = 1.0f;
    f.setControls(1, c);

    for (int i = 0; i < 120; ++i)
      f.update(1.0 / 60.0);

    CHECK(f.pose(1).position.x > 1.0f);
    CHECK(f.speed(1) > 1.0f);
    CHECK(f.path(1) == nullptr);
    CHECK(f.solid(1));
    CHECK(f.state(1) == AgentStatus::Moving);
    // Its game's cap holds it, as on a path.
    f.setSpeedCap(1, 0.0f);

    for (int i = 0; i < 600; ++i)
      f.update(1.0 / 60.0);

    CHECK(std::abs(f.speed(1)) < STILL);
    f.setSpeedCap(1, std::numeric_limits<float>::infinity());
    const Pose2 at = f.pose(1);
    f.handBack(1);
    CHECK(!f.handDriven(1));

    for (int i = 0; i < 60; ++i)
      f.update(1.0 / 60.0);

    CHECK(glm::length(f.pose(1).position - at.position) < 1.0e-4f);
    // Sent somewhere again, it plans and goes as any agent.
    f.requestGoal(1, {.pose = {{at.position.x + 10.0f, 0.0f}, 0.0f}});
    run(f, 60.0f);
    CHECK(f.state(1) == AgentStatus::Arrived);
  }

  TEST("on the planning scheduler, an agent should never drive the clear way "
       "so far: it stands till its finished plan is in, then drives that")
  {
    auto scheduler = std::make_shared<PlanScheduler>();
    Fleet::Settings settings;
    // It searches on past several partial rounds: the way round the wall's
    // end takes a few tens of nodes.
    settings.nodeBudget = 20;
    TestFleet f(settings, scheduler);
    const World world{.map = Costmap::build(std::vector<Shape>{
                          wall({10.0f, -8.0f}, {11.0f, 8.0f}, 7)})};
    f.setWorld(world);
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    PlanAsk ask;
    ask.world = world;
    ask.from = {{0.0f, 0.0f}, 0.0f};
    ask.goals = {{.pose = {{22.0f, 0.0f}, 0.0f}}};
    ask.nodeBudget = settings.nodeBudget;
    ask.budgetCap = settings.budgetCap;
    int partials = 0;
    const AgentPlan whole = kinds.kinds().find("vehicle")->plan(
        car(), ask, [&](const AgentPlan&) { ++partials; });
    CHECK(whole.state == PlanState::Found);
    // The search did hand over clear ways so far.
    CHECK(partials > 0);
    f.requestGoal(1, {.pose = {{22.0f, 0.0f}, 0.0f}});
    bool movedEarly = false;
    bool planned = false;

    // Frames till the plan's in, however long the machine takes to make it.
    while (!f.path(1))
    {
      f.update(1.0 / 60.0);
      planned = planned || f.state(1) == AgentStatus::Planning;

      // With no finished plan yet, it hasn't moved.
      if (!f.path(1))
        movedEarly = movedEarly || std::abs(f.speed(1)) > 0.0f ||
                     glm::length(f.pose(1).position) > 1e-4f;

      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(planned);
    CHECK(!movedEarly);
    CHECK(f.path(1) != nullptr);

    if (f.path(1) && whole.path)
      CHECK(std::abs(f.path(1)->length() - whole.path->length()) < 1e-4f);

    run(f, 60.0f);
    CHECK(f.state(1) == AgentStatus::Arrived);
  }

  TEST("look-ahead: the next way should be planned from where its path ends, "
       "needed by when it gets there")
  {
    auto scheduler = std::make_shared<PlanScheduler>();
    TestFleet f(Fleet::Settings{}, scheduler);
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.setPath(1, straightPath(0.0f, 30.0f, 0.0f));
    f.update(1.0 / 60.0);
    PlanAsk ask;
    ask.goals = {{.pose = {{30.0f, 20.0f}, PI / 2}}};
    CHECK(f.planAhead(1, ask));
    CHECK(f.planningAhead(1));
    std::optional<AgentPlan> next;

    while (!next)
    {
      next = f.ahead(1);

      if (!next)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(next.has_value());
    CHECK(!f.planningAhead(1));

    if (next && next->path && !next->path->samples.empty())
    {
      CHECK(next->state == PlanState::Found);
      CHECK(glm::length(next->path->samples.front().pose.position -
                        glm::vec2(30.0f, 0.0f)) < 1e-3f);
    }

    // It drives the first to its end, then the one planned ahead.
    run(f, 30.0f);
    CHECK(f.state(1) == AgentStatus::Arrived);

    if (next && next->path)
      f.setPath(1, next->path);

    run(f, 60.0f);
    CHECK(glm::length(f.pose(1).position - glm::vec2(30.0f, 20.0f)) < 0.1f);
  }

  TEST("a game's way handed back for a static obstacle, back the same from "
       "its game: not handed back again (no identical re-plan), stood short "
       "of it; a different way is")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{20.0f, 0.0f}, 0.0f});
    const auto handBacks = [&](int frames)
    {
      int n = 0;

      for (int frame = 0; frame < frames; ++frame)
      {
        f.update(1.0 / 30.0);

        for (const Fleet::Event& e : f.takeEvents())
          n += e.kind == AgentEvent::Kind::NeedsPlan && e.agent == 1 &&
               e.other == 2;

        CHECK(!touching(f, 1, 2));
      }

      return n;
    };
    f.setPath(1, straightPath(0.0f, 40.0f, 0.0f));
    CHECK(handBacks(30 * 10) == 1);
    // Its game planned it again and got the same way: once only.
    f.setPath(1, straightPath(0.0f, 40.0f, 0.0f));
    CHECK(handBacks(30 * 10) == 0);
    CHECK(f.pose(1).position.x < 20.0f - 4.6f);
    // A different way into it: handed back again.
    f.setPath(1, straightPath(f.pose(1).position.x, 30.0f, 0.0f));
    CHECK(handBacks(30 * 10) == 1);
  }

  TEST("a deadlock nobody can get out of: the lowest stands, a static "
       "obstacle; the same ones forming it again aren't news (logged once)")
  {
    // Nose to nose 0.1 m apart, each on a game's way on into the other, their
    // games holding them with a speed cap of 0: neither can go to a wait
    // spot.
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.add(2, car(), {{7.3f, 0.0f}, PI});
    f.setSpeedCap(1, 0.0f);
    f.setSpeedCap(2, 0.0f);
    int warned = 0;
    const sfs::Logger::SinkId sink = sfs::Logger::addSink(
        [&](sfs::Logger::Level level, const std::string& message)
        {
          if (level == sfs::Logger::Level::Warn &&
              message.find("nobody in it can get out") != std::string::npos)
            ++warned;
        });

    for (int round = 0; round < 3; ++round)
    {
      f.setPath(1, straightPath(0.0f, 30.0f, 0.0f));
      f.setPath(2, linePath({7.3f, 0.0f}, PI, 30.0f));

      for (int frame = 0; frame < 30 * 8; ++frame)
      {
        f.update(1.0 / 30.0);
        f.takeEvents();
      }

      CHECK(!touching(f, 1, 2));
    }

    sfs::Logger::removeSink(sink);
    // Its members are planned again each round, stuck no more; the same ones
    // standing with nobody able to give way again is no news.
    CHECK(f.deadlockStats().found >= 1u);
    CHECK(warned == 1);
  }

  TEST("a truck standing in a working machine's way, head-on: it goes to a "
       "wait spot across the machine's turn; held in its way on the way "
       "there it would only be in its way, so it goes on out and the "
       "machine stands short of its way out: nobody touches, "
       "nobody's stood at once, the machine never gives way, "
       "no deadlock")
  {
    // The yard near-miss: a loader with a wide bucket ahead of its body
    // coming east and turning right, south, and a truck in its way facing it.
    // The truck's way to a wait spot crossed the loader's turn; held by the
    // loader's reservation half way out, it was stood at once in its way and
    // the loader's bucket came within cm of it.
    AgentSpec loader = car();
    loader.boxes = {{.back = -3.0f, .front = 2.35f, .half = 1.75f, .top = 4.0f},
                    {.back = 1.9f,
                     .bottom = 0.6f,
                     .front = 4.4f,
                     .half = 3.17f,
                     .top = 2.8f}};
    loader.minRadius = 6.0f;
    loader.wheelbase = 3.5f;
    loader.topSpeed = 4.0f;
    AgentSpec truck = car();
    truck.boxes = {
        {.back = -1.1f, .front = 3.86f, .half = 1.31f, .top = 3.56f}};
    truck.topSpeed = 2.5f;

    for (const float from : {1.0f, 3.0f})
    {
      TestFleet f(deterministic());
      // Walled in to the south but for the loader's way south.
      f.setWorld({.map = Costmap::build(std::vector<Shape>{
                      wall({-40.0f, -40.0f}, {2.0f, -5.0f}, 1),
                      wall({12.0f, -40.0f}, {40.0f, -5.0f}, 2)})});
      f.add(1, loader, {{-from, 0.0f}, 0.0f});
      f.setPriority(1, 5);
      f.add(2, truck, {{10.0f, -1.0f}, PI});
      f.setPath(
          1, turnPath(loader, {-from, 0.0f}, 0.0f, from, 7.0f, -PI / 2, 30.0f));
      f.setPath(
          2, turnPath(truck, {10.0f, -1.0f}, PI, 20.0f, 6.0f, 0.0f, 0.0f));
      float least = std::numeric_limits<float>::infinity();
      int touches = 0;

      for (float t = 0.0f; t < 60.0f; t += 1.0f / 30.0f)
      {
        f.update(1.0 / 30.0);
        f.takeEvents();
        least = std::min(least, gapBetween(f, 1, 2));
        touches += touching(f, 1, 2);

        if (f.state(1) == AgentStatus::Arrived)
          break;
      }

      std::printf("yard near-miss (loader %.0f m off): least gap %.3f m, "
                  "truck wait spots %d, hard stops %d/%d, loader held "
                  "%.1f s\n",
                  from,
                  least,
                  f.counters(2).waitSpots,
                  f.counters(1).hardStops,
                  f.counters(2).hardStops,
                  f.counters(1).heldSeconds);
      CHECK(f.state(1) == AgentStatus::Arrived);
      CHECK(touches == 0);
      CHECK(least > 0.0f);
      CHECK(f.counters(1).waitSpots == 0);
      CHECK(f.counters(1).deadlockYields == 0);
      CHECK(f.counters(2).waitSpots >= 1);
      CHECK(f.counters(1).hardStops == 0);
      CHECK(f.counters(2).hardStops == 0);
      CHECK(f.deadlockStats().found == 0);
    }
  }

  // Two rigs on a road, one behind the other, the road's way off it slow:
  // the one in front slows for it while the one behind comes up at road
  // speed, its stopping stretch, 65 m at 10.5 m/s, reaching the one in
  // front. That stretch holds the one behind, never the one in front,
  // whichever ranks higher.
  TEST("a rig closing on another slowing for a way off the road: the one in "
       "front is never stood or sent off for the stretch of the one "
       "behind, and nobody touches")
  {
    struct Case
    {
      /** Metres the one behind starts behind the one in front. */
      float behind;
      /** Whether the one in front ranks first. */
      bool frontFirst;
      /** The way off's speed in m/s. */
      float slow;
    };
    std::vector<Case> cases;

    for (const float slow : {2.0f, 3.0f, 4.0f})
      for (const bool frontFirst : {true, false})
        cases.push_back(
            {.behind = 120.0f, .frontFirst = frontFirst, .slow = slow});

    cases.push_back({.behind = 115.0f, .frontFirst = true, .slow = 4.0f});
    cases.push_back({.behind = 115.0f, .frontFirst = false, .slow = 4.0f});

    for (const Case& c : cases)
    {
      const AgentSpec spec = rig();
      TestFleet f(deterministic());
      f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
      // Ranked by id at the same priority: the lower id goes first.
      const AgentId front = c.frontFirst ? 1 : 2;
      const AgentId back = c.frontFirst ? 2 : 1;
      f.add(front, spec, {{100.0f, 0.0f}, 0.0f});
      f.add(back, spec, {{100.0f - c.behind, 0.0f}, 0.0f});
      f.setPath(front, road(spec, 100.0f, 700.0f, 300.0f, c.slow));
      f.setPath(back, road(spec, 100.0f - c.behind, 700.0f, 300.0f, c.slow));
      int touches = 0;
      int handedBack = 0;

      for (int frame = 0; frame < 30 * 55; ++frame)
      {
        f.update(1.0 / 30.0);

        for (const Fleet::Event& e : f.takeEvents())
          if (e.kind == AgentEvent::Kind::NeedsPlan)
          {
            // Its game plans on from where it stands: the rest of the road.
            ++handedBack;
            const float x = f.pose(e.agent).position.x;
            f.setPath(e.agent, road(spec, x, 700.0f, 300.0f, c.slow));
          }

        touches += touching(f, front, back);
      }

      CHECK(touches == 0);
      CHECK(f.counters(front).hardStops == 0);
      CHECK(f.counters(front).waitSpots == 0);
      CHECK(f.counters(back).waitSpots == 0);
      CHECK(handedBack == 0);
      CHECK(f.pose(front).position.x > 330.0f);
    }
  }

  // Going at speed, sent somewhere new, so it stands first and then plans
  // from there, just as one stops in front of it nearer than its brakes
  // reach: it stands short of that one at once, as at any stop it can't
  // brake for, never rolling on into it at its own rate.
  TEST("standing first to plan, it never runs on past where traffic has it "
       "stand")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.setPath(1, straightPath(0.0f, 200.0f, 0.0f));

    for (int frame = 0; frame < 30 * 20 && f.speed(1) < 5.5f; ++frame)
      f.update(1.0 / 30.0);

    CHECK(f.speed(1) >= 5.5f);
    // Its front is 3 m from the other's back; braking from 5.5 m/s at
    // 2 m/s^2 takes 7.5 m.
    const float x = f.pose(1).position.x;
    f.add(2, car(), {{x + 7.6f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{x + 60.0f, 8.0f}, 0.0f}});
    int touches = 0;
    float stoodAt = std::numeric_limits<float>::infinity();

    for (int frame = 0; frame < 30 * 3; ++frame)
    {
      f.update(1.0 / 30.0);
      f.takeEvents();
      touches += touching(f, 1, 2);

      if (std::abs(f.speed(1)) < STILL)
        stoodAt = std::min(stoodAt, f.pose(1).position.x);
    }

    CHECK(touches == 0);
    CHECK(stoodAt < x + 3.0f);
  }

  // The yard race: a truck is handed its way while a working loader is
  // still rolling to its stop, the truck in its way: it's sent to a wait
  // spot, and its way there passes where the loader will stand, not just
  // where it was. Once both stand, neither noses on into the other.
  TEST("a wait spot planned while the higher one still rolls to its stop is "
       "clear of where it comes to stand: nobody touches")
  {
    AgentSpec loader = car();
    loader.boxes = {{.back = -3.0f, .front = 2.35f, .half = 1.75f, .top = 4.0f},
                    {.back = 1.9f,
                     .bottom = 0.6f,
                     .front = 4.4f,
                     .half = 3.17f,
                     .top = 2.8f}};
    loader.minRadius = 6.0f;
    loader.wheelbase = 3.5f;
    loader.topSpeed = 4.0f;
    AgentSpec truck = car();
    truck.boxes = {
        {.back = -1.1f, .front = 3.86f, .half = 1.31f, .top = 3.56f}};
    truck.topSpeed = 2.5f;

    struct Case
    {
      /** Seconds in the truck's way is handed to it. */
      float handedAt;
      /** Metres west of its turn the loader starts. */
      float loaderFrom;
      /** Where the truck stands. */
      glm::vec2 truckAt;
    };

    for (const Case& c :
         {Case{.handedAt = 3.5f, .loaderFrom = 1.0f, .truckAt = {9.5f, -7.0f}},
          Case{.handedAt = 2.75f,
          .loaderFrom = 1.0f,
          .truckAt = {10.5f, -11.0f}},
          Case{
              .handedAt = 5.75f, .loaderFrom = 3.0f, .truckAt = {11.0f, -7.0f}},
          Case{
              .handedAt = 6.0f, .loaderFrom = 6.0f, .truckAt = {10.0f, -9.0f}}})
    {
      TestFleet f(deterministic());
      f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
      f.add(1, loader, {{-c.loaderFrom, 0.0f}, 0.0f});
      f.setPriority(1, 5);
      f.add(2, truck, {c.truckAt, PI / 2});
      // Its game is planning its way meanwhile: no static obstacle.
      f.setPlanning(2, true);
      f.setPath(1,
                turnPath(loader,
                         {-c.loaderFrom, 0.0f},
                         0.0f,
                         c.loaderFrom,
                         7.0f,
                         -PI / 2,
                         30.0f));
      bool handed = false;
      int touches = 0;

      for (float t = 0.0f; t < 60.0f; t += 1.0f / 30.0f)
      {
        if (!handed && t >= c.handedAt)
        {
          handed = true;
          f.setPath(
              2, turnPath(truck, c.truckAt, PI / 2, 3.0f, 6.0f, -PI, 20.0f));
          f.setPlanning(2, false);
        }

        f.update(1.0 / 30.0);

        for (const Fleet::Event& e : f.takeEvents())
          if (e.kind == AgentEvent::Kind::NeedsPlan && e.agent == 2)
            f.setPlanning(2, true);

        touches += touching(f, 1, 2);

        if (f.state(1) == AgentStatus::Arrived)
          break;
      }

      CHECK(handed);
      CHECK(touches == 0);
    }
  }

  // A lower car meets a higher one head-on in a lane with a dead end behind
  // it: there's no wait spot. Having found none, it stands at its stop for
  // the higher one's body, never edging on into it and asking again; the two
  // wait on each other, and the deadlock is broken: the higher one backs
  // off.
  TEST("in the way with no wait spot to be had: it looks once per meeting, "
       "stands, and the deadlock it's in is broken")
  {
    TestFleet f(deterministic());
    // A lane along x, walls either side, a dead end behind the lower car.
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({-40.0f, 2.4f}, {60.0f, 4.4f}, 1),
                    wall({-40.0f, -4.4f}, {60.0f, -2.4f}, 2),
                    wall({-14.0f, -2.4f}, {-12.0f, 2.4f}, 3)})});
    AgentSpec spec = car();
    spec.topSpeed = 4.0f;
    f.add(1, spec, {{40.0f, 0.0f}, PI});
    f.setPriority(1, 5);
    f.add(2, spec, {{-8.0f, 0.0f}, 0.0f});
    f.setPath(1, linePath({40.0f, 0.0f}, PI, 90.0f));
    f.setPath(2, linePath({-8.0f, 0.0f}, 0.0f, 60.0f));
    int yielding = 0;
    int touches = 0;

    for (int frame = 0; frame < 30 * 40; ++frame)
    {
      f.update(1.0 / 30.0);

      for (const Fleet::Event& e : f.takeEvents())
      {
        if (e.kind == AgentEvent::Kind::Yielding && e.agent == 2)
          ++yielding;

        if (e.kind == AgentEvent::Kind::NeedsPlan)
          f.setPlanning(e.agent, true);
      }

      touches += touching(f, 1, 2);
    }

    CHECK(touches == 0);
    CHECK(yielding <= 3);
    CHECK(f.counters(2).waitSpots <= 3);
    CHECK(f.deadlockStats().found >= 1u);
    CHECK(f.deadlockStats().broken == f.deadlockStats().found);
  }

  // A game hands its route over a stretch at a time, each next stretch
  // while it drives the last: it drives on at its speed, never stopping
  // for the new page of directions. A path that sets off the other way
  // starts from a stand.
  TEST("a path handed over on the move keeps its speed when it goes on in "
       "the same gear; the other gear starts from a stand")
  {
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{})});
    f.add(1, car(), {{0.0f, 0.0f}, 0.0f});
    f.setPath(1, straightPath(0.0f, 400.0f, 0.0f));

    for (int frame = 0; frame < 30 * 15; ++frame)
      f.update(1.0 / 30.0);

    const float speed = f.speed(1);
    CHECK(speed > 5.0f);
    f.setPath(1, restOf(*f.path(1), car(), f.along(1), speed));
    CHECK(std::abs(f.speed(1) - speed) < 1.0e-3f);
    f.update(1.0 / 30.0);
    CHECK(f.speed(1) > speed - 0.2f);
    const Pose2 at = f.pose(1);
    f.setPath(
        1, turnPath(car(), at.position, at.heading, -10.0f, 6.0f, 0.0f, 0.0f));
    CHECK(std::abs(f.speed(1)) < STILL);
  }

  TEST("a machine should drive through an opening 2 cm wider than it is")
  {
    // A pen whose one way out is the opening, in its east wall. The car is
    // 1.9 m wide.
    const float half = 0.5f * (1.9f + 0.02f);
    const std::vector<Shape> pen{wall({0.0f, half}, {0.2f, 15.0f}, 1),
                                 wall({0.0f, -15.0f}, {0.2f, -half}, 2),
                                 wall({-40.0f, 15.0f}, {0.2f, 15.2f}, 3),
                                 wall({-40.0f, -15.2f}, {0.2f, -15.0f}, 4),
                                 wall({-40.2f, -15.2f}, {-40.0f, 15.2f}, 5)};
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(pen)});
    f.add(1, car(), {{-25.0f, 0.0f}, 0.0f});
    f.requestGoal(1, {.pose = {{20.0f, 0.0f}, 0.0f}});
    float gap = std::numeric_limits<float>::infinity();

    for (int i = 0; i < 30 * 60 && f.state(1) != AgentStatus::Arrived; ++i)
    {
      f.update(1.0 / 30.0);
      f.takeEvents();
      gap = std::min(gap, gapOf(f.footprint(1), pen));
    }

    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(gap > 0.0f);
  }

  TEST("head-on in a lane beside an opening: the one giving way goes through "
       "it to wait, and waits outside a gateway the cost layer says nothing "
       "waits in")
  {
    // A lane 4.4 m wide along x, closed at x = 42; on its north side a fence
    // with an opening 12 m wide round x = 20, open ground beyond. The higher
    // one drives to the lane's end; the lower one, coming the other way,
    // has nowhere to wait but through the opening. They're met at four
    // places.
    const auto map = Costmap::build(
        std::vector<Shape>{wall({-60.0f, 2.2f}, {14.0f, 2.4f}, 2),
                           wall({26.0f, 2.2f}, {43.0f, 2.4f}, 3),
                           wall({-60.0f, -3.2f}, {43.0f, -2.2f}, 1),
                           wall({42.0f, -3.2f}, {43.0f, 2.4f}, 4)});
    const Rect gateway{{12.0f, 2.2f}, {28.0f, 7.0f}};
    // Drives the two past each other, and gives where the lower one waited.
    const auto meet = [&](bool noWait, float from)
    {
      TestFleet f(deterministic());
      f.setWorld(
          {.cost = noWait ? std::make_shared<NoWaitIn>(gateway) : nullptr,
           .map = map});
      f.add(1, car(), {{-30.0f, 0.0f}, 0.0f});
      f.add(2, car(), {{from, 0.0f}, PI});
      f.setPriority(1, 5);
      f.requestGoal(1, {.pose = {{36.0f, 0.0f}, 0.0f}});
      f.requestGoal(2, {.pose = {{-30.0f, 0.0f}, PI}});
      std::optional<Pose2> waited;
      int touches = 0;

      for (int i = 0; i < 30 * 200; ++i)
      {
        f.update(1.0 / 30.0);
        f.takeEvents();
        touches += touching(f, 1, 2);

        // Where it waits: where it stands giving way.
        if (f.state(2) == AgentStatus::Yielding && std::abs(f.speed(2)) < 0.05f)
          waited = f.pose(2);

        if (f.state(1) == AgentStatus::Arrived &&
            f.state(2) == AgentStatus::Arrived)
          break;
      }

      CHECK(touches == 0);
      CHECK(f.state(1) == AgentStatus::Arrived);
      CHECK(f.state(2) == AgentStatus::Arrived);
      CHECK(f.counters(2).waitSpots >= 1);
      CHECK(waited.has_value());
      return waited;
    };

    for (const float from : {30.0f, 32.0f, 34.0f, 36.0f})
    {
      const std::optional<Pose2> waited = meet(false, from);

      // With nothing saying otherwise it waits in the gateway.
      if (from == 34.0f)
        CHECK(waited && gateway.contains(waited->position));
    }

    // Told not to wait in the gateway, it waits beyond.
    const std::optional<Pose2> kept = meet(true, 34.0f);
    CHECK(kept && !gateway.contains(kept->position));
  }

  TEST("coming to a narrow lane's mouth in the way out of a lower one already "
       "in it: it moves off to a wait spot clear of all that one claims")
  {
    // A lane 4.4 m wide from x 0 to x 30 through a long block, open ground
    // either side. 2, ranked lower, is in it heading out west along y = 0.
    // 1, ranked higher, turns up 15 m west of the lane on that line, coming
    // to go through east: all its way to the lane is in 2's way out, so it
    // moves off to a wait spot, which must be clear of all of 2's way as it
    // was when 1 was sent, not only of what ranks above 1. Waiting on 2's
    // way, it would have 2 plan round it.
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({0.0f, -100.0f}, {30.0f, -2.2f}, 1),
                    wall({0.0f, 2.2f}, {30.0f, 100.0f}, 2)})});
    f.add(2, car(), {{20.0f, 0.0f}, PI});
    f.requestGoal(2, {.pose = {{-60.0f, 0.0f}, PI}});
    const glm::vec2 start{-15.0f, 0.0f};
    std::vector<Footprint> wayOut;
    std::optional<bool> spotInItsWay;
    int touches = 0;
    bool left = false;

    for (int i = 0; i < 30 * 200; ++i)
    {
      // 1 turns up once 2 is on its way out.
      if (i == 60)
      {
        f.add(1, car(), {start, 0.0f});
        f.setPriority(1, 5);
        f.requestGoal(1, {.pose = {{45.0f, 0.0f}, 0.0f}});
      }

      f.update(1.0 / 30.0);
      f.takeEvents();

      if (!f.has(1))
        continue;

      touches += touching(f, 1, 2);

      if (wayOut.empty() && f.counters(1).waitSpots > 0)
        wayOut = f.traffic().claimed(2);

      // Where it first stands once it has moved off: its wait spot.
      left = left || glm::length(f.pose(1).position - start) > 1.0f;

      if (left && !spotInItsWay && std::abs(f.speed(1)) < 0.05f)
        spotInItsWay =
            footprintsMeet(f.footprint(1), wayOut, f.traffic().margin());

      if (f.state(1) == AgentStatus::Arrived &&
          f.state(2) == AgentStatus::Arrived)
        break;
    }

    CHECK(touches == 0);
    CHECK(f.state(1) == AgentStatus::Arrived);
    CHECK(f.state(2) == AgentStatus::Arrived);
    CHECK(f.counters(1).waitSpots >= 1);
    CHECK(!wayOut.empty());
    CHECK(spotInItsWay == false);
  }

  TEST("in the way out of a lower one in a narrow lane, held by its game "
       "with a speed cap of 0 so it can't move off: the lower one moves off "
       "at once, not after the deadlock breaker, and nobody touches")
  {
    // The lane of the test above. 1, ranked higher, turns up 25 m west of it
    // on 2's line with a way east through it, all of that in 2's way out, so
    // it waits for the lane with nowhere clear: in the way. Its game holds it
    // with a speed cap of 0, so its claim says it can't move off, and 2, held
    // by its body, is sent to a wait spot instead, as two drivers at a
    // single-track lane's mouth would settle it when one can't back off.
    TestFleet f(deterministic());
    f.setWorld({.map = Costmap::build(std::vector<Shape>{
                    wall({0.0f, -100.0f}, {30.0f, -2.2f}, 1),
                    wall({0.0f, 2.2f}, {30.0f, 100.0f}, 2)})});
    f.add(2, car(), {{20.0f, 0.0f}, PI});
    f.requestGoal(2, {.pose = {{-60.0f, 0.0f}, PI}});
    const glm::vec2 start{-25.0f, 0.0f};
    const int turnsUp = 60;
    int sentAt = -1;
    int yieldsWhenSent = -1;
    int touches = 0;

    for (int i = 0; i < 30 * 12; ++i)
    {
      // 1 turns up once 2 is on its way out.
      if (i == turnsUp)
      {
        f.add(1, car(), {start, 0.0f});
        f.setPriority(1, 5);
        f.setPath(1, straightPath(start.x, 45.0f, 0.0f));
        f.setSpeedCap(1, 0.0f);
      }

      f.update(1.0 / 30.0);
      f.takeEvents();

      if (!f.has(1))
        continue;

      touches += touching(f, 1, 2);

      if (sentAt < 0 && f.counters(2).waitSpots > 0)
      {
        sentAt = i;
        yieldsWhenSent = f.counters(2).deadlockYields;
      }
    }

    // Sent before the two could have stood deadlockAfter waiting on each
    // other: by its schedule, not by the deadlock breaker.
    const float sentAfter = static_cast<float>(sentAt - turnsUp) / 30.0f;
    CHECK(sentAt >= turnsUp);
    CHECK(sentAfter < f.settings().deadlockAfter);
    CHECK(yieldsWhenSent == 0);
    CHECK(f.counters(1).waitSpots == 0);
    CHECK(touches == 0);
  }

  return testing::report("fleetTests");
}
