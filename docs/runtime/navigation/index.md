# Navigation (AI agents)

`NavigationSystem` plans and drives AI agents round a 3D scene: a car going
to a garage, a van fetching a trailer, several vehicles meeting in a car park.
You tell an agent where to go; it finds the way round the scene's colliders on
the [planning scheduler](scheduler.md) (one worker pool, deadline first), drives it, and keeps out of the others' way by priority when they meet. Only
vehicles are built so far; the code leaves room for walkers later.

> **Library candidate.** The vehicle stack (`navigation/vehicle/`, towed rigs, fleet, traffic, lanes) is more than a
> general engine ships in its core: it is to become an opt-in library once SFS has them. Until then, keep it general
> and self-contained (nothing game-specific, no new ties from core code into it) so it can move out cleanly.

It's the standard layered stack games and driving stacks use (a global route,
then a local motion planner where the route can't simply be driven: ROS Nav2's
planner and controller, a road vehicle's route and local planners), so nothing
in it is specific to one game. It doesn't prove the quickest way: it finds a
good drivable one fast.

1. a **route**: an A\* over the **coarse graph** of the open ground (gateways,
   aisles) at the vehicle's width, its polyline pulled straight
   (`CoarseGraph::route()`), in milliseconds. A game's own edges, its dirt
   paths, are cheaper to route along (`navigation().setCoarseEdges()`, put on
   the graph on the scheduler by `CoarseGraph::withEdges()`). A request may
   hand its own route instead (`PlanRequest::corridor`). Along roads, a game's
   own **lane graph** does ([lane graphs](lanes.md): a graph search over the
   lanes, the layered planner only for the short windows getting on, round
   corners and off);
2. **drivable curves along it**: from the start, through a pose at each of
   the route's corners (facing halfway between the ways in and out), to the
   goal, each stretch the cheapest clear continuous-curvature word (Fraichard &
   Scheuer 2004; Banzhaf et al. 2017) of the three quickest, priced with its
   ground and the room it keeps. Words are forward ones (the
   Dubins family, curvature-continuous) as a driver drives the open road; near
   the trip's start and end, within four turning radii, words with cusps (the
   Reeds-Shepp families) are laid too, where turning round needs one, and a
   word that backs is taken only when it's quicker than the cheapest forward
   one by more than `Tunables::forwardSlack` (10%), so a rig never backs to
   save a moment. Each stretch is checked once by THE check (`Motions::walk()`:
   the boxes and the gap swept between poses `Tunables::checkStep` apart,
   halved down to 2 cm wherever the sweep isn't plainly clear, the boxes stood
   at the ground's tilt), its trailer walked with its exact angle on the hitch
   and kept within its limits, and priced in **seconds** (backing up and
   stopping to change gear cost extra, the ground's costs and the room it
   keeps, below). Most trips are laid by curves alone
   (`PlanStats::plain`);
3. a **window search** only where the curves fail, and at an end that needs a
   manoeuvre (a gateway, a bay to back into, a hitch, an obstacle): hybrid A\*
   (Dolgov et al. 2010) over the rig's continuous-curvature motions, in a small
   window round the failing stretch (the box of its ends and the route between,
   with the rig's turning room, two turning radii and its length, and
   `PlanRequest::margin` round it), from where the curves got to, to the first
   pose on the route the turning room past the failing one, or to the goals;
   where the route's next pose is further on than twice that, to a pose on the
   route itself the turning room past the failure, facing along it, so a
   window never spans a long stretch the curves can lay. It
   is weighted A\* (Pohl 1970) with one authored weight,
   `Tunables::epsilon` (2), and takes the first way it finds. Its guide is the
   most of two: the **obstacle heuristic** (Nav2 Smac's; Dolgov's
   holonomic-with-obstacles heuristic), a Dijkstra wavefront from the window's
   goals over the obstacle grid inflated by the rig's inscribed half width,
   made once per window and goals and read without a lock, with the time lost
   getting up to speed over the metres of its way round the solids; and the
   rig's **free-space table** (the heuristic look-up table of lattice
   planners, Ljungqvist et al. 2019): the time of the quickest way to a goal
   with nothing in the way by the pose and, towing, the trailer's angle
   relative to the goal, made once per rig and goal kind by a Dijkstra back
   from the goal over short straights and arcs held at each steering level's
   lock, half of it kept as the other half is its mirror, and shared by every
   scene's plans of rigs alike. The table reaches as far as a window's
   turning room round its goal (and at least four turning radii); beyond it
   the table says nothing and the obstacle heuristic guides the search alone,
   so nowhere in a window is the guide blind to what's solid. A plan with a planning state reads the tables
   from `PlanningState::Settings::tableCache` (the navigation system's is the
   game's `.sfs/cache/navigation` folder), a file a table, checked against
   everything it's made from and its checksum; one missing there is made once
   and written there, whole or not at all, for every run after. Getting the
   tables is off the plan's clock (`PlanStats::tableMs`, not in `ms`).
   Analytic shots to the goal are tried on Nav2 Smac's schedule (Dolgov et
   al.: more often as it nears): once every `Tunables::goalShotEvery` metres
   of the closest any pose has come to it, never more often than every
   `Tunables::shotEveryLeast` (4) poses grown, a goal hemmed in by way of its
   lined-up pose and the straight in (checked once a search); of the quickest
   few words that come in clear, the cheapest priced. Towing, a shot is walked
   unchecked first, as most come in with the trailer at an angle the goal
   doesn't take. A shot is taken only within the search's
   bound, at most the pose's weighted heuristic (before the heuristic is
   built, epsilon times the quickest word with nothing in the way), so the
   way stays within `Tunables::epsilon` of the best; a clear shot above it
   is kept, and taken once nothing left to grow can beat it, the search runs
   out, or the plan's cap is reached. A window that finds no way grows once
   (`Tunables::windowGrowth`, 2x), then the route's stretch is barred
   (`CoarseGraph::Bar` discs along it) and the route planned again round it, up
   to `Tunables::mostReroutes` (3) times. A plan is Blocked when a goal stands
   where nothing may stop, or no window, grown once, finds a way on any route
   tried; a window out of budget doubles it up to `PlanRequest::budgetCap` and
   then ends the plan Partial with the clear way so far (asked again with a
   `resumeKey`, it plans with twice the cap). The final check is THE check
   again, along the way laid: a touch there is a bug, logged, never searched
   again;
3. a **smoother** shortens it with the same turns, so the wheel never snaps:
   Dolgov et al.'s shortcutting, from each pose the farthest pose on (each of
   the next 16, and the halvings of the way beyond) one continuous-curvature
   word at any steering level reaches clear and no slower, so a first-found
   way loses its wiggles and a needless turn at full lock; towing, a shortcut
   that leaves the trailer at another angle is taken only where the rest of
   the way is still clear from it. Then a **gradient pass** (Dolgov et al.'s
   smoother, in the curvature a driver steers by): each stretch in one gear is
   laid as the curvature at knots a metre apart, linear between them, and its
   inner knots are moved down the gradient of three terms, the smoothness of
   the steering, its gentleness and, keeping room, the room's price along
   it (the obstacle term), each step brought back onto the stretch's end by
   Gauss-Newton. The bent way is taken only when THE check finds it clear,
   it comes to the goal as asked, its steering is within the rig's and it's
   no dearer than the way it bends, so a first way trades needless full lock
   and tight passes for one as quick;
4. a **speed profile** slows for tight curves and stops at gear changes;
5. a **follower** drives the path exactly, the agent's pose its path's at the
   distance it has come. It brakes at the same derived rate its speed profile
   was priced with, so it stands exactly on each stop. A stop named nearer
   than its brakes can reach (another agent's body found late on its way) is
   never driven past: it stands there at once and counts as a hard stop
   (`navigation().counters(entity).hardStops`, the fastest in `hardestStop`). Nothing
   priced that stop, so the count shows where traffic warned it too late.

### Keeping room off solids

A driver doesn't pass a gatepost at two centimetres when the gate is twelve
metres wide. Time alone would have it do just that: the cheapest way through
an opening hugs the post on the inside of the turn, however wide the opening.
So every way is also priced by the **room** it keeps, the textbook hybrid A\*
obstacle term (Dolgov et al.'s Voronoi field; Nav2 Smac's inflation cost). It
is on by default.

- `Tunables::room` (1 m): how far a driver keeps off solids where there's room.
- `Tunables::roomCost` (2): the extra fraction of its time a second driven with
  no room at all costs (three times as dear), falling smoothly to nothing at
  `room`.

The term is Dolgov et al.'s Voronoi field. For a point with the nearest solid
`d_O` away and the nearest edge of the solids' Voronoi diagram (the line
midway between that solid and the next one across) `d_V` away, it is

```
rho_V = (alpha / (alpha + d_O)) * (d_V / (d_O + d_V)) * ((d_O - room)^2 / room^2)
```

inside the room, 0 past it, and the pose's factor is `1 + roomCost * rho_V`.
Dolgov's first factor, `alpha / (alpha + d_O)`, is taken with `alpha`
infinite (left out): the square already falls to 0 over the room, and with
`alpha` the room a way past a lone post kept only half the room asked for.
A rig isn't a point: the field is read at discs down the middle line of each
of its boxes (and its trailer's), each as wide as its box, so close together
that its sides sag no more than a tenth of the room between them (4 for a
car's body, 1 for a mounted attachment as wide as it's long, 5 for a trailer),
`d_O` taken from the disc's edge, and at each outer corner of the boxes (one
inside another box is left out), as a point with the `d_V` of the disc at its
end; the pose pays the most any of them does. Down the middle of a gap, the
discs' middles are on the Voronoi edge, so `d_V` is 0 there however narrow
the gap, and the corners of a rig down the middle pay nothing either.

