# Navigation (AI agents)

`NavigationSystem` plans and drives AI agents round a 3D scene: a car going
to a garage, a van fetching a trailer, several vehicles meeting in a car park.
You tell an agent where to go; it finds the way round the scene's colliders on
the [planning scheduler](scheduler.md) (one worker pool, deadline first),
drives it, and keeps out of the others' way by priority when they meet. Only
vehicles are built so far; the code leaves room for walkers later.

It is the textbook stack, the one ROS Nav2's Smac planner runs, so nothing in
it is specific to one game:

1. a **costmap** of what's solid, built by navigation itself from the scene's
   collider components (no physics engine needed): a distance field over the
   ground in tiles, kept current as colliders move, and an overlay of the
   agents standing about;
2. on roads, a game's own **lane graph** (Nav2's Route Server): a graph search
   over the lanes, the planner only getting on, round what stands too near a
   lane, and getting off ([lane graphs](lanes.md));
3. off them, **two tiers**, as shipped planners run hybrid A\* only where it's
   needed: the direct continuous-curvature curve to the goal; else a coarse
   route down a cost-aware 2D field over the same costmap, curves along it,
   and a **hybrid A\*** (Dolgov et al. 2010; Nav2 Smac) only in bounded areas
   where the curves fail. Its cost is metres times penalties derived from the
   vehicle's properties, its guide the most of a Dubins or Reeds-Shepp
   distance table and that 2D field, with analytic continuous-curvature shots
   to its target;
4. a **smoother** to a curvature-continuous path, a **speed profile** that
   gives it speed and time, and a **follower** that drives it exactly.

Every check of whether something touches, the planner's, the stand checks, a
game's look-ahead and the tests' oracle, is one check (`RigCheck`): a broad
phase of reads from the distance field, then the exact 3D test of the
vehicle's boxes, stood at the ground's tilt, against the shapes near it.

## Turning it on

List `NavigationSystem` among the scene's systems (Scene Settings → Systems →
**Add System** → *Engine:* NavigationSystem, or
`"systems": ["sfs::NavigationSystem", ...]` in the scene file). A scene with
physics lists it after `PhysicsSystem3D`; a scene without physics plans round
its colliders just the same, because collider components are core data. Like
physics it only exists while the scene plays.

Game code uses it through its [facility](../facilities/index.md),
`navigation()`, on every system, service, game object and scene: orders for
its agents, what they're doing, and the world they plan in. Orders take
effect at once and read back in the same step (`navigation().path(agent)` is
the path just set). Without the system the facility's commands do nothing and
its queries give empty answers, with one warning a run
(`navigation().available()` tells).

## What's solid: the costmap

### Where it comes from

Every entity with a `BoxCollider3DComponent`, `SphereCollider3DComponent` or
`CapsuleCollider3DComponent` is an obstacle when its collider isn't a trigger,
is on a layer the agents use, and is static (no `RigidBody3DComponent`) or
kinematic (`kinematic = true`). Dynamic bodies are left out, and so is every
part of an agent: the agent, everything below it, and what it tows. A crate
standing on the ground is solid; the same crate hitched to a forklift is the
forklift's own part; set down again, it is solid again. The costmap without it
is built in the background, and the agent's own plans wait the frame or two that
takes, so an order given as it hitches never finds the crate in its way.

A kinematic door that swings, an edited collider, a hitch or an unhitch are all
picked up by themselves. Only what changed is read and rebuilt, in the
background: plans already under way keep the costmap they started with, and
plans started afterwards go by the new one. The profiler counts
`navigation/obstacles changed` each update
([profiling](../profiling/index.md)).

A shape whose underside is 2 m or more above the ground, such as a roof or a
beam, only gets in the way of a vehicle taller than that underside
(`CostmapSettings::overheadAbove`).

The shapes' heights are measured over the ground `setGround(ground)` gives,
level at 0 until it's set: a shared `nav::Ground` (`heightAt(point)`, and
`reliefIn(area)`, bounds on its lowest and highest heights and steepest slope).
`nav::LevelGround(height)` is flat, and `nav::FunctionGround(height, steepest)`
a formula with the steepest slope it has. It's read from planning threads and
never changes once given. A game whose ground changes in play sets it again:
every obstacle is read again over it, and plans already under way keep the
snapshot, and so the ground, they started with.

### Reading it

The costmap (`nav::CostmapSnapshot`, `costmap.h`) is immutable and can be read
from any thread. Tests and tools build one directly:

```cpp
std::vector<sfs::nav::Shape> walls = makeArena();
auto map = sfs::nav::Costmap::build(std::move(walls));      // level ground
auto next = sfs::nav::Costmap::update(map, changes, ground); // what changed
```

`navigation().shapes(rect)` lists the obstacle shapes whose footprints meet an
area, with their height bands, by entity and part: what a game reads of
what's solid somewhere (an outline to trace, a spot to pick), from the same
costmap the agents plan over.

### Standing agents: the overlay

Moving agents never go into the costmap: they keep out of each other by
traffic (below). An agent standing still past `parkedAfter`, a stuck one, and
one standing while its game plans its way are solid to the others' plans, in
an overlay (`nav::Overlay`): a short list of their shapes laid on top of the
costmap, checked by the same broad and narrow phase, with a bucket grid once
it's long. `navigation().worldFor(agent, ask)` is the world one agent's plans
see: the scene's costmap with the other standing agents in its overlay.

## The one check

`nav::vehicle::RigCheck` (`rig.h`) is made once from a request and checks
everything the vehicle does: standing at a pose, moving between two, a whole
way. It reads the request's costmap and overlay only. It is exact to the
vehicle's boxes, so a vehicle fits through any gap wider than itself by a
little over 2 mm, and shapes that only meet are apart. A touch is named
(`nav::Hit`: the entity, the part, a point on the ground). Ask it rather than
writing a collision test of your own.

A game asks it through the planner's free functions or keeps one:

