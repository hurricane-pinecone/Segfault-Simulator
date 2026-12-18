#include "../../testHarness.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cmath>
#include <vector>

using namespace sfs::nav;

namespace
{
using Why = TrafficSchedule::Why;

/**
 * A registry for a test's agents: entities 0 to 15, so the ids tests use are
 * ready to claim.
 */
struct AgentEntities
{
  AgentEntities()
  {
    for (int i = 0; i < 16; ++i)
      registry.createEntity();

    registry.flushEntities();
  }

  /** The agents' registry. */
  sfs::Registry registry;
};

/**
 * Traffic over a registry of its own, its agents' claims given a vehicle's
 * planner gap and let-off, as a fleet of vehicles fills them, when they're
 * scheduled or checked.
 */
class TestTraffic : private AgentEntities, public Traffic
{
public:
  TestTraffic() : Traffic(registry) {}

  void cooperate(AgentId a, AgentId b, bool on)
  {
    if (on)
      registry.getEntity(a).addRelation<sfs::NavPairedWith>(
          registry.getEntity(b));
    else
      registry.getEntity(a).removeRelation<sfs::NavPairedWith>();
  }

  Crossing crossing(AgentId id, TrafficClaim way, bool onTheWay = true)
  {
    asVehicle(way);
    return Traffic::crossing(id, way, onTheWay);
  }

  void schedule()
  {
    for (sfs::NavTrafficState& state : registry.query<sfs::NavTrafficState>())
      asVehicle(state.claim);

    Traffic::schedule();
  }

private:
  static void asVehicle(TrafficClaim& c)
  {
    c.escapeReach = vehicle::ESCAPE_REACH;
    c.gap = vehicle::Tunables{}.gap;
  }
};

/**
 * An agent driving along +x or -x: its claim for `ahead` seconds, a 5 x 2.6 m
 * footprint a metre apart.
 * @param x0 Where it is along x.
 * @param y Its line.
 * @param dir 1 along +x, -1 along -x.
 * @param speed Its speed in m/s.
 * @param priority Its rank's first key.
 * @param ahead Seconds it claims.
 * @return Its claim.
 */
TrafficClaim along(float x0,
                   float y,
                   float dir,
                   float speed,
                   int priority = 0,
                   float ahead = 8.0f)
{
  TrafficClaim c;
  c.priority = priority;
  c.body = {{{x0, y}, {2.5f, 1.3f}, dir > 0 ? 0.0f : PI}};

  for (float s = 1.0f; s <= speed * ahead; s += 1.0f)
  {
    TrafficSample t;
    t.s = s;
    t.enter = s / speed - 0.3f;
    t.exit = s / speed + 0.3f;
    t.boxes = {{{x0 + dir * s, y}, {2.5f, 1.3f}, c.body[0].heading}};
    c.ahead.push_back(t);
  }

  return c;
}

/**
 * A claim with a stopping stretch on along its heading, a box a metre apart:
 * the way it goes on before it can stand, braking now.
 * @param c The claim.
 * @param length The stretch's length in metres.
 * @return The claim with its stretch.
 */
TrafficClaim withStretch(TrafficClaim c, float length)
{
  const Footprint here = c.body.front();
  const glm::vec2 on = sfs::math::directionOf(here.heading);
  c.here = c.body.size();

  for (float s = 1.0f; s <= length; s += 1.0f)
    c.body.push_back({here.centre + s * on, here.half, here.heading});

  return c;
}

/**
 * One driving up +y from (10, -14): across the way along y = 0.
 * @param priority Its rank's first key.
 * @return Its claim.
 */
TrafficClaim crossing(int priority = 0)
{
  TrafficClaim c;
  c.priority = priority;
  c.body = {{{10, -14}, {2.5f, 1.3f}, 0.5f * PI}};

  for (float s = 1; s <= 16; s += 1)
    c.ahead.push_back({.boxes = {{{10, -14 + s}, {2.5f, 1.3f}, 0.5f * PI}},
                       .enter = s / 2 - 0.3f,
                       .exit = s / 2 + 0.3f,
                       .s = s});

  return c;
}
} // namespace