Each Space answers `Space::clearance(band, point)` with both distances
(`nav::Clearance`), among the solids in the boxes' own height band only
(`Space::prepareClearance(boxes)`: from the lowest box's bottom to the highest
one's top over the ground, the band every fit of them meets), so a roof the rig
drives under or a kerb it drives over isn't a wall. So:

- a way through a gate twelve metres wide gives its posts the room (with
  room 0 it passes one at under half that);
- a way through a gate only just wider than the rig is still taken, down its
  middle, and costs nothing for room it hasn't got;
- on open ground (nothing within `room`) nothing changes: the same way, the
  same poses grown, the same time.

It's priced in time, so swinging a corner past a post for a moment costs
little: what shows is the room kept on the whole. An agent giving way through
a gateway in a lane passes its posts with more room than with none kept, but
how close it comes turns on where the two meet.

It's a cost, never a barrier: nothing that fits is barred, and the check
(the boxes plus `Tunables::gap`) is the same. The search's moves, its shots,
the smoother and `priceOf()` all lay their steps with the one step function
(`Motions::steps()`) and price them with the one pricing loop
(`Motions::priceSteps()`: the cost layer's factor times the room's), so they
agree. The room is read once a stretch, not at every step, as Nav2 Smac
prices a motion by its end pose: each stretch of `Tunables::roomStep` metres
(2 m; each of the search's motions is one, and a change of direction ends
one) is priced by the room where it ends, read for the rig swept back along
the stretch: its boxes' discs are laid at places back along the arc the
stretch turns through, from its end to where it started, close enough that
the sides sag no more than a tenth of the room between them, a disc inside
one already laid left out, so a post passed on the way is read as it's
passed, on the inside of a bend as much as on a straight. A trailer's are
swept the same way from its angle at each end. Each shape is worked out
once per plan for each length and bend (the bend taken to an eighth of the
tightest), so a stretch costs only its reads. That reads
the room about seven times less often than step by step, for the same ways
through gates and past posts. The final check and `touchesAlong()`
don't measure it (they price nothing), nor does a stand check: the discs
and the bands are made only once a plan prices a pose with room, once for
that plan. Where nothing is within the room of the circle round the rig, one
read at its middle answers for all of them, so open ground costs a single
read per pose. Near solids, each disc and corner is read only if it can
still matter: a clearance read anywhere, less how far away it was read, is a
least gap for every other disc and corner, so one that can't come within the
room, or can't be shorter of it than the most found so far, is left unread.
That bound holds for a true distance field, as the early-out at the middle
assumes too. A `Kind::Room` read measures the distance to the footprint
nearest its cell's middle, which may be up to a cell's diagonal further than
the nearest one, so the answer is the one reading them all would give to
the field's own precision, for about a third of the reads. A read is one
cell of a precomputed field and two or three exact distances (below),
nothing allocated.

The search's 2D heuristic knows the room too, as Nav2 Smac's cost-aware
obstacle heuristic does: each of its cells within the rig's inscribed half
width and the room of something solid is priced with the room's factor, read
from the same field, for the reference point there, the rig taken as the disc
round it that it surely covers. Without that, the search opens every
cheap-looking tight way near the walls before it proves the roomy one. It's
the standard trade: where that disc pays more than the rig's own discs would,
so with room kept the heuristic is no longer a strict lower bound (the search
is weighted already, `Tunables::epsilon`). With room 0 nothing about it
changes.

Turn it off where a vehicle must work tight against solids, with room 0. Then
the term isn't priced at all: no clearance asked, the heuristic as it was, and
every plan is exactly what it would be without it.

```cpp
// Per request: a game's own plan for tight work along a wall.
nav::vehicle::PlanRequest q = ...;
q.tunables.room = 0.0f;

// Per agent: every plan the fleet makes for it (its trips, wait spots, ways
// round). Nothing: its kind's default. Set it again whenever its task changes.
navAgent.room = 0.0f;              // NavAgentComponent, live
navAgent.room = std::nullopt;      // back to the default
```

`NavAgentComponent::room` goes into the agent's `nav::AgentSpec::room` at the
system's next update; `requestOf(spec, ask)` hands it to every plan made for
that agent.

## Turning it on

What's solid is a frozen copy of the physics' colliders that aren't dynamic,
the agents and what they tow left out: static ones and parked kinematic ones
alike. It's taken again when `physics().staticRevision()` moves or an agent
joins, leaves or changes shape, and kept as it was when it holds the same
bodies, as when only an agent's own part changed, so the fields and probes
kept over it stay warm. The coarse graph is built over it and built again only
when it holds other bodies, such as when a trailer is parked or picked up.
Plans go on with the graph there is until the new one is in. The profiler
counts each build and why (`navigation/coarse graphs asked: ...`,
[profiling](../profiling/index.md)).

List it after `PhysicsSystem3D` among the scene's systems (Scene Settings →
Systems → **Add System** → *Engine:* NavigationSystem, or
`"systems": ["PhysicsSystem3D", "NavigationSystem", ...]` in the scene file).
Like physics it only exists while the scene plays. Game code uses it through
its [facility](../facilities/index.md), `navigation()`, on every system,
service, game object and scene: orders for its agents, what they're doing, and
the world they plan in. Orders take effect at once and read back in the same
step (`navigation().path(agent)` is the path just set). Without the system the
facility's commands do nothing and its queries give empty answers, with one
warning a run (`navigation().available()` tells).

## An agent

Give the entity:

| Component | Why |
| --- | --- |
| `NavAgentComponent` | it's an agent: how it searches, what it collides with, its rank in traffic and how it prices a route |
| `VehicleComponent` (kind `"vehicle"`) | its model: an `AssetRef<sfs::VehicleSpec>` (a `.asset` shared by every vehicle of the model) |
| Colliders (box, sphere or capsule, on it or entities below it) | its shape: the planner checks the boxes bounding them, heights included (`nav::specOf()`) |
| `RigidBody3DComponent`, `kinematic` on | so physics sees it move (turn on `touchStatic` to hear what it touches) |