- `nav::vehicle::touches(request, pose, hitch)` is THE stand-here check: what
  the vehicle standing at `pose` touches (its trailer at `hitch` when given).
  The planner starts by it and refuses a goal by it ("something stands where
  it's to stop"), so a game choosing a spot to stop at asks this with the
  request it plans with, never a check of its own.
- `nav::vehicle::touchesAlong(request, from, hitch, segments, endAgainst)` is
  THE check of a way the game laid itself (a patrol route, its own eased
  curves sampled into segments, a straight onto a hitch): the planner's own
  final check, either gear. A way that ends against what it's meant to meet
  (backing onto a trailer's drawbar) names those entities in `endAgainst`: in
  its last `ESCAPE_REACH` metres touches with them are let off, and with
  nothing else. It returns where the way first touches (metres along it), or
  nothing when it's clear. A live look-ahead, every frame as the vehicle
  drives, uses the overload taking a `RigCheck` made once and kept.
- `nav::vehicle::drivenSteps(poses, along, gears)` is THE form a game checks
  the points it was handed in (its route, its look-ahead): from each point to
  the next, the curvature that turns it from one heading to the next over the
  step, in the later point's gear.

### Getting out of a touch

A way out of a touch at its start goes by the textbook rule for getting out
of contact, within `vehicle::ESCAPE_REACH` (3 m): each step may touch only the
shapes the vehicle stood touching where the way started (every one the
stand-here check finds there, its trailer's included), and where the step
ends it may stand no deeper in any of them than it stood at the start, give
or take a millimetre of rounding. The bound is the start's depth, never the
last step's, so a way can't creep in a little at a time. A shape a step ends
clear of is let off no more, and the way out is over once every one is.
Shapes are judged one by one, not by entity: a fence of posts and rails in one
entity lets off only the rail the car stands against, so a turn from beside it
can't swing into the rail round the corner. Depth is the exact 3D overlap
depth (`nav::Overlap::depth`).

The search, the smoother, the final check and `touchesAlong()` share the rule
through their one walk (`RigCheck::walk()`), which takes each step out by
`RigCheck::escapeStep()`. A game checking a way of its own step by step uses
the same calls: `RigCheck::letOffAt()` where the way starts, then
`escapeStep()` for each step, keeping `cleared`, until it answers `Out`.

A way planned again from a stand within its reach, as when a car stopped for
traffic sets off again, would let each restart in by the rounding again. A
result carries the shapes and depths its way out was held to
(`PlanResult::startIn`); handed on as `PlanRequest::startIn`, a shape the
restart touches no deeper than that is held to the earlier depth. The fleet
does it for its own agents.

## An agent

Give the entity:

| Component | Why |
| --- | --- |
| `NavAgentComponent` | it's an agent: how it searches, what it collides with, its rank in traffic and how it prices a route |
| `VehicleComponent` (kind `"vehicle"`) | its model: an `AssetRef<sfs::VehicleSpec>` (a `.asset` shared by every vehicle of the model) |
| Colliders (box, sphere or capsule, on it or entities below it) | its shape: the planner checks the boxes bounding them, heights included (`nav::specOf()`) |
| `RigidBody3DComponent`, `kinematic` on | in a scene with physics, so physics sees it move (turn on `touchStatic` to hear what it touches) |

What an agent plans by comes from its kind (`nav::AgentKind::paramsOf()`, the
vehicle kind's reading its `VehicleComponent`), and its boxes from its
colliders, measured the same way for every kind (`nav::specOf()`): the
colliders of its entity and everything below it, what it tows rigidly among
them, and a towed trailer's from its axle. A vehicle agent with no
`VehicleComponent`, or one whose spec is unset or can't be read, is left out
with an error in the log.

`NavAgentComponent`'s fields (navigation only, no vehicle numbers):

| Field | Meaning |
| --- | --- |
| `kind` | the agent kind: `"vehicle"` |
| `search` | the path search, by name: `"hybridAStar"` |
| `effort` | driving style, a behaviour cap: the share of what its engine, brakes and grip allow that it uses (1: flat out; 0.25: gentle) |
| `layers` | which collider layers it collides with |
| `priority` | rank in traffic: higher reserves its way first (an ambulance over a delivery van); the game writes it as its agents' tasks change, and traffic reads it live |
| `room` | metres it keeps off solids where there's room, in place of `Tunables::room` (nothing: the default; 0: none kept) |
| `reversePenalty` | how many times dearer than a second forward its plans count a second backing up, in place of the vehicle's own (nothing: `VehicleSpec::reversePenalty`): raise it for a job that should back up only to turn |

### VehicleSpec: properties, never outcomes

`sfs::VehicleSpec` (a scriptable object) holds what a vehicle model IS:

| Field | Meaning |
| --- | --- |
| `wheelbase`, `maxSteerAngle`, `steerRate` | m; degrees the steered wheels turn at most; degrees a second they turn |
| `topSpeed`, `roadSpeed`, `reverseSpeed` | m/s: the most it goes on open ground; what it travels at between jobs, the most it goes along a lane (and off the lanes too, where `topSpeed` is more); backing up |
| `power`, `mass`, `brakeForce` | kW at the wheels, kg empty, kN its brakes hold back |
| `shuttleSeconds` | driving: how long it stands at a change between forward and reverse (default 0.5 s) |
| `reversePenalty` | driving: how much dearer backing up is than going forward, besides its being slower (default 1.15, as Nav2 Smac's `reverse_penalty`) |
| `cuspPenalty` | driving: seconds every change of direction is priced at on top of the shuttle (default 0, Nav2 Smac's `change_penalty`) |
| `axle` | the middle of its fixed (rear) axle in the model's frame: the point it turns about. It faces +X |
| `mayReverse` | whether it can back up at all |

How it moves is derived from those, per agent, and derived again whenever
what it depends on changes:

| Outcome | From |
| --- | --- |
| tightest turn | `wheelbase / tan(maxSteerAngle)` |
| speeding up | power over the whole rig's mass (`2 P / (m v)` averaged to road speed), no more than the grip on its own weight allows |
| braking | `brakeForce` over the whole rig's mass, no more than the grip allows (the follower brakes and pulls away at these derived rates too) |
| cornering | grip x g, g the scene's gravity (its `sfs::Gravity` scene data, read whenever an agent's spec is set or its rig changes) |
| each of them | x `effort` |

The rig (`nav::vehicle::Rig`) comes from the game's
`navigation().setRigProvider(fn(entity) -> Rig)`, asked every update: the mass
it moves besides its own (a van towing a loaded trailer speeds up and stops
more slowly) and the grip under it (friction coefficient: tyres x surface).
Without a provider: no load, grip 0.6 (firm, dry ground).

Its `wheelbase` and `fixedAxle` are its `VehicleComponent`'s, which `WheelSystem`
works out from the spec or, where the spec's (`wheelbase`, `axle`) is 0, from
the [wheels](../ground/index.md#wheels) below it. The fixed axle (metres ahead
of the entity's origin along +X) is the agent's reference point: the fleet's
poses, paths, boxes and a trailer's `hitchBehind` are all of it, the same
point a game's own planners plan, so a game hands its paths over as they are.
A vehicle with no wheelbase isn't planned, and says so once.

**One spec.** A game's own planners derive their spec with the same
`applySpec(spec, rig, gravity)` and the same provider function, so a plan is
made with exactly the accel, brake, cornering and turning circle the follower
drives by. The derived numbers are one struct, `nav::VehicleParams` (its
boxes, turn, speeds, rates, penalties, modes and what it tows, `nav::Towed`):
the agent's `nav::AgentSpec` carries them, the planner's `VehicleModel` is
them (`modelOf(spec)`), and the follower drives by them.

**One stopping distance.** `Follower::stoppingDistance(v, brake, dt)`
(`v dt + v^2 / 2b`, and `stopSpeed()` its inverse) is what the follower
stands by; a game's look-ahead or hand-over reach calls it with the agent's
spec brake rather than its own formula.

A game extends the spec with its own kinds of vehicle, and a VehicleComponent
takes their assets:

```cpp
struct VanSpec : sfs::VehicleSpec
{
  float cargoCapacity = 2000.0f;
};
```

Live state, not authored data, is written on the agent's `NavAgentComponent`
(hidden fields), so it goes with the entity:

| Field | Written to |
| --- | --- |
| `hitch` | hitch a trailer (`NavHitch{towed, hitchBehind, drawbar, axle}`) or unhitch (`reset()`) |
| `speedCap` | drive no faster than this (m/s; 0 stands it, braking; infinity: no cap) |
| `active` | leave it out (`false`: carried by something else, switched off; not planned, moved or claimed, and not solid to the others) or take it back |

The system reads the hitch and `active` at its update; the fleet reads
`speedCap` and `priority` off the component live, whenever it plans, claims
or drives:

```cpp
auto* agent = van.getComponent<sfs::NavAgentComponent>();
agent->hitch = sfs::NavHitch{trailer, 1.0f, 4.0f};
agent->speedCap = 2.0f; // m/s, a careful pace
navigation().requestGoal(van, {.pose = {{40.0f, 12.0f}, 1.57f}});
```

`drawbar` runs from the hitch to the towed thing's axle (where it pivots) and
`axle` says how far that axle is ahead of the towed entity's origin
(negative: behind); its colliders are its boxes, measured from the axle. The
system plans the rig and writes the towed entity's transform. Its live
trailer is the one its paths were planned with: along a path, the path's own
angle on the hitch at the point it's at; by hand, `hitchStep()` from where it
was. A game that draws the towed thing reads that angle
(`navigation().hitchAngle(agent)`) rather than swinging its own copy.

How far it may fold on the hitch is worked out from the two when it's hitched
(`nav::vehicle::foldLimits()`), never said. Either way it stops short of the
angle at which their colliders would meet, so give a trailer a body and a
narrow drawbar rather than one box over both: the bare drawbar is what lets it
turn. Heights count, so a deck passes over a low chassis and meets only the
cab. Backing, it also keeps to what full lock can still bring back, with time
for the wheel to turn from one lock to the other: a short drawbar behind a
vehicle that turns wide backs at a small angle only.

Only a trailer goes on `hitch`: something that swings. Anything held rigid on
an agent (a forklift's mast, a snowplough's blade) is part of it: make it a
child of the agent (`hierarchy::setParentKeepWorld()`) and its colliders are
the agent's own, a box each. `nav::mountedBox()` measures them in the agent's
own frame, level, so each is its true size whatever the body's pitch or roll
when it's measured; every check stands the boxes on the ground per pose with
`nav::stanceOf()`. Call `navigation().refresh(agent)` after putting a part on,
taking it off or moving it. Off the agent, it's an obstacle again.

The system writes the agent's transform (and its trailer's) while it drives.
Don't move it yourself meanwhile; move it while it stands and it plans from
there next time.

## Sending it somewhere

```cpp
navigation().requestGoal(van, {.pose = {{40.0f, 12.0f}, 1.57f}}); // position, heading
```

`requestGoals` takes several goals (it goes to the cheapest) and an optional
goal test ("anywhere clear of the gate"). Each request has an id; the last one
counts. How it goes comes back as news (below).

A goal may also say how it's come to: `arriveGear` is 0 (either way, the
default), 1 (driving in forward) or -1 (backing in: a parking bay a car is
reversed into). The last stretch into the goal is then driven in that gear,
over at least the vehicle's own length. A goal is always reached exactly: to
the millimetre and the thousandth of a radian, by an analytic shot, never
within a tolerance.

```cpp
sfs::nav::AgentGoal bay{.pose = {{-8.2f, 32.0f}, 3.14159f}};
bay.arriveGear = -1; // reversed in
navigation().requestGoal(car, bay);
```

**Towed rigs back in last.** A vehicle towing a trailer drives forward, its
trailer's angle carried exactly: it swings wide past a post on the inside of a
turn, and a gate it fits through towing is found. It backs only as its last
move into a goal or to get out of where it's hemmed in, and only when `mayReverse` is on: a goal that asks for it
(`arriveGear` -1), a garage with one door that faces the wrong way to drive
into, or a spot no way forward leads to. Hemmed in where it stands, it backs
just far enough to drive off. Into a goal, it drives past, pulls up in line and
backs in, steering the opposite way first to turn the trailer and then round
after it, straight or round a corner (see [Backing a trailer
in](#backing-a-trailer-in)).

The system tells how its agents are getting on with
`sfs::nav::AgentEvent` (`engine/runtime/navigation/agentEvent.h`), an
[event](../../core/events/index.md) about one agent, sent with its entity as
it happens during the system's update: its `kind`, the `request` it's about,
the `blockers` that hem it in, and `other`, the other agent's entity (invalid
when it names none). A system that wants it makes a consumer in `create()`:

```cpp
class TaxiSystem : public sfs::System
{
protected:
  void create() override { m_agents = consumer<sfs::nav::AgentEvent>(); }

  void update(double) override
  {
    for (auto [taxi, news] : m_agents.read())
      if (news.kind == sfs::nav::AgentEvent::Kind::Arrived)
        dropOff(taxi);
  }

private:
  sfs::EventConsumer<sfs::nav::AgentEvent> m_agents;
};
```

A system after NavigationSystem in the update order hears it the same step,
one before it the next.

| `kind` | When |
| --- | --- |
| `Arrived` | it's there |
| `Blocked` | proven: no way exists. `blockers` says what hems it in; the debug view marks them |
| `Yielding`, `Resumed` | it began standing for `other`'s reservation or zone, or giving way to it, and went on once that hold had stayed gone for the fleet's `resumeAfter` (1 s), so a reservation flickering at its edge is one wait |
| `NeedsPlan` | a game's path can't go on as it was (it went to a wait spot, a static obstacle is on it, or the costmap changed under it): plan it again from where it stands |
| `GaveUp` | its search ran out of its budget (`Fleet::Settings::budgetCap`, grown `mostDoublings` times) with no way found, though none is proven not to be there: it stands till it is sent somewhere, so send it elsewhere or ask again once something has moved |

`navigation().state(entity)` says what it's doing now (Idle, Planning,
Moving, Yielding, Arrived, Blocked); `pose`, `speed`, `along`, `curvature`,
`path`, `spec`, `counters`, `footprint`, `schedule` and `solid` read the rest,
by entity. What points into the engine (`path`, `spec`) is valid for this
step only.

## How a vehicle is planned

`nav::vehicle::planNow(PlanRequest)` (`planner.h`) runs one plan on the
calling thread; the fleet and a game's own planning run it as a job on the
scheduler (`nav::vehicle::submitPlan()`).

1. **The ends.** The start is checked by the stand-here check (a start
   touching something gets out by the escape rule) and every goal too: a
   goal something stands on, or whose ground the cost layer bars, is
   `Blocked` at once, with what stands there as its blockers.
2. **Lanes or not.** In a scene with a lane graph (`setLaneGraph()`), a trip
   weighs the time by the lanes against the time of the off-lane 2D way and
   takes the quicker ([lane graphs](lanes.md)). A trip in a working mode, or to a goal test,
   never goes by them.
3. **The tiers** (below): the direct curve; else the route, curves along it
   and hybrid A\* in bounded areas, within the plan's bounds (the costmap's
   bounds and the start's and goals' boxes, grown by four turning radii). A
   request may keep its search to an area of its own (`PlanRequest::within`),
   such as one yard of a big map, so a goal out of reach is known to be
   without searching the rest; the start and goals are always in it.
4. **After the search**: the smoother over what the search built, THE check
   once more along the way laid (a touch there is a bug, logged), and the speed
   profile.

### The two tiers

1. **The direct curve.** From the start, one curve the vehicle can steer to
   each goal. Clear: that's the way (`PlanStats::plain`), with no 2D field and
   no search.
2. **The coarse route.** A 2D field of the distance to the goals is set up
   once for the plan; a start it doesn't reach is `Blocked` at once. Its
   descent from the start, each cell to the neighbour its cost came from, is
   cut to its corners by line of sight on the same cells, Theta\*'s cost-aware
   test (Nash et al. 2010): a corner skips the cells a straight line reaches
   no dearer than the route between them. Each corner faces the mean of its
   two legs; the last is the goal's pose.
   **Narrow passages.** Where the route passes nearer a solid than half a
   narrow width, the passage is measured from the shapes (the two sides'
   nearest points to each other): it's narrow when its clear width is under
   what the rig sweeps turning at the shots' gentlest level (quarter lock),
   trailer settled, so the rig can only go through
   it straight. A narrow passage gets two corners on its middle line facing
   through it: a line-up pose with its nose the rig's length short of where
   it gets narrow, so the whole rig, trailer included, is in line before it
   enters; and an exit pose with its tail at the far end. The curves stop
   at the line-up pose, the rig drives straight through to the exit (one
   check), and the curves go on from there; a bounded area searches only to
   the line-up pose, never through the gap. Where the straight through
   touches, the stretch is planned as any other.
   **Backing in.** A driver gets as close to the spot as he can, then swings
   out and backs in where the spot needs it, and backs only as far as he
   has to. Where the route runs from its goal back to a mouth, short of the
   start, nearer a solid than half the rig's turn-round width (the most its
   boxes span across any heading, the distance between their two corners
   furthest apart: no rig turns round in less,
   however often it shunts), the passage is measured as above at that width.
   Where the goal is in it facing out and it's a dead end (the rig backing on
   from the goal touches before it's past the narrow part), the route ends
   at a back-in pose instead: on the passage's middle line facing out, its
   tail the rig's length short of where it gets narrow. The curves and areas
   go to the back-in pose as to a line-up pose, gentlest lock first, and one
   leg backing takes the rig from it into the goal (one shot held to backing,
   one check). Where a bay short of the goal leaves room to turn, the narrow
   part the goal is in starts at the bay, so the rig drives down, swings in
   the bay and backs the last metres. Only for a rig that may back untowed, to a goal
   not asked to be come to forward; where the pose or its leg touches, the
   route is left as it was. Elsewhere, backing is priced as below.
3. **Curves along it, hybrid A\* only where they fail.** From where the way
   stands, the walk carried on (gear, trailer angle, a way out of a touch):
   the shot to the goal; else to the farthest corner ahead a clear shot
   reaches, which it then stands on. A curve is taken only where it pays no
   more for room than the route's legs it stands for (metres times the
   inflation, priced as the search prices a pose), a field cell's worth let
   off, so it never cuts past a post the route gives room. Where no curve
   gets past the next corner, a hybrid A\* in a bounded area: from where it
   stands to a pose `Tunables::areaSpans` (1) rig spans (turning radius plus
   length) past that corner that the rig can stand at, its trailer in line,
   heading along the route, at least that reach along its leg, so the rig
   has had room to turn onto it; or to the goals when the route ends first. The area is the box
   round them and the route between, grown by the same reach. Its guide is
   the distance table to its target and the field less the field's cost
   there (a differential heuristic: still a lower bound); its own budget is
   `Tunables::areaBudget` (4096) nodes, enough for a yard manoeuvre.
4. **Turning round.** A goal behind the vehicle, or round the back of what it
   stands beside, defeats an area: the field knows where a pose is but not
   which way it faces, so every pose of the way round looks worse than standing
   still. So where an area finds no way, or comes no nearer its goal in 512
   nodes, a **turning guide** is made
   (`PlanStats::guidePoses`): a coarse search *back* from the goals to where
   the way stands (1.5 m cells, 15 degree headings), over the same solids and
   ground, for the vehicle alone at its turning circle, led by the 2D field
   from where the way stands. It gives the cost to
   the goals from a pose and its heading, and one hybrid A\* over the plan's
   bounds, its trailer carried, is led by it straight to the goals.
5. **Where there's no guide.** Where the guide doesn't reach the vehicle, or
   the search it leads finds no way in four areas' budgets, an area grows
   to twice its reach, its budget scaled with its size, and is searched
   again. Once that area holds every goal, it is searched to the goals instead
   of a pose along the route: that pose, such as a narrow gap's line-up, may
   be what is hard to get to, with open ground beside it. A search to the
   goals isn't grown bit by bit, as each would grow the last one's nodes
   again: when its first area isn't enough it opens to the plan's bounds,
   once, with what is left of the plan's budget. Once a stretch's area would be the plan's bounds, the whole trip is searched from
   the start (`PlanStats::wholeTrip`), within the plan's budget only.

The pieces meet on exact poses; a change of gear at a join is priced as a
cusp, and a rejoin heads along the route, so a join adds neither. A goal test
(a region, no goal poses) has no route: it's that whole-trip search. A towing
rig goes through the same tiers forward only, its trailer's angle carried
exactly, and backs in at the end where it must (below). Every search of a plan
grows into one scratch, reads one field and counts its nodes against the plan's budget (`PlanStats::areas` counts the
areas).