int main()
{
  TEST("head-on, the same priority: the lower id goes first, the other "
       "keeps out of its reservation")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2);
    t.claim(2) = along(30, 0, -1, 2);
    t.schedule();
    CHECK(t.scheduleOf(1).why == Why::None);
    CHECK(t.scheduleOf(2).why == Why::Reserved);
    CHECK(t.scheduleOf(2).by == 1u);
    CHECK(t.ranksAbove(1, 2));
  }

  TEST("priority ranks first whatever the ids, the same every frame")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2, 0);
    t.claim(2) = along(30, 0, -1, 2, 5);

    for (int frame = 0; frame < 3; ++frame)
    {
      t.schedule();
      CHECK(t.scheduleOf(2).why == Why::None);
      CHECK(t.scheduleOf(1).why == Why::Reserved);
    }
  }

  TEST("a crossing: the lower one stands with its body clear of the "
       "higher's reservation")
  {
    TestTraffic t;
    // Along y = 0.
    t.claim(1) = along(0, 0, 1, 2);
    t.claim(2) = crossing();
    t.schedule();
    const auto b = t.scheduleOf(2);
    CHECK(b.why == Why::Reserved);
    CHECK(!b.inTheWay);
    CHECK(-14 + b.stopAt + 2.5f < -1.3f);
  }

  TEST("never stands in a no-wait place (a gateway)")
  {
    TestTraffic t;
    t.setNoWait([](glm::vec2 p) { return p.y > -8.0f && p.y < -4.0f; });
    t.claim(1) = along(0, 0, 1, 2);
    t.claim(2) = crossing();
    t.schedule();
    const auto b = t.scheduleOf(2);
    CHECK(b.why == Why::Reserved);
    CHECK(-14 + b.stopAt + 2.5f <= -8.0f);
  }

  TEST("a no-wait place is judged by the whole body: its middle and every "
       "corner")
  {
    const auto beyondX = [](glm::vec2 p) { return p.x > 10.0f; };
    const std::vector<Footprint> clear = {{{5, 0}, {2.5f, 1.3f}, 0.0f}};
    const std::vector<Footprint> noseIn = {{{8, 0}, {2.5f, 1.3f}, 0.0f}};
    const std::vector<Footprint> turned = {{{8, 0}, {2.5f, 1.3f}, 0.5f * PI}};
    CHECK(!inNoWait(clear, beyondX));
    CHECK(inNoWait(noseIn, beyondX));
    CHECK(!inNoWait(turned, beyondX));
    CHECK(!inNoWait(noseIn, {}));
    // A second box, a trailer, in the place counts too.
    std::vector<Footprint> towing = clear;
    towing.push_back({{11, 0}, {0.5f, 0.5f}, 0.0f});
    CHECK(inNoWait(towing, beyondX));
  }

  TEST("already in the higher one's way with nowhere clear: in the way "
       "(a wait spot); the higher one stands for its body")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2);
    // Nose to nose in an aisle.
    t.claim(2) = along(8, 0, -1, 2);
    t.schedule();
    CHECK(t.scheduleOf(2).inTheWay);
    CHECK(t.scheduleOf(1).why == Why::Body);
    CHECK(t.scheduleOf(1).by == 2u);
    CHECK(t.reservedAbove(2).size() > 1u);
  }

  TEST("one crossing in front of a higher one that stands for its body "
       "carries on through")
  {
    TestTraffic t;
    // The higher one, its way along y = 0 through the crossing one's body.
    t.claim(1) = along(4, 0, 1, 2, 5);
    TrafficClaim c;
    c.body = {{{12, 0}, {2.5f, 1.3f}, 0.5f * PI}};

    for (float s = 1; s <= 16; s += 1)
      c.ahead.push_back({.boxes = {{{12, s}, {2.5f, 1.3f}, 0.5f * PI}},
                         .enter = s / 2 - 0.3f,
                         .exit = s / 2 + 0.3f,
                         .s = s});

    t.claim(2) = c;
    t.schedule();
    CHECK(t.scheduleOf(1).why == Why::Body);
    CHECK(t.scheduleOf(2).why == Why::None);
    CHECK(!t.scheduleOf(2).inTheWay);
  }

  TEST("a static obstacle on its way is planned round, whatever its rank")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2, 0);
    TrafficClaim parked;
    parked.priority = 9;
    parked.standing = true;
    parked.solid = true;
    parked.body = {{{10, 0}, {2.5f, 1.3f}, 0.0f}};
    t.claim(2) = parked;
    t.schedule();
    CHECK(t.scheduleOf(1).why == Why::Solid);
    CHECK(t.scheduleOf(1).by == 2u);
    CHECK(t.scheduleOf(1).stopAt + 2.5f < 10.0f - 2.5f);
  }

  TEST("following the same way at a distance: nobody stands")
  {
    TestTraffic t;
    t.claim(1) = along(20, 0, 1, 2);
    t.claim(2) = along(0, 0, 1, 2);
    t.schedule();
    CHECK(t.scheduleOf(1).why == Why::None);
    // Only ever short of the one in front's body: a following distance.
    CHECK(t.scheduleOf(2).why == Why::None ||
          (t.scheduleOf(2).why == Why::Body && t.scheduleOf(2).stopAt > 10));
  }

  TEST("a cooperating pair (an escort) is left to keep its own spacing: "
       "met head-on, the lower one stands only while unpaired")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2);
    t.claim(2) = along(12, 0, -1, 2);
    t.schedule();
    CHECK(t.scheduleOf(2).why != Why::None);
    t.cooperate(1, 2, true);
    t.schedule();
    CHECK(t.scheduleOf(2).why == Why::None);
  }

  TEST("a pair is read from its source's end: one paired with another and "
       "the target of a third still keeps its own spacing with the other")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2);
    t.claim(2) = along(12, 0, -1, 2);
    t.claim(3) = along(0, 50, 1, 2);
    t.cooperate(2, 1, true);
    t.cooperate(3, 2, true);
    t.schedule();
    CHECK(t.scheduleOf(2).why == Why::None);
  }

  TEST("a narrow place is held by one at a time: the other, higher too, "
       "waits outside it till it's out")
  {
    // A narrow stretch x 10..20 along y = 0; 2 is in it, 1 comes the other
    // way, ranked higher.
    const auto lane = [](float from, float to)
    { return TrafficZone{.from = from, .to = to}; };
    TestTraffic t;
    TrafficClaim in = along(14, 0, 1, 1, 0, 4);
    TrafficZone z = lane(0, 6);

    for (float x = 14; x <= 20; x += 1)
      z.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

    in.zones = {z};
    t.claim(2) = in;
    // 2 came first, so it holds it.
    t.schedule();
    TrafficClaim out = along(36, 0, -1, 2, 5);
    TrafficZone w = lane(10, 26);

    for (float x = 26; x >= 10; x -= 1)
      w.area.push_back({{x, 0}, {2.5f, 1.3f}, PI});

    out.zones = {w};
    t.claim(1) = out;
    t.schedule();
    CHECK(t.holdsZone(2));
    CHECK(!t.holdsZone(1));
    const auto s1 = t.scheduleOf(1);
    CHECK(s1.why == Why::Zone || s1.why == Why::Body);
    CHECK(36 - s1.stopAt - 2.5f > 20.0f + 2.5f);
    // With 2 out of it, 1 is granted it.
    t.claim(2) = along(40, 8, 1, 1, 0, 4);
    t.schedule();
    CHECK(!t.holdsZone(2));
    t.schedule();
    CHECK(t.holdsZone(1));
    CHECK(t.scheduleOf(1).why == Why::None);
  }

  TEST("one standing for good in a narrow place holds none of it: one "
       "coming to it, ranked below, stands for its body and plans round it, "
       "never waiting for the place")
  {
    // A narrow stretch x 10..20 along y = 0: 2 drives into it and holds it,
    // then stands there for good with nothing to do.
    TestTraffic t;
    TrafficClaim in = along(14, 0, 1, 1, 5, 4);
    TrafficZone z{.from = 0, .to = 6};

    for (float x = 14; x <= 20; x += 1)
      z.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

    in.zones = {z};
    t.claim(2) = in;
    t.schedule();
    CHECK(t.holdsZone(2));
    TrafficClaim parked;
    parked.priority = 5;
    parked.standing = true;
    parked.solid = true;
    parked.body = {{{17, 0}, {2.5f, 1.3f}, 0.0f}};
    t.claim(2) = parked;
    TrafficClaim out = along(36, 0, -1, 2, 0);
    TrafficZone w{.from = 10, .to = 26};

    for (float x = 26; x >= 10; x -= 1)
      w.area.push_back({{x, 0}, {2.5f, 1.3f}, PI});

    out.zones = {w};
    t.claim(1) = out;
    // Scheduled twice, so what 2 lets go of is let go whichever is ranked
    // first.
    t.schedule();
    t.schedule();
    CHECK(!t.holdsZone(2));
    CHECK(t.scheduleOf(1).why == Why::Solid);
    CHECK(t.scheduleOf(1).by == 2u);
  }

  TEST("never hold-and-wait: a narrow place it stands short of is given "
       "up")
  {
    // 2 drives +x along y = 0 toward a narrow stretch x 12..30; granted
    // while nothing's in its way.
    TestTraffic t;
    TrafficClaim c = along(0, 0, 1, 2);
    TrafficZone z{.from = 12, .to = 30};

    for (float x = 12; x <= 30; x += 1)
      z.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

    c.zones = {z};
    t.claim(2) = c;
    t.schedule();
    CHECK(t.holdsZone(2));
    // A higher one stands across its way at x = 8: it stands short of it,
    // and of the narrow place, which it gives up.
    TrafficClaim across;
    across.priority = 5;
    across.standing = true;
    across.body = {{{8, 0}, {2.5f, 1.3f}, 0.5f * PI}};
    t.claim(1) = across;
    t.claim(2) = c;
    t.schedule();
    CHECK(t.scheduleOf(2).why != Why::None);
    CHECK(t.scheduleOf(2).stopAt < 12.0f);
    CHECK(!t.holdsZone(2));
  }

  TEST("waiting for a narrow place in its holder's way out, with nowhere "
       "clear short of it: the waiter moves off, the holder never does; a "
       "waiter that can't move off has the holder move off instead")
  {
    // 2, the lower, is in a narrow stretch x 0..30 along y = 0 going +x; 1,
    // the higher, stands at its far mouth at x 36 to come the other way.
    for (const bool cantMoveOff : {false, true})
    {
      TestTraffic t;
      TrafficClaim in = along(10, 0, 1, 4);
      TrafficZone z{.from = 0, .to = 20};

      for (float x = 10; x <= 30; x += 1)
        z.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

      in.zones = {z};
      t.claim(2) = in;
      t.schedule();
      CHECK(t.holdsZone(2));
      TrafficClaim out = along(36, 0, -1, 2, 5);
      out.cantMoveOff = cantMoveOff;
      TrafficZone w{.from = 1, .to = 16};

      for (float x = 35; x >= 20; x -= 1)
        w.area.push_back({{x, 0}, {2.5f, 1.3f}, PI});

      out.zones = {w};
      t.claim(1) = out;
      t.claim(2) = in;

      for (int frame = 0; frame < 2; ++frame)
        t.schedule();

      // 1 stands in 2's way out of the lane, all its way to the lane in 2's
      // ground: it gets out of the way to a wait spot, as a driver at a
      // single-track lane's mouth backs off for the one coming out.
      const auto s1 = t.scheduleOf(1);
      CHECK(s1.why == Why::Zone);
      CHECK(s1.by == 2);
      CHECK(s1.inTheWay);
      // 2 isn't held by 1's reservation, as 1 waits for it, only by its body.
      // It doesn't move off too while 1 can, so they're never both off to
      // wait spots at once; when 1 can't, 2 must, or each waits on the other.
      const auto s2 = t.scheduleOf(2);
      CHECK(s2.why == Why::Body);
      CHECK(s2.inTheWay == cantMoveOff);
    }
  }

  TEST("a narrow place one ranked below holds but isn't committed to yet is "
       "given up to a higher one that comes to it")
  {
    // A narrow stretch x 20..30 along y = 0. 2, ranked lower, comes along +x
    // from x 0 and is granted it while nobody else wants it.
    TrafficZone east{.from = 20, .to = 30};
    TrafficZone west{.from = 20, .to = 30};

    for (float x = 20; x <= 30; x += 1)
    {
      east.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});
      west.area.push_back({{50 - x, 0}, {2.5f, 1.3f}, PI});
    }

    TestTraffic t;
    TrafficClaim low = along(0, 0, 1, 2);
    low.zones = {east};
    t.claim(2) = low;
    t.schedule();
    CHECK(t.holdsZone(2));
    // 1, ranked higher, comes the other way from x 50: 2's body and stopping
    // stretch aren't in the stretch yet, so it gives it up and waits.
    TrafficClaim high = along(50, 0, -1, 2, 5);
    high.zones = {west};
    t.claim(1) = high;
    t.claim(2) = low;
    t.schedule();
    CHECK(t.holdsZone(1));
    CHECK(!t.holdsZone(2));
    CHECK(t.scheduleOf(2).why == Why::Zone);
    CHECK(t.scheduleOf(2).by == 1u);
    CHECK(t.scheduleOf(1).why == Why::None);
  }

  TEST("a narrow place is contended once the claim's body reaches its "
       "ground, before its reference point does")
  {
    // Along +x from x 0 at 2 m/s for 8 s: its last sample's middle is at
    // x 16 and its body reaches x 18.5.
    for (const float start : {20.0f, 22.0f})
    {
      TrafficZone z{.from = start, .to = start + 10};

      for (float x = start; x <= start + 10; x += 1)
        z.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

      TestTraffic t;
      TrafficClaim c = along(0, 0, 1, 2);
      c.zones = {z};
      t.claim(1) = c;
      t.schedule();
      // A stretch starting at x 20 comes within the body's reach, at 17.5;
      // one starting at x 22 doesn't, at 19.5.
      CHECK(t.holdsZone(1) == (start < 21.0f));
    }
  }

  TEST("waiting for a narrow place, it stands at the last point short of it "
       "where its body is clear of all the holder's ground, its way on "
       "included")
  {
    // 2 holds a narrow stretch x 10..30 along y = 0, in it and driving out
    // along -x to x 4, then turning off north up x = 4: all its ground. 1,
    // ranked higher, comes along +x from x -6 to the stretch.
    TestTraffic t;
    TrafficClaim holder = along(20, 0, -1, 2);
    TrafficZone held{.from = 0, .to = 10};

    for (float x = 20; x >= 10; x -= 1)
      held.area.push_back({{x, 0}, {2.5f, 1.3f}, PI});

    for (float y = 1; y <= 20; y += 1)
      holder.way.push_back({{4, y}, {2.5f, 1.3f}, 0.5f * PI});

    holder.zones = {held};
    t.claim(2) = holder;
    t.schedule();
    CHECK(t.holdsZone(2));
    TrafficClaim waiter = along(-6, 0, 1, 2, 5);
    TrafficZone wanted{.from = 16, .to = 36};

    for (float x = 10; x <= 30; x += 1)
      wanted.area.push_back({{x, 0}, {2.5f, 1.3f}, 0.0f});

    waiter.zones = {wanted};
    t.claim(1) = waiter;
    t.claim(2) = holder;
    t.schedule();
    const auto s1 = t.scheduleOf(1);
    CHECK(s1.why == Why::Zone);
    CHECK(s1.by == 2u);
    CHECK(!s1.inTheWay);
    // Its front stands clear of the holder's way north at x 1.5 by the
    // margin, within a sample of it, not just short of the stretch at x 7.5.
    const float front = -6 + s1.stopAt + 2.5f;
    CHECK(front + t.margin() <= 1.5f);
    CHECK(front >= 1.5f - t.margin() - 1.0f);
  }

  TEST("the wait-for graph: each cycle found once, from its lowest id; "
       "chains and self-waits are no cycle")
  {
    const auto cycles = Traffic::cycles(
        {{1, 2}, {2, 3}, {3, 1}, {4, 1}, {5, 6}, {7, 8}, {8, 7}, {9, 9}});
    CHECK(cycles.size() == 2u);

    if (cycles.size() == 2u)
    {
      CHECK(cycles[0] == std::vector<AgentId>({1, 2, 3}));
      CHECK(cycles[1] == std::vector<AgentId>({7, 8}));
    }

    CHECK(Traffic::cycles({{1, 2}, {2, 3}}).empty());
  }

  TEST("waitsOn: one held still short of another is its edge; one moving or "
       "slowing only has none")
  {
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2);
    TrafficClaim held = along(30, 0, -1, 2);
    held.still = true;
    t.claim(2) = held;
    t.schedule();
    // Its stop is ahead of it, not where it stands: slowing, not held.
    CHECK(t.scheduleOf(2).why == Why::Reserved);
    const bool atStop = t.scheduleOf(2).stopAt <= held.s + 0.5f;
    CHECK(t.waitsOn(2) == (atStop ? 1u : 0u));
    CHECK(t.waitsOn(1) == 0u);
    TrafficClaim moving = along(30, 0, -1, 2);
    t.claim(2) = moving;
    t.schedule();
    CHECK(t.waitsOn(2) == 0u);
  }

  TEST("a crossing the higher one will have cleared in time: the lower one "
       "eases off to reach its stop as it clears, never past its stop")
  {
    TestTraffic t;
    // The higher one goes along x at 2 m/s through x 10; the lower one goes
    // along y at 2 m/s through y 0, 14 m off, so it would be there as the
    // higher one is.
    t.claim(1) = along(0, 0, 1, 2, 5);
    // Its stop is short of the crossing.
    t.claim(2) = crossing();
    t.schedule();
    const auto s = t.scheduleOf(2);
    CHECK(s.why == Why::Reserved);
    CHECK(s.by == 1u);
    CHECK(std::isfinite(s.easeTo));
    CHECK(s.easeTo > 0.0f);
    CHECK(s.stopAt < 14.0f);
    // The higher one standing on the crossing: no telling when it's clear,
    // so no easing.
    TrafficClaim stands = along(0, 0, 1, 2, 5);
    stands.still = true;
    stands.standing = true;
    stands.body = {{{10, 0}, {2.5f, 1.3f}, 0.0f}};
    stands.ahead.clear();
    t.claim(1) = stands;
    t.claim(2) = crossing();
    t.schedule();
    CHECK(!std::isfinite(t.scheduleOf(2).easeTo));
  }

  TEST("one ahead in another's stopping stretch, going on away from it, "
       "isn't stood for it, whatever the ranks; the one behind stands short "
       "of its body")
  {
    // The one behind at x 0 doing 10 m/s, its stopping stretch reaching 25 m
    // on, over the one in front at x 20 doing 2 m/s the same way.
    for (const bool behindFirst : {true, false})
    {
      TestTraffic t;
      const TrafficClaim behind =
          withStretch(along(0, 0, 1, 10, behindFirst ? 5 : 0), 25);
      t.claim(1) = along(20, 0, 1, 2, behindFirst ? 0 : 5);
      t.claim(2) = behind;
      t.schedule();
      CHECK(t.bodyOf(2).size() == behind.body.size());
      CHECK(t.bodyOf(3).empty());
      const auto front = t.scheduleOf(1);
      CHECK(front.why == Why::None);
      CHECK(!front.inTheWay);
      const auto back = t.scheduleOf(2);
      CHECK(back.why == Why::Body || back.why == Why::Reserved);
      CHECK(back.by == 1u);
      CHECK(back.stopAt + 2.5f < 20.0f - 2.5f);
    }
  }

  TEST("head-on, one in the other's stopping stretch coming toward it still "
       "stands for it, and the other for its body")
  {
    TestTraffic t;
    t.claim(1) = withStretch(along(0, 0, 1, 10, 5), 25);
    t.claim(2) = along(20, 0, -1, 2);
    t.schedule();
    CHECK(t.scheduleOf(1).why == Why::Body);
    CHECK(t.scheduleOf(1).by == 2u);
    CHECK(t.scheduleOf(2).why != Why::None);
    CHECK(t.scheduleOf(2).by == 1u);
    CHECK(t.scheduleOf(2).stopAt <= 0.0f);
  }

  TEST("standing touching one standing still: its way out of the touch "
       "isn't held by that body (the planner's let-off, ESCAPE_REACH), its "
       "way into it further on still is")
  {
    // Its front 1.5 m into the back of a solid one, driving away from it
    // along -x, still in it its first metre: let off.
    TrafficClaim stood;
    stood.priority = 9;
    stood.standing = true;
    stood.solid = true;
    stood.body = {{{3.5f, 0}, {2.5f, 1.3f}, 0.0f}};
    {
      TestTraffic t;
      TrafficClaim out = along(0, 0, -1, 2);
      out.still = true;
      // Its way was planned out of the touch.
      out.start = out.body;
      t.claim(1) = out;
      t.claim(2) = stood;
      t.schedule();
      CHECK(t.scheduleOf(1).why == Why::None);
      CHECK(t.waitsOn(1) == 0u);
    }
    // Its way on into it, past the let-off: held, planned round.
    {
      TestTraffic t;
      TrafficClaim into = along(0, 0, 1, 2);
      into.still = true;
      t.claim(1) = into;
      t.claim(2) = stood;
      t.schedule();
      CHECK(t.scheduleOf(1).why == Why::Solid);
    }
    // Its way started clear of it, beside it, and only came into the touch,
    // standing at once there: not let off, held, planned round.
    {
      TestTraffic t;
      TrafficClaim in = along(0, 0, -1, 2);
      in.still = true;
      in.start = {{{0, 4.0f}, {2.5f, 1.3f}, PI}};
      t.claim(1) = in;
      t.claim(2) = stood;
      t.schedule();
      CHECK(t.scheduleOf(1).why == Why::Solid);
      CHECK(t.scheduleOf(1).by == 2u);
    }
    // Moving, never let off: one passing close is held as ever.
    {
      TestTraffic t;
      t.claim(1) = along(0, 0, -1, 2);
      t.claim(2) = stood;
      t.schedule();
      CHECK(t.scheduleOf(1).why == Why::Solid);
    }
  }

  TEST("half across a higher one's way when its reservation comes: on its "
       "way out it's never held standing in its way; it goes on out and "
       "the higher one stands short of its way out")
  {
    // The higher one along y = 0; the lower one moving up +y at x = 10, its
    // body over the higher one's way.
    const auto halfAcross = []
    {
      TrafficClaim c;
      c.body = {{{10, -0.5f}, {2.5f, 1.3f}, 0.5f * PI}};

      for (float s = 0; s <= 10; s += 1)
        c.ahead.push_back(
            {.boxes = {{{10, -0.5f + s}, {2.5f, 1.3f}, 0.5f * PI}},
             .enter = s / 2 - 0.3f,
             .exit = s / 2 + 0.3f,
             .s = s});

      return c;
    };
    TestTraffic t;
    t.claim(1) = along(0, 0, 1, 2, 5);
    t.claim(2) = halfAcross();
    t.schedule();
    CHECK(t.scheduleOf(2).why == Why::None);
    CHECK(!t.scheduleOf(2).inTheWay);
    CHECK(t.scheduleOf(1).why == Why::Body);
    CHECK(t.scheduleOf(1).by == 2u);
    CHECK(t.scheduleOf(1).stopAt + 2.5f < 10.0f - 1.3f);
  }

  TEST("a way planned for a lower one, checked against the higher ones' "
       "reservations as planned: one with a clear place to wait short of "
       "them isn't crossing; one that would be held in a higher one's way "
       "is, and whose")
  {
    TestTraffic t;
    // The higher one along y = 0; the lower one up +y from y = -14, across
    // y = 0: it can wait short of it.
    t.claim(1) = along(0, 0, 1, 2, 5);
    TrafficClaim way = crossing();
    way.still = true;
    CHECK(t.crossing(2, way).at < 0);
    // Standing in its way, not leaving it: held there at once.
    TrafficClaim in;
    in.still = true;
    in.body = {{{10, 0}, {2.5f, 1.3f}, 0.5f * PI}};

    for (float s = 0; s <= 12; s += 1)
      in.ahead.push_back({.boxes = {{{10, s}, {2.5f, 1.3f}, 0.5f * PI}},
                          .enter = s / 2 - 0.3f,
                          .exit = s / 2 + 0.3f,
                          .s = s});

    // Ranked as it is.
    t.claim(2) = in;
    const Traffic::Crossing x = t.crossing(2, in);
    CHECK(x.at >= 0);
    CHECK(x.by == 1u);
    // Leaving it for a wait spot, its way out doesn't hold it.
    in.leaving = 1;
    CHECK(t.crossing(2, in).at < 0);
    // Another higher one's way it would run into, with nowhere clear between
    // the two, does.
    t.claim(3) = along(4, 5.5f, 1, 2, 4);
    const Traffic::Crossing y = t.crossing(2, in);
    CHECK(y.at > 0);
    CHECK(y.by == 3u);
    // A lower one's way never holds it.
    t.claim(3) = along(4, 5.5f, 1, 2, -1);
    CHECK(t.crossing(2, in).at < 0);
    // Clear between the two: a trip waits there; a way to a wait spot waits
    // only where it starts, so it's crossing.
    t.claim(3) = along(4, 10.0f, 1, 2, 4);
    CHECK(t.crossing(2, in).at < 0);
    const Traffic::Crossing z = t.crossing(2, in, false);
    CHECK(z.at > 0);
    CHECK(z.by == 3u);
  }

  return testing::report("trafficTests");
}