What an agent plans by comes from its kind (`nav::AgentKind::paramsOf()`, the
vehicle kind's reading its `VehicleComponent`), and its boxes from its
colliders, measured the same way for every kind (`nav::specOf()`): the
colliders of its entity and everything below it, what it tows rigidly among
them, and one box bounding a towed trailer's. A vehicle agent with no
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

### VehicleSpec: properties, never outcomes

`sfs::VehicleSpec` (a scriptable object) holds what a vehicle model IS:

| Field | Meaning |
| --- | --- |
| `wheelbase`, `maxSteerAngle`, `steerRate` | m; degrees the steered wheels turn at most; degrees a second they turn |
| `topSpeed`, `roadSpeed`, `reverseSpeed` | m/s: what its gearing gives, what it travels at between jobs, backing up |
| `power`, `mass`, `brakeForce` | kW at the wheels, kg empty, kN its brakes hold back |
| `shuttleSeconds` | driving: how long it stands at a change between forward and reverse (default 0.5 s; the wheel goes on turning as it moves off) |
| `reversePenalty` | driving: how much dearer a second backing up is priced than a second forward, so its ways go forward where they can (default 1.15, as Nav2 Smac's `reverse_penalty`; 1 prices backing at its time) |
| `cuspPenalty` | driving: seconds every change of direction is priced at on top of its time, so its ways change direction less (default 0, Nav2 Smac's `change_penalty`) |
| `axle` | the middle of its fixed (rear) axle in the model's frame: the point it turns about. It faces +X |
| `mayReverse` | whether it can back up at all |

How it moves is derived from those, per agent, and derived again whenever
what it depends on changes:

| Outcome | From |
| --- | --- |
| tightest turn | `wheelbase / tan(maxSteerAngle)` |
| speeding up | power over the whole rig's mass (`2 P / (m v)` averaged to road speed), no more than the grip on its own weight allows |
| braking | `brakeForce` over the whole rig's mass, no more than the grip allows (the follower brakes and pulls away at these derived rates too) |
| cornering | grip x g, g the scene's gravity (`physics().gravity()`, read whenever an agent's spec is set or its rig changes) |
| each of them | x `effort` |

The rig (`nav::vehicle::Rig`) comes from the game's
`navigation().setRigProvider(fn(entity) -> Rig)`, asked every update: the mass it moves
besides its own (what it tows and carries: a van towing a loaded trailer
speeds up and stops more slowly), the grip under it (friction coefficient:
tyres x surface), and its wheelbase and fixed axle as measured from its
model, each used only where the spec's (`wheelbase`, `axle`) is 0. The axle
(`Rig::axle`, metres ahead of the entity's origin along +X) is the agent's
reference point: the fleet's poses, paths, boxes and a trailer's
`hitchBehind` are all of it, the same point the game's planners plan, so a
game hands its paths over as they are. Its `effort` is always the
component's.
Without a provider: no load, grip 0.6 (firm, dry ground).

**One spec.** The game's own planners derive their spec with the same
`applySpec(spec, rig, gravity)` and the same provider function, so the plan
is priced with exactly the accel, brake, cornering and turning circle the
follower drives by. Values go in unrounded (a changed load re-derives the
spec). The derived numbers are one struct, `nav::VehicleParams` (its boxes,
turn, speeds, rates, gear prices, modes and what it tows, `nav::Towed`): the
agent's `nav::AgentSpec` carries them, the planner's `VehicleModel` is them
(`modelOf(spec)`), and the follower drives by them, so there is one set and
one set of defaults.

**One stopping distance.** `Follower::stoppingDistance(v, brake, dt)`
(`v dt + v^2 / 2b`, and `stopSpeed()` its inverse) is what the follower
stands by; a game's look-ahead or hand-over reach calls it with the agent's
spec brake rather than its own formula.

A game extends the spec with its own kinds of vehicle, and a VehicleComponent
takes their assets:

```cpp
struct TruckSpec : sfs::VehicleSpec
{
  float hitchHeight = 0.5f;
  float cargoCapacity = 2000.0f;
};
```

Live state, not authored data, is written on the agent's `NavAgentComponent`
(hidden fields), so it goes with the entity:

| Field | Written to |
| --- | --- |
| `hitch` | hitch (`NavHitch{towed, hitchBehind, drawbar, axle, forwardLimit, reverseLimit, rigid, mount}`) or unhitch (`reset()`) |
| `speedCap` | drive no faster than this (m/s; 0 stands it, braking; infinity: no cap): a working pace, a held pace |
| `active` | leave it out (`false`: carried by something else, switched off; not planned, moved or claimed, and not solid to the others) or take it back |

The system reads the hitch and `active` at its update; the fleet reads
`speedCap` and `priority` off the component live, whenever it plans, claims
or drives, so a value written just before an order counts, and `solid()`
judges by the cap on the component now (main thread only):

```cpp
auto* agent = truck.getComponent<sfs::NavAgentComponent>();
agent->hitch = sfs::NavHitch{trailer, 1.0f, 4.0f};
agent->speedCap = 2.0f; // m/s, a working pace
navigation().requestGoal(truck, {.pose = {{40.0f, 12.0f}, 1.57f}});
```

`drawbar` runs
from the hitch to the towed thing's axle (where it pivots) and `axle` says
how far that axle is ahead of the towed entity's origin (negative: behind);
its colliders are its box, measured from the axle. The system plans the rig
and writes the towed entity's transform. Its live trailer is the one its
paths were planned with: along a path, the path's own angle on the hitch at
the point it's at (the follower places the agent on its path); by hand,
`hitchStep()` from where it was. A game that draws or collides the towed
thing reads that angle (`navigation().hitchAngle(agent)`) rather than swinging its own
copy. While nothing moves the agent, the
system takes the angle the towed thing was left at.

A mounted part (`rigid = true`: a plough blade, a forklift's mast) joins
the agent's own boxes. Each of its colliders is measured by
`nav::mountedBox()`: its corners bounded in the agent's own
frame, level (x from the reference point, heights up from the agent's
origin), so the box is its true size whatever the body's pitch or roll when
it's measured. The tilt is never baked into a size: every check stands the
boxes on the ground per pose with `nav::stanceOf()`. `NavHitch::mount` is the
part's pose in the agent's frame as its mount holds it in the state it's
driven in (a blade raised for travel, lowered working): the game sets it
from its authored mount and hitches again when the state changes (without
one, the part is measured where it's held now relative to the agent). The
box is planned exactly where the part is held: no allowance is added for
the body bouncing. A game's own planners measure mounted parts with
the same function and the same mount. Call `navigation().refresh(agent)`
after moving a mounted part.

The system writes the agent's transform (and its trailer's) while it drives.
Don't move it yourself meanwhile; move it while it stands and it plans from
there next time.

## Sending it somewhere

```cpp
navigation().requestGoal(truck, {.pose = {{40.0f, 12.0f}, 1.57f}}); // position, heading
```

`requestGoals` takes several goals (it goes to the quickest) and an optional
goal test ("anywhere clear of the gate"). Each request has an id; the last one
counts. How it goes comes back as news (below).

A goal may also say how it's come to: `arriveGear` (`AgentGoal`'s, the
planner's `vehicle::Goal`'s) is 0 (either way, the
default), 1 (driving in forward) or -1 (backing in: a parking spot a rig is
reversed into, a trailer backed into its row). The last stretch into the goal
is then driven in that gear whatever came before: a rig that could drive
straight into a drive-through bay instead drives past it and backs in. The
curves' last stretch, the window search's shots and lined-up approaches, the
smoother's last shortcut and the free-space table all keep to it; the speed profile and follower need nothing new (a
cusp, then backing to a stand).

```cpp
sfs::nav::AgentGoal spot{.hitch = 0.0f, .pose = {{-8.2f, 32.0f}, 3.14159f}};
spot.arriveGear = -1; // reversed in, its trailer straight behind
navigation().requestGoal(semi, spot);
```

The system tells how its agents are getting on with
`sfs::nav::AgentEvent` (`engine/runtime/navigation/agentEvent.h`), an
[event](../../core/events/index.md) about one agent, sent with its entity as
it happens during the system's update: its `kind`, the `request` it's about,
the `blockers` that hem it in, and `other`, the other agent's entity (invalid
when it names none), to ask the navigation about
(`navigation().pose(news.other)`). A system that wants it makes a consumer in
`create()`:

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
| `Yielding`, `Resumed` | it began standing for `other`'s reservation or zone, or giving way to it (sent to a wait spot off its way, then held by its body: one meeting, one `Yielding`), and went on |
| `NeedsPlan` | a game's path can't go on as it was (it went to a wait spot, or a static obstacle is on it): plan it again from where it stands |

`navigation().state(entity)` says what it's doing now (Idle, Planning,
Moving, Yielding, Arrived, Blocked); `pose`, `speed`, `along`, `curvature`,
`path`, `spec`, `counters`, `footprint`, `schedule` (what traffic has it do
this frame) and `solid` read the rest, by entity. What points into the engine
(`path`, `spec`) is valid for this step only: compare or read it now, never
keep it.