### Backing a trailer in

Backing, a trailer runs away from any angle it's at; pulled forward, it
follows. So a way in is a way driven *forward* out of the goal, taken in
reverse, which keeps every way in one the rig can drive:

1. **Ways in.** Straight ones from half a rig's length to three ahead of the
   goal, as far as the straight is clear. Where none can be used, ways round a
   corner: a search forward out of the goal over the ground, its trailer
   carried, keeping some lock and some fold spare, each ending where the rig is
   in line again with a straight run up to it as long as itself.
2. **Lining up.** The start of each is a goal of the ordinary forward plan,
   its trailer's angle allowed to be off by as much as backing in from there
   is found to put right.
3. **Backing in.** From where the rig comes to stand, the steering answers
   what it's off by, the side, the heading and the trailer's angle, by a
   time-varying linear quadratic regulator within the lock and the wheel's
   rate. The way it lays is checked by THE walk like any other and must end on
   the goal within its tolerances.

A goal with a clear straight run in is searched for driving forward first; one
without is backed into at once when that can be done. A rig already standing
ahead of the goal backs straight in. The search out of a goal has its own small
cap of poses, apart from the plan's budget. Lining up is tried with
`Tunables::areaBudget` for each kind of way in, then with an eighth of the
plan's budget cap for them all. A rig pulls forward once, to a line-up, and
backs once: it doesn't shunt to and fro.

**Backing to set off.** A rig hemmed in ahead backs to where it can drive off
from. Its turning guide knows which poses behind it have a way on, so the
places it can back to are searched cheapest first, the metres backed at
`reversePenalty` and the way on together, and it goes no further back than
that takes. The backing is steered as a way in is. It's tried once a way ahead
hasn't been found within an eighth of the plan's budget cap, turning gently and
at full lock; only when neither works is the rest of the budget spent looking
for a way ahead.

Driving ahead, a towing rig is searched for turning only as tight as its
trailer's limit lets it hold (`heldRadius()`), then at full lock where that
finds nothing, or where its turning guide goes over 1.3 times as far round as
the one at full lock.

### What to expect of the search

- A way's cost is metres, made dearer by turning, backing, changing direction,
  passing close to solids and the ground's cost. So a gentle turn is preferred
  to full lock where there's room. The `Tunables` below weigh these.
- The same request over the same costmap gives the same path to the bit, on any
  thread, under any load.
- A goal test request (a region, "anywhere off that lane") has no goal to steer
  the search by, so keep those plans short.

### What a plan comes to

**No "no way" from a budget.** The search is budgeted in nodes from
`PlanRequest::nodeBudget`, doubled each round up to `budgetCap`; a plan out of
budget there is `Partial`, never `Blocked`, and the agent stands (`Planning`)
till the finished plan is in: the clear way so far is never driven. A request
named by `PlanRequest::resumeKey` is kept when it ends at its cap, and the
same request asked again with that key plans with its cap doubled, up to
`PlanRequest::mostDoublings` (6) times; `PlanResult::doublings` says how often
it has, and `PlanResult::mayGrow` whether asking again grows it further. The
key vouches for the costmap, overlay and costs, so whoever sets it gives a new
one when they change; the rest of the request is compared, and one that
differs starts at the first cap. Kept plans live in the scene's planning
state, the latest two of each `PlanRequest::requester`, for
`PlanningState::Settings::keptSteps` steps (3600) after the request's `step`.