**No "no way" from a time limit.** Window searches are budgeted in nodes,
never the clock, so the answer is the same on a fast or a busy machine. Within
one plan a window grows in rounds, each twice the last, from `nodeBudget` up
to `budgetCap`; a plan whose window ends short of its goal there is
`OutOfBudget`, never `Blocked`, and the agent stands (`Planning`) till the
finished plan is in: the clear way so far is never driven (a partial leg). A
request named by `PlanRequest::resumeKey` is kept when it ends at its cap, and
the same request asked again with that key plans with its cap doubled. It
doubles up to `PlanRequest::mostDoublings` (6) times; `PlanResult::doublings`
says how often it has, and `PlanResult::mayGrow` whether asking again grows it
further (false once it has grown as far as it may: then only a change in the
world is worth asking again for). The key vouches for the space, cost and
coarse graph, so whoever sets it gives a new one when they change; the rest of
the request is compared, and one that differs
starts at the first cap. Plans are kept in the scene's planning state (below), the
latest two of each `PlanRequest::requester` (the agent asking, so another's
never push its own out), for `PlanningState::Settings::keptSteps` steps (3600,
a minute at 60 steps a second) after the `PlanRequest::step` of the request
that left them: the engine's step count, `time().step()`, never the clock, so a
run keeps and drops the same searches every time. A request with no `state`
keeps none. It only reports `Blocked` when every reachable pose was tried, or at
once when something stands on every goal (no pose there is clear, so none is
ever reached; `blockers` names what's on it) or the cost layer bars the ground
under it (an infinite factor: "where it's to stop is ground it's kept off").
Starting touching something with a goal within getting out of it is the one
exception: that's searched.

A way out of a touch at its start goes by the textbook rule for getting out
of contact, within `vehicle::ESCAPE_REACH` (3 m): each step may touch only the
shapes the vehicle stood touching where the way started (every one the
stand-here check finds there, its trailer's included), and where the step
ends it may stand no deeper in any of them than it stood at the start, give
or take a millimetre of rounding. The bound is the start's depth, never the
last step's, so a way can't creep in a little at a time. A shape a step's
look over its motion is clear of is let off no more, and the way out is over
once every one is. Shapes are judged one by one, not by body: a fence of
posts and rails in one body lets off only the rail it stands against, so a
turn from beside it can't swing into the rail round the corner, nor sweep
deeper along the one it started against. Backing out from against a wall, it
can't go on into the wall, nor into a rock behind it it didn't start against.

Depth is the ground-plane depth (`nav::depthIn()`): the least distance along
the ground that would part the box's outline from the shape's, where their
heights meet. Every Space reports it alike, so a way out is judged the same
in a test's `BoxSpace`, a route dump's replay and the live colliders. Height
only decides whether they meet: a raised blade grazing a rail's top is as
deep in it as standing beside it would be, and sliding along the rail keeps
that depth. Depth is judged at each step's end, so while a walk escapes it
steps at the final check's spacing whatever it was asked.

The search, the smoother, the final check, `priceOf()` and `touchesAlong()`
share the rule through their one walk (`Motions::walk()`), which takes each
step out by `Motions::escapeStep()`. A walk carries the way's start
(`Walk::startIn`, the shapes and their depths, shared) and which of them are
let off no more (`Walk::cleared`), and the search gives each node's walk the
way's own start and the node's `cleared`, so it judges every step exactly as
the final check will. A step's look over its motion (`Space::overlaps()`) is
refined in halves only where it touches a shape that isn't let off, so a step
out costs a few queries. A game checking a way of its own, step by step, uses
the same calls: `Motions::letOffAt()` where the way starts, then
`escapeStep()` for each step, keeping `cleared`, until it answers `Out`.

A way planned again from a stand within its reach, as when a rig stopped for
traffic sets off again, is a new plan from a new start, and its own start's
depths would let each restart in by the rounding again. A result carries the
shapes and depths its way out was held to (`PlanResult::startIn`); handed on
as `PlanRequest::startIn`, a shape the restart touches no deeper than that
and the rounding is held to the earlier depth, so a chain of restarts ends
no deeper than the first plan started. The fleet does it for its own agents:
each plan it asks from where an agent stands takes the held start of the
agent's last plan (`PlanAsk::startIn`, from `AgentPlan::startIn`), and a plan
that starts clear lets it go.

A window whose goals are sealed off from where it starts is known before
anything is grown, by the relaxation Dolgov's 2D heuristic is built on: the
cells the vehicle's reference point may be on are spread over from the goals,
through every cell that isn't solid at the vehicle's inscribed half width and
whose ground isn't barred, the diagonals too (a step is shorter than a cell).
If the spread never reaches the window's start, nothing the vehicle can do
gets there in that window, and the window is exhausted at once, its blockers
the solids the spread was sealed by. The raster marks a cell solid when
anything is over it at any height, a roof the vehicle fits under included, so
each solid cell that seals the spread is checked exactly with a probe in the
vehicle's own height band, and spread through when it isn't one. It's skipped
for a start touching something, for a goal test, and when a check step is
longer than a cell. A plan's windows share their 2D heuristic's work: the
rasters of what's solid and of the cost layer are made once per area, and with
a planning state kept for plans of the same world and vehicle. A `Blocked`
result tells its reasons apart by its `why`, and lists the `blockers`: what
stands on its goal, or what hemmed in the last window searched.

The steering's words (`Steering::paths()`) are every Reeds-Shepp family
in its continuous-curvature form, each solved in closed form over the turns'
circles, never sampled: in one gear, forward or backing all the way, CSC and
CCC; with cusps, C|C, the three-point turn C|C|C, C|CC and CC|C, CC|CC and
C|CC|C, C|CSC and CSC|C, and C|CSC|C. Each ends exactly at its goal, and a
family mirrored in time (C|CC and CC|C) is laid once each way round.

Every planner call builds its rig's steering (`Steering`, one per curvature
level). The table of elementary turns each one needs is computed once per
curvature and curvature rate and shared by every later call (it costs
milliseconds), so a stand check or a short plan doesn't pay for it again.

## Ground costs and traffic

A game says what ground costs with `setCostLayer(name, layer)`: a
`nav::CostLayer` gives a factor on time for a pose (`factor()`: 1 ordinary
ground, a dirt path 0.85, infinity for never) and where nothing may stop
(`noWait`: gateways). A layer may also have cells of its own, a costmap as
Nav2 keeps one: `costCells()` says where its lattice lies (`cell` metres a
side, `origin`), and `fillCells()` fills a block of it, each cell the factor
the agent's reference point pays there, infinity where no part of its
footprint may ever be (a car's wheels off a lawn). The planner prices a pose
at `factor()` times its reference point's cell, and bars it where any of its
ground samples (`groundSamples()`: three along each box by three across, the
reference point, and the trailer's box swung on its hitch) is on a barred
cell: Nav2's footprint cost. It fills the cells a tile of 32 by 32 at a time
as a search first reads them, so only the ground a search reaches is ever
filled, and keeps them on the thread for its next plan over the same layer.
A footprint that starts over barred cells gets off them by the escape rule
(`CostCells::escape`, a price a second, within `ESCAPE_REACH` of where its
way starts and never over more of them than it started over); 0 bars them
even then. A request's `overhangs` names boxes that may reach over barred
cells, each second costing `CostCells::overhang` (a raised part over a low
hedge). `barring` false says no cell is barred, so only the reference
point's cell is read. The heuristic's map takes the least cell under each of
its cells, and the search's lower bounds the least over the ground a way that
could still beat its way may cross. Layers multiply (`nav::CombinedCost`: the first with cells lays
the lattice, another's cells are read at its cells' middles). `nav::WindowCost` keeps a search inside a rectangle
laid in a frame of its own (a keep-in zone, a keepout filter turned round):
inside it answers as the layer it wraps, outside it bars the ground, so a
search that finds no way in it has proven there's none in the rectangle.

The colliders' heights are measured over the ground `setGround(ground)`
gives, level at 0 until it's set: a shared `nav::Ground` (its `heightAt(point)`,
and `reliefIn(area)`, bounds on its lowest and highest heights and steepest
slope over an area, which the broad phase grows its reach by; a ground that
can't say answers infinite bounds, the default, and nothing on it is cleared
without the exact check). `nav::LevelGround(height)` is flat, and
`nav::FunctionGround(height, steepest)` a formula with the steepest slope it
has. It's read from planning threads and never changes once given. A game
whose ground changes in play, worn
or dug, sets it again: the space over the frozen colliders is made again over
the new ground with a key of its own, `CollisionSpace::Options::groundKey`,
so plans and checks started after it go by it at once and the room fields,
whose heights are over the ground, are made for it. The colliders aren't
frozen again and the coarse graph, a corridor only, isn't built again, and
each plan already under way keeps the space, and so the ground, it started
with. A space of the game's own, from `setSpace()`, has its own ground; one
made by the game over its own worlds is given a new `groundKey` with each
new ground.

Agents meeting is the textbook multi-vehicle method AGV and mining fleets
use: **prioritised planning with a space-time reservation table**
(`nav::Traffic`), plus **zones** for narrow places. There is no negotiation
per meeting:

1. **Fixed priorities.** Agents are ranked by priority, then by id: one total
   order. A game writes each agent's `NavAgentComponent::priority` from a
   named table of tasks (a crane above the truck it loads, above other
   work, above travelling); the rank of a pair never flips while their
   tasks stand.
2. **Reservations.** Each frame, in rank order, each moving agent reserves
   the ground its body sweeps along its path, every `claimEvery` metres for
   `claimSeconds`, each sample in the time window its speed profile has it
   there; its body includes all its boxes (a mounted blade, a trailer) and its
   **stopping stretch** (`AgentMotion::stoppingDistance()`, the vehicle's
   `Follower::stoppingDistance()`), and its reservation ends where it will
   stand. Its timed samples reach at least through its stopping stretch,
   however long `claimSeconds` is, so it stands short of whatever that
   stretch reaches. A stopping stretch holds those coming into it; one
   already in it whose way leads on away (the one in front) isn't stood for
   it, only for where that one is now: the one behind stands short of its
   body, as a driver behind keeps his distance and brakes. Head-on, each
   still stands for the other. A lower agent checks its own samples against
   every higher reservation in space and time: where they first meet, it
   stands at the last point of its path where its body is clear of the
   higher reservations (the met one's whole way on, `wayReach`, included)
   and with no part of its body (each box's middle and corners) in a
   `noWait` place, and goes on once they have passed.
3. **Wait spots.** With nowhere clear on its path, or standing in the way of
   a higher agent that stands for its body (head-on in a lane), the lower
   agent is `inTheWay`: it brakes to a stand (never on past where traffic
   has it stand), then is planned (the same hybrid A\*) to the nearest
   pose clear of every higher agent's body and all the way it has yet to go
   (`Traffic::reservedAbove()`: its next seconds and on to `wayReach`, its
   goal included, so it never waits where one is still to come), with no
   part of its body in a `noWait` place (and, in the way out of narrow
   ground a lower agent holds, clear of all that one claims too), then
   planned on from there (a game's path is handed back with `NeedsPlan`),
   held by the reservations till they've passed. The claimed body of the one
   it's in the way of (where it is and, moving, its stopping stretch:
   `Traffic::bodyOf()`) is a solid on the way there, so the way passes where
   one still rolling to its stop will stand, not where it is now; so is
   narrow ground another holds, except a stretch it is in already (it backs
   out through all of that). One that finds no wait spot stands where it is
   (at its stop) and doesn't look again while that one still holds it: if
   that leaves the two waiting on each other, it's a deadlock (below).

   The way there is checked like any other leg, before it's driven
   (`Traffic::crossing()`, the same check and gap as below, every higher
   agent's reservation as planned: all of its way on, or up to its stop if
   it stands for a third one; its way out of the ground it's leaving isn't
   held): where it would meet one, unless it can wait where it stands
   (clear of them all), it is planned again with that agent's way a solid
   (the traffic margin kept off it; but the ground it stands in now: it goes
   out through that), up to `avoidTries` (2) times; with no way round, its first way is
   driven. The same check runs on every trip the fleet plans on its own
   (re-planned round a static obstacle, after a wait spot), where any
   clear place short of the meeting will do to wait in.
4. **Zones.** Narrow places, where one agent can't pass another as wide as
   itself (its boxes' sides hemmed in by the statics on both sides: a
   gateway, a lane between buildings), are found along each path from the
   colliders, never placed by hand. Each is a mutex, contended once an
   agent's claim comes into its ground (its body gets there before its
   reference point does). Zones go by the same ranks as reservations, so a
   pair never swap who goes first between the two: a narrow stretch is
   granted whole (stretches with less than two of its lengths between them
   as one, so it never holds one while waiting for the next) unless another
   holds ground it overlaps and either ranks above it or is committed to it
   (in it, or unable to stop short of it: its stopping stretch reaches it).
   One ranked lower that holds it but could still stop gives it up, as a
   driver at a single-track gateway lets the vehicle with right of way
   through. It's held until its body has left it. Nobody enters ground
   another holds; one already in it goes on through. One waiting for it
   stands at the last point short of it where its body is clear of all the
   holder's ground (its way through and out) and of `noWait` places, never
   in the gateway's mouth the holder has to come out through; already in
   that way with nowhere clear, it is `inTheWay` and goes to a wait spot.
   Never hold-and-wait: a stretch it isn't in yet is given up while it
   stands short of it (for another's reservation, body or zone), so a
   higher agent waiting for it gets it. One in a narrow place that a
   higher agent waits for goes first: the waiting one's reservation doesn't
   stop it, only its body does, and then it is in that one's way and goes
   to a wait spot (two trucks meeting head-on in a narrow lane: never both
   standing for good). Not while the waiting one is moving off already: in
   the way itself and able to go, so they're never both off to wait spots
   at once. One its fleet can't move off (stuck, its last wait-spot search
   failed, or a speed cap of 0: `TrafficClaim::cantMoveOff`) leaves the one in the
   narrow place to move off instead, at once rather than after the deadlock
   breaker.
5. **Static obstacles.** An agent with nothing to do (no path, or at its
   end, and no plan on the way), one stood `parkedAfter` not for traffic (a
   stop its game made: a speed cap of 0), and a stuck one are
   `navigation().solid(entity)`, the one test: a static solid in every plan
   (and in the worlds a game's own planners are handed), never waited on. It
   holds no narrow ground, even standing in a narrow place: a yield must have
   a way out, and one standing for good never leaves, so only its body holds
   the others (one sent to meet it, which waits for it there, comes up to it
   rather than waiting for the place for ever). A path
   into one is planned round it at once (`Why::Solid`; a game's path handed
   back with `NeedsPlan`), standing short of it meanwhile. A game's way
   handed back that comes back the same (end, heading, length) for the same
   obstacle isn't handed back again: planned again, it would come back the
   same; the agent stands short of it, logged once, till it moves. One whose
   game is planning its next path (`navigation().setPlanning()`) is about to
   move, so it's never a solid meanwhile: two vehicles side by side, each
   planning its way off with the other a solid in its plan, would search on
   for ever.

6. **Easing off.** Where a lower agent's stop is short of a crossing the
   higher one will have cleared in time (it is moving, won't stand there,
   and its timed reservation over the crossing ends), the lower one eases
   off to arrive at its stop just as the crossing clears
   (`TrafficSchedule::easeTo`, a speed cap through its own speed profile and
   brakes) instead of braking to a stand there. It still never passes the
   stop while the crossing is reserved, and slower than a walking pace
   (1 m/s) it just stands and waits.
7. **Deadlocks.** Who stands waiting for whom is a wait-for graph
   (`Traffic::waitsOn()`: held still short of another's reservation,
   narrow place or body; each agent waits on at most one). Each update the
   fleet looks for:
    - a **cycle** (`Traffic::cycles()`), every member held
      `deadlockAfter` (1 s): the lowest ranked member that can yields,
      planned to a wait spot clear of all the ground every other member
      (and any queued behind them) claims (`Traffic::claimed()`: body, next
      seconds, way on), their bodies solids on the way there kept the
      traffic margin off. With no such spot (or held on its way there) the
      next lowest yields instead: one at a time, never two yielding into
      each other. While it goes to its wait spot it ranks above them (they
      let it in); once there it ranks below them till it's on its way free
      of them (they go through first). Nobody able to yield: the lowest is
      stuck, a static obstacle the others plan round; that's logged once
      (the same members forming it again, one of them planned again, isn't
      news).
    - a **chain** ending in one standing with no path to drive that isn't
      moving off (its plan, or its game's, long in coming): a deadlock once
      both the waiter and the one it waits on have stood that way
      `parkedForGood x parkedAfter` (2 x 2 s). Lower, it yields to a wait spot clear of the
      waiter's way; otherwise it's stuck for now, a static obstacle the
      waiter plans round.

   Each deadlock is logged with who, where, what each waits for and how
   long they stood, which agent gave way and where to, and how many seconds
   after they stood it broke (`Fleet::deadlockStats()` counts them; a
   game's agents are named by their `NameComponent`). Two drivers in a
   car park: one backs off to somewhere actually clear and lets the other
   through.

8. **Getting out of the way.** A lower agent that is already in a higher
   one's way (its body, or the sample it's on, within the traffic margin of
   the ground that one claims: body, next seconds, way on) and on its way
   out of it (moving, or going to a wait spot off it) is never held there
   by that one's reservation: standing there it would only be in its way
   (and stopped at once, within its brakes' reach). It goes on out, and the
   higher one stands short of its way out (its samples up to the first
   clear of that ground; going to a wait spot, up to the last of its way
   there in that ground) wherever they'd meet in time, as it stands for a
   body (`Why::Body`), unless it's on that way out already (then it goes on
   as its own way says). One standing still with a path of its own isn't on
   its way out: it's held as before (in the way: a wait spot).

**Path and speed apart.** Traffic is path-velocity decomposition (Kant and
Zucker): each agent's path is planned round the statics (and what's solid,
above), and traffic never bends it; it only sets how far along it the agent
may go and how fast, by where it must stand (`stopAt`) and what it eases off
to (`easeTo`). A meeting that waiting can't settle is settled by planning a
new path, a wait spot or a way round (steps 3 and 5), never by traffic
steering. That keeps each frame's work to checking samples along fixed
paths: agents x samples, not a joint search over every agent.

Each claim sample keeps the bounds of its boxes, so a check between two
samples first compares their bounds grown by the margin that check keeps
(the broad phase) and tests the boxes themselves only where those are near:
the same answer as testing every box, for a fraction of the work.

Whatever its rank, nobody drives on into another's body (`Why::Body`),
except out of one it stands touching: an agent standing still in a touch
with one standing still too, whose way started in that touch
(`TrafficClaim::start`), drives its way out of it (the first
`AgentKind::escapeReach()`, 3 m for a vehicle, from where its way starts aren't held by that
body: the planner's own let-off, the way planned out of the touch), never
further into it. A way that only came into a touch (stood at once there) is
held by it like any body; a standing body, or one not moving, is kept the
planners' own gap away (`AgentKind::gap()`, a vehicle's `Tunables::gap`, 2 cm): a wait spot planned
past it at that gap is never stood short of. A higher agent standing short of
a lower one's body reserves only up to there, so a lower one already crossing
in front of it carries on through rather than stopping in front of it.

`navigation().schedule(entity)` says what an agent does this frame and why: `Why`
(None, Reserved, Zone, Body, Solid), where it stands (`stopAt`), for whom
(`by`), whether it's `inTheWay` and what it eases off to (`easeTo`). A game's
stuck log can print it.

```cpp
navigation().requestGoal(car, goal); // a parked van on its way: planned round it
crane.getComponent<sfs::NavAgentComponent>()->priority = 4; // everyone keeps out
```

`navigation().cooperate(a, b, true)` exempts a pair that keep their own
spacing (an escort beside the vehicle it guards): a `NavPairedWith`
relationship on `a`, ended with `false` or when either goes.

## A game's own paths and checks

- `setPath(entity, path)` drives a path the game laid itself (a patrol route),
  claimed and given way to like any other.
- `planNow(entity, ask)` plans synchronously on the calling thread: only for
  a check that truly needs its answer this frame. Everything else goes through
  `scheduler()`, the scene's one [planning scheduler](scheduler.md): a game's
  own planning submits its jobs there (`nav::vehicle::submitPlan()` for one
  vehicle plan) and collects their legs on the main thread.
- `planAhead(entity, ask)` plans an agent's next way from where its current
  path ends, needed by when it gets there (a look-ahead job, shed first under
  load); `ahead(entity)` hands it over once it's finished. Hand it over with
  `setPath()` as the current path ends: a moving agent then never stops for
  a route, and if it's late the agent eases to a stand at the end of what it
  has (its speed profile's normal stop) and pulls away when it comes.
- `standsClear(entity, pose, ask)` and `standHit(entity, pose, ask)` are THE
  stand-here check of an agent over the scene's world as it stands now: the
  scene's solids and, with `StandAsk::others` (on by default), every other
  agent that won't move, as its plans see them, by its kind's own check
  (`AgentKind::standHit()`: for a vehicle its boxes and the gap round them).
  `StandAsk` names its trailer's angle (none: the trailer isn't checked), its
  mode, solids to leave out (what it stands against, such as what it's to
  hitch on to) and, when it would stand as something else (with a trailer
  still to hitch), the spec it would have. Nothing is cached per agent: each
  ask reads the scene's one world.
  ```cpp
  nav::StandAsk ask;
  ask.hitch = 0.0f; // its trailer straight behind
  if (navigation().standsClear(van, spot, ask))
    park(van, spot);
  ```
- `standCheck(entity, ask)` is the same check for a worker thread: the world
  as it stands now, frozen into the function it returns, safe to call from
  any thread, as a job checks the many stands it lays.
- `touchesAlong(entity, from, hitch, segments, endAgainst, mode, spec)` is THE
  check of a way a game laid itself for a vehicle agent, over the scene's
  solids, as a look-ahead checks the way it drives each frame (below).
- `world()` is what the agents plan in: the scene's colliders that aren't
  agents' parts (or the space `setSpace()` gave), what ground costs, the
  coarse graph and the planning state, with no agent in it. `worldFor(entity,
  ask)` is the world that agent's own plans see: `world()` with every other
  agent that stands in its way as a solid (standing still, parked, stuck, or
  standing past `parkedAfter` while its game plans its way, as nothing moves
  it off till that plan is in), unless `WorldAsk::others` is off, and with the
  agents and colliders `WorldAsk::ignore` names left out (a box about to be
  carried off, a cart the game is about to move). Both are frozen, safe to
  plan in on any thread: a game that plans its own ways (`nav::vehicle::planNow()`
  or `submitPlan()` with a `PlanRequest` of its own costs) takes its
  `PlanRequest::space` from here, so its plans, the stand checks and the
  look-ahead all read the one world.
  ```cpp
  nav::vehicle::PlanRequest request = myRequest(van);
  request.space = navigation().worldFor(van, {.ignore = {crateId}}).space;
  ```
- `nav::vehicle::planNow(PlanRequest)` is the vehicle planner on its own, for
  tools that don't want a scene.
- `nav::vehicle::touches(request, pose, hitch)` is THE stand-here check: what
  the vehicle standing at `pose` touches (its boxes plus `Tunables::gap`; its
  trailer at `hitch` when given). The planner starts by it and refuses a goal
  by it ("something stands where it's to stop"), so a game choosing a spot to
  stop at asks this with the request it plans with, never a check of its own:
  a spot it passes is one the plan can reach.
- `nav::vehicle::touchesAlong(request, from, hitch, segments, endAgainst)` is THE
  check of a way the game laid itself (a patrol route, its own eased curves
  sampled into segments, a straight onto a hitch): the planner's own final
  check (its boxes plus `Tunables::gap`, a pose every `Tunables::checkStep`,
  the trailer swung on its hitch and kept within its limits), either gear.
  Getting out of a touch at the start, within `ESCAPE_REACH`, goes by the
  rule `planNow()`'s ways out go by: it may touch only the shapes it stands
  touching there, and stand no deeper in any of them than it stood there. A
  way that ends against what it's meant to meet (backing onto what it's to
  hitch) names it in `endAgainst`, the ids its solids have in the Space
  (`Space::Hit::id`): in its last `ESCAPE_REACH` metres touches with those
  are let off, and with nothing else (a rock beside the drawbar is still a
  touch). The Space leaves them out of the query itself
  (`Space::hitExcept()`, as a physics engine's overlap queries take
  exclusions). It returns where the way first touches (metres along it), or
  nothing when it's clear. A game never checks its own ways with a check of
  its own: the planner's ways and the game's are clear by the same rule. A live
  look-ahead (every frame, as the vehicle drives) uses the overload taking a
  `Motions` made once and kept (its probes prepared once) and a `step`: the
  motion between two steps is swept, as the search's check is, so nothing
  slips between them however far it looks.
- `nav::vehicle::drivenSteps(poses, along, gears)` is THE form a game checks
  the points it was handed in (its route, its look-ahead): from each point to
  the next, the curvature that turns it from one heading to the next over the
  step, in the later point's gear (a cusp, the same point twice, no step). A
  lane trip checks a stretch's poses so.
- A rig's state along a way is one state, THE motion model's: the reference
  point's pose along each segment (`advance()`), and a trailer's angle on its
  hitch followed over each segment's own grid of equal steps at most
  `HITCH_STEP` (5 cm) apart, each at its mean curvature
  (`nav::vehicle::TrailerAlong`, over `hitchStep()`). The angle at a grid
  point doesn't depend on how a walk steps along the segment, so the search's
  motions and shots, the planner's final check (a path walked along its own
  segments), `priceOf()`, `touchesAlong()` and a path's samples (`sample()`,
  whose points at the default `Tunables::sampleStep` are the grid's) all hold
  the angle the search had, to the bit. The trailer's limits are checked at
  every grid point: its forward limit driving ahead, its reverse limit backing,
  and at a change of direction the limit of the gear it changes to; only a
  way's start may stand past its limit, and the way then only brings it back.
  Backing a trailer is unstable, so an angle integrated any other way drifts
  from it: a game reads a path's trailer from its points' `hitch`, as the
  follower does, never integrating it again. A game checking the samples'
  steps (`drivenSteps()`) follows the angle at the same points, the same to
  rounding.
- A game's bespoke manoeuvres (turns at the end of a row, going round what
  stands on a pass) are planned with `planNow()` too, with their own
  `CostLayer` (stay in the turning area with a `WindowCost`, keep near the
  pass's line) and a small first `nodeBudget`: a shot (a U-turn, a bulb turn,
  a three-point turn) where one's clear, else the search. Searched in a
  window, a turn with no way is proven to have none there, so the game can
  lay out its work another way. Plan and drive the same request and both get
  the same way.
- `setPath()` follows the path from its start: hand over a path that starts
  where the agent is. Handed over on the move, a path that goes on in the gear
  the agent moves in is driven on at its speed (profile it from that speed); one
  setting off the other way starts from a stand. A game planning while its agent
  moves plans from where it comes to a stand (the path at
  `along() + Follower::stoppingDistance()`) and hands the path over once it has
  stood.

## A player at the wheel

A game lets the player drive an agent (first person, say) through the same
system, so the player's vehicle moves by exactly the physics the AI's paths
are driven by:

```cpp
navigation().takeWheel(truck);          // its goal or path dropped
sfs::nav::Controls c;
c.throttle = 1.0f;                      // 0..1
c.brake = 0.0f;                         // 0..1
c.steer = 0.5f;                         // -1..1 of full lock, + left
c.gear = 1;                             // 1 forward, -1 backing up
navigation().setControls(truck, c);     // each frame
agent->speedCap = workingPace;          // NavAgentComponent's: still holds
navigation().handBack(truck);           // stands where it is
```

Each update the system moves it by the last controls given, by its kind's own
motion (`AgentMotion::takeWheel()`; the vehicle's is `nav::vehicle::HandDrive`),
and writes its transform and its trailer's as for any agent. `HandDrive` is
built from the agent's own `VehicleModel` (`modelOf(spec)`: the spec derived by
`applySpec()`), so nothing in it is a number of its own:

- the wheel turns toward the steering asked for at `steerRate`, never past
  full lock (from `wheelbase` and `minRadius`);
- the throttle asks for its share of the gear's top speed, never more than
  `VehicleModel::speedAt()` allows on the curve it's on (the speed profile's
  own limit) or the caller's speed cap, reached at the derived `accel`; let
  off, the drive holds it back to that at the same rate (the drivetrain
  carries the same force either way);