**Blocked carries its proof.** A plan is `Blocked` only when:

- something stands on every goal, or the cost layer bars the ground under it;
- the obstacle heuristic finds no 2D way from the goals to the start, the
  relaxation that proves at once no motion of the vehicle can get there; its
  blockers are the shapes the 2D search was sealed by;
- the whole-trip search, the fallback once a bounded area would be the plan's
  bounds, tried every reachable state within them and any keep-in zone, a
  long trip at the fine cells too; its blockers are what the nodes nearest a
  goal touch.

`PlanResult::why` tells them apart, `blockers` names what hems it in, `cost`
is the way's search cost and `seconds` its profiled time.

### After the search

The way is smoothed so its curvature never jumps, then timed: it slows for
curves, stops at each change of direction and keeps within what the vehicle can
speed up and brake at. `PlanResult::seconds` and `path.duration()` give that
time; `nav::vehicle::timeOf(request, from, hitch, segments)` gives the same
seconds for a way you laid, and `costOf()` its search cost.

The follower drives the path exactly and stands on each stop. A stop named
nearer than its brakes can reach (another agent found late on its way) is never
driven past: it stands there at once and counts as a hard stop
(`navigation().counters(entity).hardStops`).

### Keeping room off solids

A driver doesn't pass a gatepost at two centimetres when the gate is twelve
metres wide. So every pose's cost includes Nav2's **inflation**: for each disc
of the vehicle's cover, its clearance c, the stored distance less the disc's
radius, costs `exp(-costScaling x c)` inside `Tunables::room` (1 m) and 0 past
it (normalised, 1 at contact; a look-up table, as Nav2's
`COST_LUT_PRECISION`); the pose costs the most of its discs', times
`costPenalty` (2). Nav2 inflates round a robot's inscribed radius baked into
its own map; taking the clearance per disc is the same idea on a map shared
by every vehicle. So:

- a way through a gate twelve metres wide gives its posts their room;
- a way through a gate only just wider than the vehicle is still taken, down
  its middle, priced;
- on open ground nothing changes.

It's a cost, never a barrier: nothing that fits is barred, and the check is
the same. Turn it off where a vehicle must work tight against solids, with
room 0: nothing is priced.

```cpp
// Per request: a game's own plan for tight work along a wall.
nav::vehicle::PlanRequest q = ...;
q.tunables.room = 0.0f;

// Per agent: every plan the fleet makes for it.
navAgent.room = 0.0f;              // NavAgentComponent, live
navAgent.room = std::nullopt;      // back to the default
```

### Tunables

`nav::vehicle::Tunables` (`vehicleModel.h`), per request:

| Field | Default | Meaning |
| --- | --- | --- |
| `cell` | 0.5 m | the search's position bins |
| `headingBin` | 5 degrees | its heading bins |
| `hitchBin` | 0.35 rad | its bins of a trailer's angle |
| `heuristicCell` | 0.5 m | the obstacle heuristic's cells |
| `areaBudget` | 4096 | the nodes a stretch's first bounded search may grow; scaled with its area as it grows |
| `areaSpans` | 1 | a bounded search's reach past a corner, in rig spans |
| `epsilon` | 2 | the guide's weight |
| `goalShotEvery`, `shotEveryLeast` | 6 m, 4 | the shots' schedule |
| `shotReach` | 15 m | the least a node's shot may reach |
| `shotBound` | 2 | how many times the shortest way between its ends a shot may be long |
| `longTrip` | 150 m | past this, searched downsampled first |
| `room` | 1 m | the inflation radius; 0 for none |
| `costScaling` | 3 /m | how fast inflation falls with clearance |
| `costPenalty` | 2 | inflation's weight in the cost |
| `nonStraight` | 1 | how much dearer a metre at full lock is: a metre costs 1 + this x (lock share)^`turnPower` |
| `turnPower` | 3 | the power of the lock share the turn is priced at: 3 for travel, 1 for a tight turn |
| `turnSpeed` | 2 m/s | the speed penalties are derived at and transitions laid for |
| `sampleStep` | 0.05 m | between a path's points |

## Ground costs