- the brake adds the derived `brake` rate;
- asked for the other gear while moving, it brakes to a stand, then stands
  `shuttleSeconds` (as the follower does at a cusp) before it moves off;
- a trailer swings on its hitch by `hitchStep()`, within its limits.

While it's driven by hand it's solid to every other agent (`navigation().solid(entity)`):
where it goes next is anyone's guess, so the others plan round where it is and
are planned again if it gets in their way. `requestGoal()` or `setPath()` on
it hands it back first. `Fleet::takeWheel()`, `setControls()`, `handBack()`
and `handDriven()` are the same without entities (tests, tools).

## Debug view

`settings()` offers **Draw paths** (green forward, orange backing, the goal in
blue), **Draw claims** (each agent's next seconds; yellow while it stands for a higher reservation or a zone, or gives way) and
**Draw blocked ways** (red: the agent and what blocks it). They draw with
`debugDraw()` and, like every debug feature, only while
`debugFeatures::enabled()`: in the editor, Debug builds and development
exports, never in a release export.

### The route dump

To look at a plan again away from the game, set `SFS_ROUTE_DUMP` to a folder
(a debug setting, read once through `debugFeatures::environment()`): every
plan `planNow()` makes is written there as `route-<n>.json`, the first
`SFS_ROUTE_DUMP_MOST` of a run (500 when it isn't set); a folder that can't be made or written, or a dump that fails for any
reason but the JSON itself, is warned of once, and nothing more is dumped
that run. Dumping never stops a plan. A dump holds the whole request (the
vehicle, its tunables, the start, the goals, the corridor and the rest), the
world it saw (`Space::outlines()`: each solid's outline, height band and id;
a cost layer's factor at the middle of each of the heuristic's cells, facing
heading 0, its `raster()` over the same cells and its `floor()`, and its own
cells, if it has them, as they are over the same area) and what it found: its
state, reason, seconds and nodes, and for a way, its segments (`[gear, length,
k0, k1]` each), start pose and start hitch angle, so the way itself can be
checked or re-priced later. The cells cover the widest window a plan
searches round its start and goals (`windowRound()` with its margin and
turning room, grown by `Tunables::windowGrowth`), and the whole area the plan
read the cost layer over, every window it searched, laid on the lattice of
cells from the origin. A goal region (`goalTest`) is captured as the answers it
gave, each pose it was asked about and whether it took it: the replay answers
those, and refuses any pose it was never asked about.
`nav::vehicle::routeRequest(json)` makes the request again, its world a
`BoxSpace`, to plan it again in a test or a tool: a `std::optional`, empty
with a warning for a dump that can't be read. `routeJson(request, result,
reads)` writes one, `reads` what the plan read (`RouteReads`, filled through
the request `captureReads()` makes; `planNow()` does it while dumping). The planner tests replay
every dump in the folder `SFS_ROUTE_REPLAY` names and print what each found
then and now:

```sh
SFS_ROUTE_DUMP=/tmp/routes ./myGame           # capture
SFS_ROUTE_REPLAY=/tmp/routes ./plannerTests   # plan them again
```

The replay is exact for upright boxes and round colliders on flat ground,
and as near as their footprints for the rest; a way out of a touch is judged
by the same ground-plane depths live and in the replay. A cost is replayed as its
cell's, whatever a pose's heading: a cost that depends on the heading or
changes within a cell is replayed as near as that; a layer's own cells are
replayed exactly. Outside the captured cells the replay prices ordinary
ground, factor 1. The replayed `floor()` is
the captured one capped at 1, as the ordinary ground outside the cells is
factor 1. A search gone on with from one kept has the reads of its earlier
calls in their own dumps. A coarse graph, a cancel flag and the cost layer's
`noWait()` aren't captured. A Space of a game's own lists its solids by overriding
`outlines()` (one that wraps another forwards it).

## What's solid, in 2D

`nav::CollisionSpace` answers "would these boxes touch anything?" from the
frozen colliders exactly. When something needs the colliders as outlines
instead (a coverage planner tracing obstacles, a game's cells, a 2D heuristic),
it takes them from `nav::footprints(world, layers, ignore, ground)` or
`CollisionSpace::footprints()`: each collider's exact footprint as a
`SolidOutline` (a box's outline yawed as it's turned, the upright box round
it when tipped; a sphere's or capsule's circle), with its height band over the
ground and its body's id. It's the one place a collider's 2D outline is worked
out: `CollisionSpace::raster()` uses it too, so nothing keeps a copy of its own.
(A capsule lying over gets the circle round all of it as it lies.)

Every Space answers `hitExcept(prepared, pose, ignore)` exactly, as it answers
`hit()`: what the boxes touch besides the solids named, a solid touched behind
an ignored one included. It answers `overlaps(prepared, pose, ignore, out)`
as exactly: every shape the boxes overlap besides the solids named, each
once, with its id, its `part` (which of the solid's shapes it is: a
collider's index in its body's shapes, a `BoxSpace` solid's index in its
list, a `SpaceWithSolids` solid of its own with `OWN_PART` set) and its
ground-plane depth (`nav::depthIn()`), the same in every Space. A hit's and
an overlap's `point` is the contact point for a collider and the solid's
middle in a `BoxSpace`. Neither has a default, so a Space of a game's own
can't leave them out; one that wraps another forwards them.

### The broad phase

Most poses a plan checks are in the open, nowhere near a collider. Before
asking Jolt, `CollisionSpace` looks each probe up in its worlds' **clearance**
(the textbook distance-field broad phase, a `nav::ClearanceField` of
`Kind::Bound`): for a world of more than a few colliders, a grid (a quarter
metre, up to 12 m from anything: a probe never reaches further) of how far
each cell is at least from the nearest collider at any height, laid out in
16 m tiles, each made the first time a plan's query falls in it
(`nav::distanceField()`, the coarse graph's exact Euclidean distance
transform, over the tile and the margin a collider just outside it could
still reach), so a big world's plan only costs the tiles it actually visits,
less the most a point and a collider's surface can be off their cells'
middles; for a world of a few (parked vehicles), the footprints themselves,
exactly. A probe's circumscribed disc is looked up first: in the open, one
read settles it. Else each probe shape is covered by a few discs along its length, laid
level in the body's frame and grown by the most the ground can lean the shape
there (Ziegler and Stiller's disc cover, grown by the slope bound): the tilt
the ground's `reliefIn()` allows over the body's reach, from its height range
and steepest slope, bounds how far each shape's corners can swing out, so
the body's stance on the ground (five height reads) is never worked out for a
probe the broad phase clears. The relief is read through a lattice of 4 m
cells per space, each cell's bounds for each reach made the first time it's
read and kept. A probe whose every disc clears that by more than 2 cm is clear
of the world, with no Jolt query. Anything nearer has its stance worked out
and is tried once more, its discs grown only by how far that stance really
tilts it; only what still doesn't clear gets the exact check. So the answers are the exact
check's by construction (a bound, never a guess), the grid is static (kept per
world while the world lives, shared by every space made over it), and only
poses near something cost a Jolt query. `Options::broadPhase = false` turns it
off for fits and hits (tests compare the two).

The room a way keeps is read from the other kind, the **Voronoi field**
(`Kind::Room`), made of the colliders in the rig's height band only:
`prepareClearance(boxes)` finds or makes each world's field for that band
(kept per world, band and ground while the world lives, as the broad
phase's is: the colliders' heights are over the space's ground, so a space
over a new ground, named by a new `Options::groundKey`, gets fields of its
own, and spaces over the same ground share them), and `clearance(band,
point)` reads it. Its tiles are laid out as the broad phase's, but each cell holds
which footprint is nearest its middle, which two footprints lie either side of
its nearest Voronoi edge and how far that edge is (16 bytes a cell, 64 KB a
tile; a tile with no collider within 12 m is never made). A read takes the
point's cell and measures the point's distance to those footprints exactly:
`d_O` is the nearest's, and `d_V` half the difference of the distances to the
two either side, exact on the line between them, so the middle of a gap is
found to the millimetre, not to the cell. Away from the edge, the grid's
distance to it bounds `d_V` too, and the larger of the two is taken.

The edges are the grid's integer medial axis (Hesselink and Roerdink): two
neighbouring free cells whose nearest solid cells are more than 1.5 m apart
have an edge between them. That is how obstacles are told apart, the hard part
of a Voronoi field. Labelling each collider as its own obstacle would put
edges between a fence's own boards; labelling each connected group of
colliders as one would leave none down the middle of a gateway in a fence
that closes round on itself. Telling them apart by distance does both: solids
that touch or nearly touch (a fence's boards, its posts and rails) are one
obstacle where they meet, and the posts of any opening wider than 1.5 m have
an edge down its middle. The tile is made from its own window (the tile and
12 m round it), and an edge is only marked where that window holds every
solid nearer than its border, so tiles agree where they meet.

`BoxSpace` answers it from its own Voronoi field of its solids in the band
(made the first time a band is asked for and kept), `CollisionSpace` from
each world's, and `SpaceWithSolids` from its base's and, exactly, its own few
solids' (those of one id one solid: an agent's body and what it tows), each
pair together by `nav::nearerOf()`: the nearer one's `d_O`, its `d_V` no more
than half the difference of the two `d_O`s (the line midway between them).
Nothing is copied and nothing is allocated per read. A Space of a game's own
that doesn't answer it (the default band is none, its clearance infinite) has
no room kept in it; one that wraps another forwards both.

### What a plan keeps in memory

A plan allocates almost nothing once the worker running it has planned a few
times. The search's working memory is a `SearchScratch` (`searchScratch.h`):
its poses grown, the open heap's storage, the best-cost table and the shots'
words. Each window's search borrows one from its thread's spares
(`ThreadSpares`, one kept a thread) and gives it back
cleared, keeping its room; one grown past 16 MB is freed instead, so a single
huge search doesn't hold its memory for good. A `Motions` borrows the buffers
it walks a way with the same way, so `touchesAlong()`, which a game's
look-ahead may call every frame, allocates nothing per call either.

The tables keyed by a pose's grid cell and heading bin are flat open-addressing
hash maps (`FlatHashMap`, robin-hood placement), cleared in constant time
between searches. Nothing in the search walks a table in its own order, so the
ways found don't depend on where an entry lies. The coarse route's reached
cells are such a table too, kept by its thread, not an array over the whole
grid: a town's grid is tens of millions of cells and a route reaches few of
them. A table grown past 16 MB is freed after its search. The distance fields
under the coarse graph and the clearance fields work in their thread's
buffers. `Steering::paths()` hands each word to a `FunctionRef`, a callable
it borrows, never copies.

### Where planning time goes

Every plan's `PlanStats` says where its time went (diagnostics only, never a
limit): the coarse routes, the drivable curves (`curvesMs`, and how many
`stretches`), the windows searched (`windows`, growths included, the poses
they grew, their heuristics and shots, and their own work: `growMs`
growing primitives, checks and prices among it, and `lookupMs` reading
nodes' heuristics, each sampled one call in 8), the free-space tables got
(`tableMs`, off `ms`), the reroutes, the smoother, the final
check, the speed profile, and its collision queries (`nav::checkStats()`, per
thread: answered exactly, settled by the broad phase, their milliseconds), the
cost layer's prices (asked, milliseconds) and the room's (`roomReads`, the
clearances read, and `roomMs`). Each `planNow()` is a CPU timing scope
(`nav/plan (workers)`), each window search one inside it (`nav/plan window`).

The steering words are handed out as they're laid
(`Steering::paths(from, to, words, each)`, nothing allocated per word) and
a search's shots take them laid out flat (`Motions::wordsInto()`, a
`WordList`): the same words in the same order as `paths()` and `words()`.

The window search's guide is weighted (`Tunables::epsilon`) and its free-space
table holds no solids, so it orders the search; the way taken is the first
found, never proven the quickest.

`plannerBenchTests` is the planner's benchmark: a fixed set of turns at the
ends of rows in a fenced area, trips about a yard of plain boxes, and trips
about a yard of engine colliders (a `CollisionSpace`: sheds, a fence of posts
and rails, trees, a roof over a bay, and parked vehicles in a world of their
own), each planned and timed (p50, p95 and slowest ms per kind), and each
way found and passing the way checks below, planned with no room kept. It
then plans them all again keeping the default room, each found and passing
the checks again, and prints their poses grown, times and room reads. Given a folder of a game's
route dumps in `SFS_ROUTE_REPLAY`, a route corpus, it plans each of those again
too, sorted into sets: `towing` (a trailer), `turn` (tight work that keeps no
room), `yard` (within 40 m of its nearest goal) and `trip` (the rest). Each set
gets its p50 and p95 ms and poses grown, and each dump a line with its state,
seconds, cusps, metres backing, poses and checks beside what the game's own
plan came to (its state and poses), so two builds' lines can be compared dump
by dump. A dump with a goal region can't be replayed and is counted apart. The
times are over the replay's plain space, so they compare one build with
another, not with the game's:

```sh
SFS_ROUTE_REPLAY=/tmp/routes ./plannerBenchTests   # the corpus, timed by set
SFS_BENCH_CASE=12 ./plannerBenchTests              # case 12 alone
SFS_BENCH_SKIP=4,11 ./plannerBenchTests            # all but cases 4 and 11
```

Run it in a Release build for times that mean anything.

### The way checks

`wayCheckTests` judges ways against the rules a driver's way should keep,
each check a verdict (pass, fail, or unknown where it can't say) naming the
check, where along the way it fails and why:

| Check | Judges |
|---|---|
| S-COL | No touch along the whole way, by the final check (`touchesAlong`) |
| S-HITCH | The hitch angle within its gear's limit at every point, and the goal's at the end |
| S-REV | A way that backs up where going forward only takes no more than `Options::forwardLoss` (10%) longer is a fail (the check plans it forward only); backing that saves more than that, or where there's no way forward, passes |
| S-WHEEL | The curvature continuous within a gear; full lock only in a turn round, a manoeuvre, or where a plan 1.25 times as wide is slower |
| S-PROOF | Found, or blocked with its proof and its blockers; anything else (out of budget) is a fail |
| S-OPT | A witness way (an earlier build's, a forward-only or a gentler plan) that is clear, arrives as asked and prices more than the bound below the way found is a search bug |
| S-GAP | The gate suite: a pen whose one gap is the rig's width and a few cm each side, turned 0 to 90 degrees in 5 degree steps, reached from ahead and from the side, each found through |

The same checks are the planner bench's assertions. Over a route corpus
(`SFS_ROUTE_REPLAY`) each dump is planned again and checked, and a dump that
holds its way (the dump's `segments`) has that way checked too:

```sh
./wayCheckTests                                            # its own tests and the gate suite
SFS_ROUTE_REPLAY=/tmp/routes SFS_WAY_CHECK_OUT=/tmp/checks ./wayCheckTests
SFS_WAY_CHECK_WITNESS=/tmp/checks-before SFS_ROUTE_REPLAY=/tmp/routes ./wayCheckTests
```

`SFS_WAY_CHECK_PARTS` picks the parts (`self`, `gates`, `corpus`,
`corpus-gates`: the gate suite for every rig in the corpus).
`SFS_WAY_CHECK_OUT` writes a line of JSON per way (`verdicts-<label>.jsonl`),
its way and the plans it was checked against (`ways-<label>.jsonl`) and the
gate cases (`gates-<label>.jsonl`), with `SFS_WAY_CHECK_LABEL` naming the
corpus. `SFS_WAY_CHECK_WITNESS` names a folder of an earlier run's ways files:
each is a witness for the optimal check of the same dump, re-priced under
today's model. `SFS_WAY_CHECK_SHARD=<i>/<n>` takes every n-th dump from the
i-th, so several processes share a corpus; `SFS_WAY_CHECK_SECONDS` stops a plan
after that many real seconds (600) and `SFS_WAY_CHECK_EPSILON` is the bound
the optimal check holds the search to (1).

## The scene's planning state

Nothing the navigation keeps between plans is process-wide: it's the scene's
`nav::PlanningState`, made and owned by its `NavigationSystem`
(`planningState()`, and the facility's `navigation().planningState()`), handed
to every plan in its `World` and `PlanRequest::state`. It holds the agent
kinds by name; the clearance fields and prepared probes kept over the frozen
colliders (`fields()`, which a `CollisionSpace` takes in
`Options::fields`, so every space made over the same worlds shares them); and
each kind's own part, made the first time it's asked for: the vehicle kind's
searches by name, the searches left at their budget caps per requester, the
steering's turn tables and the 2D heuristics of plans over the same space and
cost for the same vehicle. Two scenes, or two tests, share nothing, and what
a plan finds never depends on what another scene planned. What's kept for
later plans is let go by the step count: the system calls `forget(step)` each
update, and a kept search past `Settings::keptSteps` is never gone on with.
A game's own plans hand the state to their requests, with their `requester`
and `step`, to share it:

```cpp
nav::vehicle::PlanRequest q = ...;
q.state = navigation().planningState();
q.requester = vehicle.getId();
q.step = time().step();
```

A request with none plans alone: the built-in search, nothing kept, its
tables and heuristics made for it.

## What each agent keeps

Everything the navigation knows about one agent is on its entity, as two
hidden runtime components the system adds with `NavAgentComponent` and that
go when it does: `NavAgentState`, the fleet's (its path and follower, what
it's asked for, its plans in flight, its counters and status), and
`NavTrafficState`, traffic's (its claim this frame, its schedule, what it
holds and up to where it's reserved). The fleet and traffic keep only what's
about no one agent: the zones, the deadlocks in hand (a deadlock is several
agents' together), scratch lists reused each frame, and their settings. They
walk their agents in entity order through the registry, so the order agents
are added in never changes what happens. What the game owns about an agent,
its `priority` and `speedCap`, is read off `NavAgentComponent` live, never
copied; a pair that keep their own spacing is a `NavPairedWith` relationship.
A game reads the state through the facility (`navigation().state()`,
`schedule()`, `counters()`), never off the components, which are the
engine's to write.

The fleet's code is split by concern: `fleet.cpp` (the agents, orders and
what's read about them), `fleetPlanning.cpp` (asking for, taking and
growing plans), `fleetClaims.cpp` (each frame's claims and zones),
`fleetDrive.cpp` (driving each agent on by its schedule) and
`fleetDeadlocks.cpp` (the wait-for graph and breaking it).

## Adding a kind or a search

Agent kinds come from a registry in the scene's planning state:
`navigation().planningState()->kinds().add("walker", kind)` with an
`nav::AgentKind` (how it plans, follows and takes up room) adds one without
touching the system. A kind adds its boxes on the ground at a pose to a list
the caller keeps, `footprintInto()`, so the fleet's claims each frame
allocate nothing; `footprint()` returns them in a list of their own for an
answer that's kept. Each kind's path search is swappable the same way: the
vehicle kind's are `nav::vehicle::searches(state)`, a `NamedRegistry` of
factories a request's `search` names, with `"hybridAStar"` built in besides
them; a search meets `nav::SearchBase`'s contract (node budgets, continuing where
it stopped, and never claiming "no way" it can't prove: a sampling search
answers Unknown, never Exhausted).

| Folder | What |
| --- | --- |
| `engine/runtime/navigation/` | shared by every kind: `Space` (what's solid), `CollisionSpace` (from engine colliders), `CostLayer`, `CoarseGraph`, `LaneGraph`, the search contract, `Traffic`, `Fleet` (the agents together), `AgentKind` |
| `engine/runtime/navigation/vehicle/` | the vehicle kind: model, steering, hybrid A\*, smoother, speed profile, follower, planner, lane trips |
| `engine/runtime/systems/navigationSystem.h` | the System |

The shared folder never includes the vehicle one.

## References

- D. Dolgov, S. Thrun, M. Montemerlo, J. Diebel, *Path Planning for
  Autonomous Vehicles in Unknown Semi-structured Environments*, IJRR 2010
  (hybrid A\*, and its Voronoi field: the room term).
- S. Macenski, M. Booker, J. Wallace, T. Fischer, *Open-Source, Cost-Aware
  Kinematically Feasible Planning for Mobile and Surface Robotics*, 2024
  (Nav2's Smac planners: the cost penalty on inflated obstacle costs).
- J. A. Reeds, L. A. Shepp, *Optimal paths for a car that goes both forwards
  and backwards*, Pacific J. Math. 1990 (the steering's word families).
- T. Fraichard, A. Scheuer, *From Reeds and Shepp's to continuous-curvature
  paths*, IEEE T-RO 2004.
- I. Pohl, *Heuristic search viewed as path finding in a graph*, Artificial
  Intelligence 1, 1970 (weighted A\*, the window search's `epsilon`).
- Nav2 Smac Planner (S. Macenski et al.): its obstacle heuristic, and the
  most of it and the distance heuristic as the guide.
- H. Banzhaf, N. Berinpanathan, D. Nienhüser, J. M. Zöllner, *From G² to G³
  continuity: continuous curvature rate steering functions for sampling-based
  nonholonomic motion planning*, IV 2018 / *Hybrid curvature steer*, 2017.
- M. Erdmann, T. Lozano-Perez, *On Multiple Moving Objects*, Algorithmica
  1987 (prioritised planning).
- D. Silver, *Cooperative Pathfinding*, AIIDE 2005 (space-time reservations).
- K. Kant, S. W. Zucker, *Toward Efficient Trajectory Planning: The
  Path-Velocity Decomposition*, IJRR 1986 (paths planned round the statics,
  traffic choosing only the speed along them).