A game says what ground costs with `setCostLayer(name, layer)`: a
`nav::CostLayer` gives a factor on a step's cost for a pose (`factor()`: 1
ordinary ground, a gravel path 0.85, infinity for never) and where nothing may
stop (`noWait`: gateways). A layer may also have cells of its own, a costmap
layer as Nav2 keeps one: `costCells()` says where its lattice lies, and
`fillCells()` fills a block of it, each cell the factor the vehicle's
reference point pays there, infinity where no part of its footprint may ever
be (a car's wheels off a lawn). The planner prices a pose at `factor()` times
its reference point's cell, and bars it where any part of its footprint
(its boxes, and the trailer's box swung on its hitch) is over a barred cell:
Nav2's footprint cost. Between two poses a step is checked over all it sweeps,
as against solids: the boxes swollen by what they sweep and halved down
where that's over a barred cell, so no step cuts a barred corner its two
ends miss. A
footprint that starts over barred cells gets off them by the escape rule
(`CostCells::escape`), judged at its ground samples (`groundSamples()`:
three along each box by three across, the reference point, and the
trailer's box): within its reach no more of them may be barred than at the
start; a request's `overhangs` names boxes that may reach over
barred cells, each metre costing `CostCells::overhang` (a raised mast over a
low hedge). Layers multiply (`nav::CombinedCost`).

`nav::WindowCost` keeps a search inside a rectangle laid in a frame of its own
(a keep-in zone, Nav2's keepout filter turned round): inside it answers as
the layer it wraps, outside it bars the ground, so a search that finds no way
in it has proven there's none in the rectangle. It is how a caller keeps a
manoeuvre in its area (a turn in a loading yard, a lane trip's way round a
parked car).

## Traffic

Agents meeting is the textbook multi-vehicle method AGV and mining fleets
use: **prioritised planning with a space-time reservation table**
(`nav::Traffic`), plus **zones** for narrow places. There is no negotiation
per meeting:

1. **Fixed priorities.** Agents are ranked by priority, then by id: one total
   order. A game writes each agent's `NavAgentComponent::priority` from a
   named table of tasks (a crane above the lorry it loads, above other work,
   above travelling); the rank of a pair never flips while their tasks stand.
2. **Reservations.** Each frame, in rank order, each moving agent reserves
   the ground its body sweeps along its path, every `claimEvery` metres
   (`claimEveryNear` where the stretch it is about to drive bends) for
   `claimSeconds`, each sample in the time window its speed profile has it
   there; its body includes all its boxes and its **stopping stretch**
   (`AgentMotion::stoppingDistance()`). A lower agent checks its own samples
   against every higher reservation in space and time: where they first meet,
   it stands at the last point of its path where its body is clear of the
   higher reservations and with no part of its body in a `noWait` place, and
   goes on once they have passed. Head-on, each stands for the other; one in
   front leading on away is followed at a distance, as a driver behind brakes.
3. **Wait spots.** With nowhere clear on its path, or standing in the way of
   a higher agent that stands for its body, the lower agent is `inTheWay`: it
   brakes to a stand, then is planned to the nearest pose clear of every
   higher agent's body and all the way it has yet to go
   (`Traffic::reservedAbove()`), with no part of its body in a `noWait`
   place, then planned on from there (a game's path is handed back with
   `NeedsPlan`). The way there is checked like any other leg
   (`Traffic::crossing()`): where it would meet one, it is planned again with
   that agent's way a solid, up to `avoidTries` (2) times.
4. **Zones.** Narrow places, where one agent can't pass another as wide as
   itself (a gateway, a lane between buildings), are found along each path
   from the costmap, never placed by hand. Each is a mutex, granted whole and
   by the same ranks as reservations; one ranked lower that holds it but could
   still stop gives it up. Never hold-and-wait: a stretch it isn't in yet is
   given up while it stands short of it. One in a narrow place that a higher
   agent waits for goes first, then is in that one's way and goes to a wait
   spot (two lorries meeting head-on in a narrow lane: never both standing for
   good).
5. **Static obstacles.** An agent with nothing to do, one stood `parkedAfter`
   not for traffic, a stuck one, and one whose game is planning its next path
   while it stands are `navigation().solid(entity)`: in the overlay of every
   other agent's plans, never waited on. A path into one is planned round it at
   once (`Why::Solid`; a game's path handed back with `NeedsPlan`).
6. **Easing off.** Where a lower agent's stop is short of a crossing the
   higher one will have cleared in time, it eases off to arrive just as the
   crossing clears (`TrafficSchedule::easeTo`) instead of braking to a stand.
7. **Deadlocks.** Who stands waiting for whom is a wait-for graph
   (`Traffic::waitsOn()`). A **cycle** held `deadlockAfter` (1 s): the lowest
   ranked member that can yields to a wait spot clear of all the others claim;
   nobody able to: the lowest is stuck, a static obstacle. A **chain** ending in
   one standing with no path to drive: it yields if lower, else it's stuck for
   now. Each deadlock is logged with who, where and how it broke
   (`Fleet::deadlockStats()`).
8. **Getting out of the way.** A lower agent already in a higher one's way
   and on its way out of it is never held there by that one's reservation; the
   higher one stands short of its way out.

**Path and speed apart.** Traffic is path-velocity decomposition (Kant and
Zucker): each agent's path is planned round the statics, and traffic never
bends it; it only sets how far along it the agent may go and how fast. A
meeting waiting can't settle is settled by planning a new path, never by
traffic steering, so each frame's work is checking samples along fixed paths.

Whatever its rank, nobody drives on into another's body (`Why::Body`),
except out of one it stands touching, within `AgentKind::escapeReach()` (3 m
for a vehicle), never further into it. A standing body is passed as close as its exact boxes allow.

`navigation().schedule(entity)` says what an agent does this frame and why
(`Why`: None, Reserved, Zone, Body, Solid), where it stands (`stopAt`), for
whom (`by`), whether it's `inTheWay` and what it eases off to (`easeTo`).
`navigation().cooperate(a, b, true)` exempts a pair that keep their own
spacing (an escort beside the van it guards): a `NavPairedWith` relationship
on `a`, ended with `false` or when either goes.

## Replanning

- **The costmap changed under a way.** Each snapshot carries the areas it
  changed. Each update the fleet asks the new snapshot whether anything
  changed under each moving agent's remaining way since the costmap it was
  planned over (`CostmapSnapshot::changedSince(revision, area)`); only where
  it did is that stretch checked again. A touch the old costmap didn't have
  brakes the agent to a stand and replans it (or hands a game's path back with
  `NeedsPlan`), once.
- **A standing obstacle appears ahead.** The look-ahead and traffic put it in
  the overlay and the way is planned round it.
- **The goal or mode changed**: a new request.
- **Partial**: grown, as above, up to the fleet's `mostDoublings` (0: not at
  all), then the agent stands and its game hears `GaveUp`.

A replan is the whole remaining trip, from where the vehicle will be, to the
goal: Nav2's practice. The kept obstacle heuristic makes a replan to the same
goal over an unchanged costmap cheap.

## A game's own paths and checks

- `setPath(entity, path)` drives a path the game laid itself (a patrol
  route), claimed and given way to like any other. It follows the path from
  its start: hand over a path that starts where the agent is.
- `planNow(entity, ask)` plans synchronously on the calling thread: only for
  a check that truly needs its answer this frame. Everything else goes through
  `scheduler()`, the scene's one [planning scheduler](scheduler.md).
- `planAhead(entity, ask)` plans an agent's next way from where its current
  path ends; `ahead(entity)` hands it over once it's finished.
- `standsClear(entity, pose, ask)` and `standHit(entity, pose, ask)` are THE
  stand-here check of an agent over the scene's world as it stands now, with
  every other agent that won't move (`StandAsk::others`, on by default), and
  with `StandAsk::moving` those on the move too, where they are and over the
  next seconds of their ways: ask it before a body changes shape where it
  stands, such as raising a mast.
  `StandAsk` names its trailer's angle (none: the trailer isn't checked), its
  mode, solids to leave out (what it stands against) and, when it would stand
  as something else, the spec it would have.
  ```cpp
  nav::StandAsk ask;
  ask.hitch = 0.0f; // its trailer straight behind
  if (navigation().standsClear(van, spot, ask))
    park(van, spot);
  ```
- `standCheck(entity, ask)` is the same check for a worker thread, the world
  frozen into the function it returns.
- `touchesAlong(entity, from, hitch, segments, endAgainst, mode, spec)` is
  THE check of a way a game laid itself for a vehicle agent, over the scene's
  costmap and overlay.
- `world()` is what the agents plan in: `nav::World{cost, map, overlay,
  state}`, the costmap, what ground costs and the planning state, with no
  agent in it. `worldFor(entity, ask)` is the world that agent's own plans
  see: `world()` with every other agent that stands in its way in the
  overlay, unless `WorldAsk::others` is off, and with the agents and colliders
  `WorldAsk::ignore` names left out (a crate about to be picked up). Both are
  frozen, safe to plan in on any thread: a game that plans its own ways takes
  its request's `map` and `overlay` from here, so its plans, the stand checks
  and the look-ahead all read one world.
  ```cpp
  nav::vehicle::PlanRequest request = myRequest(van);
  const nav::World world = navigation().worldFor(van, {.ignore = {crateId}});
  request.map = world.map;
  request.overlay = world.overlay;
  ```
- A game's bespoke manoeuvres (a turn in a loading yard, a way round a
  parked car) are planned with `planNow()` too, with their own `CostLayer`
  (stay in the area with a `WindowCost`): a shot where one's clear, else the
  search, to exhaustion within the zone, so a manoeuvre with no way is proven
  to have none there. Plan and drive the same request and both get the same
  way.
- A rig's state along a way is THE motion model's: the reference point's pose
  along each segment (`advance()`), and a trailer's angle on its hitch
  followed over each segment's own grid of equal steps at most `hitchGrid()`
  apart, a tenth of its drawbar and never more than 25 cm, where RK4 errs by
  less than a float's rounding (`nav::vehicle::TrailerAlong`, over
  `hitchStep()`). A game
  reads a path's trailer from its points' `hitch`, as the follower does,
  never integrating it again.
- Handed over on the move, a path that goes on in the gear the agent moves in
  is driven on at its speed (profile it from that speed, `startSpeed`); one
  setting off the other way starts from a stand.

## A player at the wheel

A game lets the player drive an agent through the same system, so the
player's vehicle moves by exactly the physics the AI's paths are driven by:

```cpp
navigation().takeWheel(van);            // its goal or path dropped
sfs::nav::Controls c;
c.throttle = 1.0f;                      // 0..1
c.brake = 0.0f;                         // 0..1
c.steer = 0.5f;                         // -1..1 of full lock, + left
c.gear = 1;                             // 1 forward, -1 backing up
navigation().setControls(van, c);       // each frame
navigation().handBack(van);             // stands where it is
```

Each update the system moves it by the last controls given, by its kind's own
motion (`AgentMotion::takeWheel()`; the vehicle's is `nav::vehicle::HandDrive`,
built from its own `VehicleModel`): the wheel turns at `steerRate`, never past
full lock; the throttle asks for its share of the gear's top speed, never more
than `VehicleModel::speedAt()` allows, reached at the derived `accel`; the
brake adds the derived `brake`; asked for the other gear while moving, it
brakes to a stand and stands `shuttleSeconds`; a trailer swings by
`hitchStep()`, within its limits. While it's driven by hand it's solid to
every other agent.

## Debug view

`settings()` offers **Draw paths** (green forward, orange backing, the goal in
blue), **Draw claims** (each agent's next seconds; yellow while it stands for a
higher reservation or a zone), **Draw blocked ways** (red: the agent and what
blocks it) and **Draw costmap** (round each agent, a tick per cell near a
shape, taller and redder the nearer, the shapes near it, and the overlay its
last plan was made round). They draw with `debugDraw()` and, like every debug
feature, only while `debugFeatures::enabled()`.

### The route dump

To look at a plan again away from the game, set `SFS_ROUTE_DUMP` to a folder
(read once through `debugFeatures::environment()`): every plan `planNow()`
makes is written there as `route-<n>.json`, the first `SFS_ROUTE_DUMP_MOST`
of a run (500 by default). A dump holds the whole request (the vehicle, its
tunables, the start, the goals and the rest), the world it saw (the
costmap's and overlay's shapes; a cost layer's factors and cells over the
area the plan read) and what it found: its state, reason, seconds, cost and
nodes, and for a way, its segments, start pose and start hitch angle.
`nav::vehicle::routeRequest(json)` makes the request again, its costmap built
from the dumped shapes (`Costmap::build()`, on level ground with the default
layout), to plan it again in a test or a tool. Older dumps that hold 2D
outlines (`"solids"`) still load: a box outline becomes a yawed box from its
bottom to its top, a circle an upright capsule.

```sh
SFS_ROUTE_DUMP=/tmp/routes ./myGame
```

## Speed and memory

A plan reuses its thread's working memory, so it allocates almost nothing after
the first few. A `RigCheck` does the same, so a look-ahead calling
`touchesAlong()` every frame allocates nothing.

Every plan's `PlanStats` says where its time went (diagnostics only, never a
limit): nodes grown, shots, whether the start's shot did it all (`plain`),
the bounded areas searched (`areas`) and whether it fell back to the whole
trip (`wholeTrip`), the heuristic's cells settled, the broad and exact checks
(`nav::checkStats()`, per thread), the cost layer's prices, and milliseconds
for the set-up, the heuristic, growing, the shots, the route, the smoother,
the final check and the profile, with getting the distance table apart
(`tableMs`). Each `planNow()` is a profiling scope (`nav/plan (workers)`),
the route and each search one inside it (`nav/plan route`, `nav/plan
search`), with counters `nav/plan nodes`,
`nav/plan exact checks`, `nav/plan broad checks` and `nav/plan cost reads`.

## The scene's planning state

Nothing the navigation keeps between plans is process-wide: it's the scene's
`nav::PlanningState`, made and owned by its `NavigationSystem`
(`navigation().planningState()`), handed to every plan in its `World` and
`PlanRequest::state`. It holds the agent kinds by name and each kind's own
part, made the first time it's asked for: the vehicle kind's searches by
name, the searches left at their budget caps per requester, the steering's
turn tables and the distance tables. Two scenes, or two tests, share nothing.
What's kept for later plans is let go by the step count. A game's own plans
hand the state to their requests, with their `requester` and `step`:

```cpp
nav::vehicle::PlanRequest q = ...;
q.state = navigation().planningState();
q.requester = van.getId();
q.step = time().step();
```

A request with none plans alone: the built-in search, nothing kept.

## What each agent keeps

Everything the navigation knows about one agent is on its entity, so it goes
when the entity does. Read it through the facility (`navigation().state()`,
`schedule()`, `counters()`), never off the engine's hidden components.

## Adding a kind or a search

Agent kinds come from a registry in the scene's planning state:
`navigation().planningState()->kinds().add("walker", kind)` with an
`nav::AgentKind` (how it plans, follows and takes up room) adds one without
touching the system. Each kind's path search is swappable the same way: the
vehicle kind's are `nav::vehicle::searches(state)`, a `NamedRegistry` of
factories a request's `search` names, with `"hybridAStar"` built in; a search
meets `nav::SearchBase`'s contract (node budgets, continuing where it
stopped, and never claiming "no way" it can't prove: a sampling search
answers Unknown, never Exhausted). It searches from its `SearchContext`'s
`from` to its `goals` within its `area`, never the request's own start and
goals, as the planner runs it over a bounded area of the tiers or the whole
trip.

| Folder | What |
| --- | --- |
| `engine/runtime/collision/` | `colliderShapes.h`: the one enumeration of an entity's colliders |
| `engine/runtime/navigation/` | shared by every kind: `Shape`, the costmap, the leaf geometry (`footprintCheck.h`), `CostLayer`, `LaneGraph`, the search contract, `Traffic`, `Fleet`, `AgentKind` |
| `engine/runtime/navigation/vehicle/` | the vehicle kind: model, `RigCheck`, steering, the planner, smoother, speed profile, follower, lane trips |
| `engine/runtime/systems/navigationSystem.h` | the System |

The shared folder never includes the vehicle one.

## References

- D. Dolgov, S. Thrun, M. Montemerlo, J. Diebel, *Path Planning for
  Autonomous Vehicles in Unknown Semi-structured Environments*, IJRR 2010
  (hybrid A\*, continuous state, analytic expansion, the smoother).
- S. Macenski, M. Booker, J. Wallace, T. Fischer, *Open-Source, Cost-Aware
  Kinematically Feasible Planning for Mobile and Surface Robotics*, 2024
  (Nav2's Smac planners), and Nav2's costmap_2d inflation layer.
- J. Ziegler, C. Stiller, *Fast Collision Checking for Intelligent Vehicle
  Motion Planning*, IV 2010 (the disc cover).
- B. Schwarzer, M. Saha, J.-C. Latombe, *Adaptive Dynamic Collision
  Checking*, IEEE T-RO 2005 (conservative stepping).
- S. Gottschalk, M. Lin, D. Manocha, *OBBTree*, SIGGRAPH 1996 (the
  separating-axis test).
- P. Felzenszwalb, D. Huttenlocher, *Distance Transforms of Sampled
  Functions*, 2012.
- D. Silver, *Cooperative Pathfinding*, AIIDE 2005 (Reverse Resumable A\*,
  and space-time reservations).
- J. A. Reeds, L. A. Shepp, *Optimal paths for a car that goes both forwards
  and backwards*, Pacific J. Math. 1990; L. E. Dubins, 1957.
- T. Fraichard, A. Scheuer, *From Reeds and Shepp's to continuous-curvature
  paths*, IEEE T-RO 2004; H. Banzhaf et al., *Hybrid curvature steer*, 2017.
- S. M. LaValle, *Planning Algorithms*, 2006, 13.1.2 (trailer kinematics).
- M. Erdmann, T. Lozano-Perez, *On Multiple Moving Objects*, Algorithmica
  1987 (prioritised planning).
- K. Kant, S. W. Zucker, *Toward Efficient Trajectory Planning: The
  Path-Velocity Decomposition*, IJRR 1986.
