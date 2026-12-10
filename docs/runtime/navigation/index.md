# Navigation (AI agents)

`NavigationSystem` plans and drives AI agents round a 3D scene: a car going
to the shed, a truck fetching a trailer, several machines meeting in a yard.
You tell an agent where to go; it finds the way round the scene's colliders on
the [planning scheduler](scheduler.md) (one worker pool, deadline first), drives it, and keeps out of the others' way by priority when they meet. Only
vehicles are built so far; the code leaves room for walkers later.

> **Library candidate.** The vehicle stack (`navigation/vehicle/`, towed rigs, fleet, traffic, lanes) is more than a
> general engine ships in its core: it is to become an opt-in library once SFS has them. Until then, keep it general
> and self-contained (nothing game-specific, no new ties from core code into it) so it can move out cleanly.

It's the standard textbook stack, so nothing in it is specific to one game:

1. a **coarse graph** of the open ground (gateways, aisles) finds the way
   round at a glance. It sets the area the fine search starts in: the box round
   the start and goals with `PlanRequest::margin` round it, grown to hold the
   graph's way with `corridorWidth` either side, so a pen whose only gate is
   far off is searched with its gate from the start, never widened round
   after a failed search. A way that keeps within the margin less
   `corridorWidth` of the box leaves the area as the box alone, so a trip
   that never strays far is searched round its ends only. It picks the
   corridor for a long trip too (`PlanRequest::corridorFrom`: a trip whose way by the graph is longer than
   that keeps its search within `corridorWidth` of that way; it's the way's
   length that counts, never the distance as the crow flies, so a short hop
   over a wall the way round is long for is a long trip). A game's own edges,
   its worn tracks, are cheaper to route along
   (`navigation().setCoarseEdges()`, put on the graph on the scheduler by
   `CoarseGraph::withEdges()`, which shares the clearance grid and prices
   again only the cells round the edges that came or went). Along roads, a game's own **lane graph** does
   ([lane graphs](lanes.md): a graph search over the lanes, hybrid A\* only
   for the short windows getting on, round corners and off);
2. a **hybrid A\*** search (Dolgov et al. 2010) finds a drivable way along it,
   its moves continuous-curvature turns (Fraichard & Scheuer 2004; Banzhaf et
   al. 2017), costed in **seconds** (backing up and stopping to change gear
   cost extra), so a three-point turn and a wide turn round are compared by how
   long each takes (never a ring, below). Its heuristic is the largest of: a plain 2D Dijkstra map round the
   solids (Dolgov's holonomic-with-obstacles heuristic); the exact
   continuous-curvature length to the goal ignoring obstacles, within four
   turning radii of it (the non-holonomic-without-obstacles one); and a
   **heading-aware map** that has both at once: hybrid A\* run backwards from
   the goal as a Dijkstra over coarse bins (1 m x 16 directions x gear), with
   the rig's own motions (short straights and arcs, forward and, if it may,
   backing with a cusp's cost at each change). Its arcs turn as the search's
   own turns do on average (each goes in and out of lock, so a run of them
   turns wider than full lock), not held at full lock. Each move keeps the
   reference point off the solids and off ground the cost layer bars to it,
   the body (discs of its inscribed radius along it) off the solids, and,
   where each move starts, the rig's whole outline (its corners) off them,
   asking the cost layer about the pose where the outline is over barred
   ground (a body kept off a flowerbed). A trailer's outline is checked too, once
   the move is as far from the goal as the trailer reaches back (nearer, its
   angle is whatever the way in made it), swung to the angle one arc leaves
   it at. So a rig facing away from the goal knows it has turning to do *and
   that turning round takes room, its trailer's too*: with no room near the
   goal it is priced the way round. That map is made on a helper thread from the moment the
   search starts (it needs nothing the search does; one helper at a time
   across all plans, since the planning pool already takes all but two of
   the machine's threads: a search that gets none makes its own when it needs
   it) and taken once the search has grown 300 poses, so the search seldom
   stands waiting for it (an easy way never waits; it's given up then; till it's taken a cheap map
   over cells x 8 directions that charges for turning in place stands in:
   the same map either way, so the same search),
   and it runs till the start is reached facing its way, then a little past
   (a bin not reached is at least that far; if the start is never reached,
   it has searched the whole area). If it never gets near the start and runs
   into the edge of the area searched, the way is likely outside that area:
   the search stops at once and the planner widens the area, instead of
   flooding the small one. Where a pose is further from anything solid (or
   ground barred to the body) than its outline's circle reaches, the outline
   isn't looked at point by point (a distance map built with the raster):
   the same answer, open ground passed at a glance; likewise each move's discs
   are looked at one by one only where something they can't be on (a solid
   cell, ground barred to the reference point, the raster's edge) is within
   the move's reach of where it starts (a second distance map). Its moves are
   worked out once per plan,
   and its bins are coarser (1 m, 10 degrees) where nothing solid is near. It
   first tries a plain shot to the goal; then the heuristic maps (and the
   cost layer's raster) are built only if the search must go on, so a plain
   way costs neither. Close to a goal it also shoots to the goal's lined-up
   pose two turning radii out (behind it to drive in, ahead of it to back in)
   and straight in from there, as a driver parks in a bay. Every way is
   priced by **the time it takes** (`VehicleModel::speedAt()`: the gear's top
   speed, slow for a tight curve or a fast-turning wheel, the same function
   the speed profile uses; the time lost pulling away, braking to a stand
   and at every change of direction, `cuspSeconds()`; backing up at
   `reverseSpeed`). Every way from a stand pays its pulling away, one rule
   (`Motions::startOn()`): the search's own moves from its start as much as
   its shots and the smoother's walks. The planner prices what the driver
   does: pulling away costs the time the speed profile loses reaching the
   first motion's own speed (`VehicleModel::pullAwaySeconds()`, at the rate
   the profile pulls away at, `speedPullingAway()`), so a way that starts on
   a tight turn pays less than one that starts straight, as the vehicle
   driving it gets up to less speed. A plan that starts on the move (a
   window of a longer trip) says so with `PlanRequest::startSpeed` (m/s,
   backing below 0): rolling on in that gear it pays only what's left of
   pulling away to that speed, nothing if it's going at least that fast;
   the other way, it pays a change of direction (`reverseSeconds()`), and
   every point's time is shifted by it. Its speed profile starts at that
   speed too. A shot that gets there is not taken at once: it is the
   way found so far, and the search goes on while any open pose could still
   beat it (its time so far plus the unweighted heuristic), so a loop is
   driven only when it really is quicker than backing up a little. Once a
   way is found, a shot that can't beat it even at its least time
   (`Motions::leastTime()`: each segment at its fastest anywhere along it,
   on the cheapest ground) is neither walked nor checked: the same offers,
   by construction. There is no turn-angle cap and no reverse surcharge;
3. a **smoother** shortens it with the same turns, so the wheel never snaps;
4. a **speed profile** slows for tight curves and stops at gear changes;
5. a **follower** drives the path exactly, the agent's pose its path's at the
   distance it has come. It brakes at the same derived rate its speed profile
   was priced with, so it stands exactly on each stop. A stop named nearer
   than its brakes can reach (another agent's body found late on its way) is
   never driven past: it stands there at once and counts as a hard stop
   (`Fleet::counters(id).hardStops`, the fastest in `hardestStop`). Nothing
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
car's body, 1 for a mounted tool as wide as it's long, 5 for a trailer),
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
is weighted already, `Tunables::searchWeight`). With room 0 nothing about it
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
| `VehicleComponent` (kind `"vehicle"`) | its model: an `AssetRef<sfs::VehicleSpec>` (a `.asset` shared by every machine of the model) |
| `BoxCollider3DComponent`s (on it or entities below it) | its shape: the planner checks these exact boxes, heights included |
| `RigidBody3DComponent`, `kinematic` on | so physics sees it move (turn on `touchStatic` to hear what it touches) |

A vehicle agent with no `VehicleComponent`, or one whose spec is unset or
can't be read, is left out with an error in the log.

`NavAgentComponent`'s fields (navigation only, no vehicle numbers):

| Field | Meaning |
| --- | --- |
| `kind` | the agent kind: `"vehicle"` |
| `search` | the path search, by name: `"hybridAStar"` |
| `effort` | driving style, a behaviour cap: the share of what its engine, brakes and grip allow that it uses (1: flat out; 0.25: gentle) |
| `layers` | which collider layers it collides with |
| `priority` | rank in traffic: higher reserves its way first (a working machine) |

### VehicleSpec: properties, never outcomes

`sfs::VehicleSpec` (a scriptable object) holds what a vehicle model IS:

| Field | Meaning |
| --- | --- |
| `wheelbase`, `maxSteerAngle`, `steerRate` | m; degrees the steered wheels turn at most; degrees a second they turn |
| `topSpeed`, `roadSpeed`, `reverseSpeed` | m/s: what its gearing gives, what it travels at between jobs, backing up |
| `power`, `mass`, `brakeForce` | kW at the wheels, kg empty, kN its brakes hold back |
| `shuttleSeconds` | driving: how long it stands at a change between forward and reverse (default 0.5 s; the wheel goes on turning as it moves off) |
| `axle` | the middle of its fixed (rear) axle in the model's frame: the point it turns about. It faces +X |
| `mayReverse` | whether it can back up at all |

How it moves is derived from those, per agent, and derived again whenever
what it depends on changes:

| Outcome | From |
| --- | --- |
| tightest turn | `wheelbase / tan(maxSteerAngle)` |
| speeding up | power over the whole rig's mass (`2 P / (m v)` averaged to road speed), no more than the grip on its own weight allows |
| braking | `brakeForce` over the whole rig's mass, no more than the grip allows (the follower brakes and pulls away at these derived rates too) |
| cornering | grip x g |
| each of them | x `effort` |

The rig (`nav::vehicle::Rig`) comes from the game's
`navigation().setRigProvider(fn(entity) -> Rig)`, asked every update: the mass it moves
besides its own (what it tows and carries: a truck towing a full trailer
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
`applySpec(spec, rig)` and the same provider function, so the plan is priced
with exactly the accel, brake, cornering and turning circle the follower
drives by. Values go in unrounded (a changed load re-derives the spec).

**One stopping distance.** `Follower::stoppingDistance(v, brake, dt)`
(`v dt + v^2 / 2b`, and `stopSpeed()` its inverse) is what the follower
stands by; a game's look-ahead or hand-over reach calls it with the agent's
spec brake rather than its own formula.

A game extends the spec with its own kinds of machine, and a VehicleComponent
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

The system reads them at its update, and the speed cap again before every
order that plans (`setPath`, `requestGoal`, `planAhead`, `planNow`), so a cap
written just before one counts; `solid()` judges by the cap on the component
now, changing nothing (main thread only):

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
thing reads that angle (`Fleet::hitch()`) rather than swinging its own
copy (`navigation().hitchAngle(agent)`). While nothing moves the agent, the
system takes the angle the towed thing was left at (`Fleet::setHitch()`).

A mounted part (`rigid = true`: a front blade, a forklift's mast) joins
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
the body bouncing. A game's own planners measure mounted tools with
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
search's shots and lined-up approaches, the smoother's last shortcut and the
heading-aware map (seeded only in that gear at the goal) all keep to it; the
speed profile and follower need nothing new (a cusp, then backing to a stand).

```cpp
sfs::nav::AgentGoal spot{.hitch = 0.0f, .pose = {{-8.2f, 32.0f}, 3.14159f}};
spot.arriveGear = -1; // reversed in, its trailer straight behind
navigation().requestGoal(semi, spot);
```

The system tells how its agents are getting on with
`sfs::nav::AgentEvent` (`engine/runtime/navigation/agentEvent.h`), an
[event](../../core/events/index.md) about one agent, sent with its entity as
it happens during the system's update. Its `what` is the fleet's
`nav::Fleet::Event`: its `kind`, the `request` it's about and the
`blockers`; its `other` is the other agent's entity (invalid when it names
none), to ask the navigation about (`navigation().pose(news.other)`). A
system that wants it makes a consumer in `create()`:

```cpp
class TaxiSystem : public sfs::System
{
protected:
  void create() override { m_agents = consumer<sfs::nav::AgentEvent>(); }

  void update(double) override
  {
    for (auto [taxi, news] : m_agents.read())
      if (news.what.kind == sfs::nav::Fleet::Event::Kind::Arrived)
        dropOff(taxi);
  }

private:
  sfs::EventConsumer<sfs::nav::AgentEvent> m_agents;
};
```

A system after NavigationSystem in the update order hears it the same step,
one before it the next.

| `what.kind` | When |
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

**No "no way" from a time limit.** Searches are budgeted in nodes, never the
clock, so the answer is the same on a fast or a busy machine. Out of budget the
search goes on with twice the budget; the agent stands (`Planning`) till the
finished plan is in: the clear way so far is never driven (a partial leg). A
search that ends short of its goal at its cap is asked again with a bigger
cap, up to `Fleet::Settings::mostCapScale` (8) times the first. A request named by `PlanRequest::resumeKey` keeps its search when it
ends at its cap, and the same request asked again with that key and a bigger
cap goes on growing it where it stopped, the textbook incremental search,
rather than starting over: the answer is the one a single search with the
bigger cap gives, for only the poses past the old cap. The key vouches for
the space, cost and coarse graph, so whoever sets it gives a new one when
they change; the rest of the request is compared, and one that differs
starts over. Only the latest two are kept, for a minute. It only reports `Blocked` when every reachable pose was tried, or at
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

A goal in a pocket (clear to stand on, but hemmed in so no way leads to it) is
proven from its own side: when the search from the start hasn't found a way in
its first budget, a search from each goal back to the start runs once with that
same budget, the poses it grows counted against the plan's budget. A rig that
may reverse and tows nothing moves the same either way, so if that search
grows every pose it can reach without meeting the edge of its area, the
planner reports `Blocked` without flooding the whole map from the start. The
search's own motions are a set of fixed curves, so a stand only a curve
between them comes into could look hemmed in to them; the search from the
goal therefore also shoots, from where it stands, the analytic words, which
follow any curve, to a ring of poses round it (two and four turning radii
out, every 30 degrees, facing straight away from the goal or back at it, and
turned 45 degrees either side of those), and to the poses the search from the
start reached within four turning radii of it, the nearest 64
(`ISearch::reachedNear()`): any of those the search from the start might yet
have shot into the stand from. That makes the proof much stronger but not
complete: a stand that only a word from a pose neither on the ring nor
reached yet comes into can still be proven hemmed in. A goal so hemmed in
that nothing leaves it proves nothing: the search from the start goes on. A
plan's searches share their 2D heuristic's work: the rasters of what's solid
and of the cost layer are made once per area (the search from the goal reuses
the start's), the heuristic itself once per area, goals and corridor, and
nothing is kept across plans. A `Blocked` result tells the two apart: hemmed
in at the start, it lists the `blockers`; a goal proven from its side lists
none.

Every planner call builds its rig's steering (`Steering`, one per curvature
level). The table of elementary turns each one needs is computed once per
curvature and curvature rate and shared by every later call (it costs
milliseconds), so a stand check or a short plan doesn't pay for it again.

## Ground costs and traffic

A game says what ground costs with `setCostLayer(name, layer)`: a
`nav::CostLayer` gives a factor on time for a pose (1 ordinary ground, a worn
track 0.85, infinity for never, e.g. a vehicle's body over a flowerbed) and
where nothing may stop (`noWait`: gateways). Layers multiply.
`setPriorityProvider` overrides each agent's priority.

The colliders' heights are measured over the ground `setGround(height)`
gives, level at 0 until it's set. A game whose ground changes in play, worn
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
   order. A game sets priorities from a named table of tasks (a working
   loader above the truck it fills, above other work, above
   travelling); the rank of a pair never flips while their tasks stand.
2. **Reservations.** Each frame, in rank order, each moving agent reserves
   the ground its body sweeps along its path, every `claimEvery` metres for
   `claimSeconds`, each sample in the time window its speed profile has it
   there; its body includes all its boxes (front blade, trailer) and its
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
   driver at a single-track gateway lets the machine with right of way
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
   failed, or a speed cap of 0: `Claim::cantMoveOff`) leaves the one in the
   narrow place to move off instead, at once rather than after the deadlock
   breaker.
5. **Static obstacles.** An agent with nothing to do (no path, or at its
   end, and no plan on the way), one stood `parkedAfter` not for traffic (a
   stop its game made: a speed cap of 0), and a stuck one are
   `Fleet::solid()`, the one test: a static solid in every plan
   (`Fleet::planWorld()`, a game's planner worlds), never waited on. A path
   into one is planned round it at once (`Why::Solid`; a game's path handed
   back with `NeedsPlan`), standing short of it meanwhile. A game's way
   handed back that comes back the same (end, heading, length) for the same
   obstacle isn't handed back again: planned again, it would come back the
   same; the agent stands short of it, logged once, till it moves. One whose
   game is planning its next path (`navigation().setPlanning()`) is about to
   move, so it's never a solid meanwhile: two machines side by side, each
   planning its way off with the other a solid in its plan, would search on
   for ever.

6. **Easing off.** Where a lower agent's stop is short of a crossing the
   higher one will have cleared in time (it is moving, won't stand there,
   and its timed reservation over the crossing ends), the lower one eases
   off to arrive at its stop just as the crossing clears
   (`Schedule::easeTo`, a speed cap through its own speed profile and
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
   yard: one backs off to somewhere actually clear and lets the other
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

Whatever its rank, nobody drives on into another's body (`Why::Body`),
except out of one it stands touching: an agent standing still in a touch
with one standing still too, whose way started in that touch
(`Traffic::Claim::start`), drives its way out of it (the first
`vehicle::ESCAPE_REACH`, 3 m, from where its way starts aren't held by that
body: the planner's own let-off, the way planned out of the touch), never
further into it. A way that only came into a touch (stood at once there) is
held by it like any body; a standing body, or one not moving, is kept the
planners' own gap away (`vehicle::Tunables::gap`, 2 cm): a wait spot planned
past it at that gap is never stood short of. A higher agent standing short of
a lower one's body reserves only up to there, so a lower one already crossing
in front of it carries on through rather than stopping in front of it.

`Traffic::scheduleOf(id)` says what an agent does this frame and why: `Why`
(None, Reserved, Zone, Body, Solid), where it stands (`stopAt`), for whom
(`by`), whether it's `inTheWay` and what it eases off to (`easeTo`). A game's
stuck log can print it.

```cpp
fleet.add(2, spec, parkedPose);  // nothing to do: fleet.solid(2) is true
fleet.requestGoal(1, goal);      // planned round it, no waiting on it
fleet.setPriority(3, 4);         // a working loader: everyone keeps out
```

`cooperate(a, b, true)` exempts a pair that keep their own spacing (a truck
running beside the loader filling it).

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
  check (its boxes plus `Tunables::gap`, a pose every `Tunables::exactStep`,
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
- `nav::vehicle::drivenSteps(poses, along, gears)` is THE form a way is
  checked in: from each point to the next, the curvature that turns it from
  one heading to the next over the step, in the later point's gear (a cusp,
  the same point twice, no step). The planner's final check walks a path's
  own samples so (`drivenSteps(path)`), a lane trip checks a stretch's poses
  so, and a game checks the points it was handed (its route, its look-ahead)
  so: one way, one answer, however it was laid. (Walked as its segments a step
  apart, the poses and a trailer's angle, integrated over other steps, land a
  little elsewhere: a way backing a trailer past a tree by a hair came out
  clear for the planner and touching for the game's look-ahead, planned and
  refused again for ever.)
- A game's bespoke manoeuvres (turns at the end of a row, going round what
  stands on a pass) are planned with `planNow()` too, with their own
  `CostLayer` (stay in the turning area, keep near the pass's line) and a small
  first `nodeBudget`: a shot (a U-turn, a bulb turn, a three-point turn) where
  one's clear, else the search. Plan and drive the same request and both get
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

While it's driven by hand it's solid to every other agent (`Fleet::solid()`):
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
plan `planNow()` makes is written there as `route-<n>.json`, the first 500 of
a run; a folder that can't be made or written, or a dump that fails for any
reason but the JSON itself, is warned of once, and nothing more is dumped
that run. Dumping never stops a plan. A dump holds the whole request (the
vehicle, its tunables, the start, the goals, the corridor and the rest), the
world it saw (`Space::outlines()`: each solid's outline, height band and id;
a cost layer's factor at the middle of each of the heuristic's cells, facing
heading 0, its `raster()` over the same cells and its `floor()`) and what it
found. The cells cover the area the plan's first search covers before any
coarse graph's way is laid: `searchArea(request, {}, request.margin)`.
`nav::vehicle::routeRequest(json)` makes the request again, its world a
`BoxSpace`, to plan it again in a test or a tool: a `std::optional`, empty
with a warning for a dump that can't be read or whose request had a goal
region. `routeJson(request, result)` writes one. The planner tests replay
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
changes within a cell is replayed as near as that. Outside the captured
cells the replay prices ordinary ground, factor 1, so a plan that strayed
past them, along its coarse graph's way or once its area was widened, is
replayed only as near as that. The replayed `floor()` is the captured one
capped at 1, as the ordinary ground outside the cells is factor 1. A goal
region (`goalTest`), a coarse graph, a cancel flag and the cost layer's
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
middles; for a world of a few (parked machines), the footprints themselves,
exactly. Each probe shape is covered by a few circles
along its length (each round its stretch of the shape as it stands, tilted on
the ground: the reach over the ground of that stretch and the other two half
axes, so a long box beside a fence isn't taken as near it all along); a probe
whose every circle clears that by more than 2 cm is clear of the world, with
no Jolt query; anything nearer gets the exact check. So the answers are the exact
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

### Where planning time goes

Every plan's `PlanStats` says where its time went (diagnostics only, never a
limit): poses grown, the heuristic maps (and the heading-aware part), analytic
shots (and the steering words worked out for them), the near-goal words, the
smoother, the final exact check, the speed profile, and its collision queries
(`nav::checkStats()`, per thread: answered exactly, settled by the broad
phase, their milliseconds), the cost layer's prices (asked, milliseconds) and
the room's (`roomReads`, the clearances read, and `roomMs`).
Each `planNow()` is a CPU timing scope (`nav/plan (workers)`). It also says
how the search got to its way: how many ways it found (each quicker than the
last), the first one's time and the poses grown when it and the one taken
were found (`ways`, `firstSeconds`/`firstAt`, `bestSeconds`/`bestAt`).

The steering words are handed out as they're laid
(`Steering::paths(from, to, words, each)`, nothing allocated per word) and
a search's shots take them laid out flat (`Motions::wordsInto()`, a
`WordList`): the same words in the same order as `paths()` and `words()`.

`heuristicAt(request, poses)` (`vehicleSearch.h`) gives the built-in search's
heuristic parts at some poses. Only the 2D map is a true lower bound of the
time any way takes, with no room kept (a test checks it against found ways,
and its consistency, on random cases); keeping room, it may overstate down the
middle of a narrow gap. The turning map and the heading-aware map are guides that
can overstate: on that test's 12 ways the turning map was over the time left
at 30 of 928 points and the heading-aware map at 332 (up to 6x, in tight
spots). The search prunes by them all the same once it has grown its first
300 poses. Taking the heading-aware map as soon as a shot finds a way (tried:
end-of-row turns twice as fast) pruned better ways the 300 poses would have
found, and the coverage paths got worse, so it isn't done.

`plannerBenchTests` is the planner's benchmark: a fixed set of turns at the
ends of rows in a fenced area, trips about a yard of plain boxes, and trips
about a yard of engine colliders (a `CollisionSpace`: sheds, a fence of posts
and rails, trees, a roof over a bay, and parked vehicles in a world of their
own), each planned and timed (p50, p95 and slowest ms per kind), every way's
time, cusps and metres backing held to the ones recorded for the turns and
plain-box trips (`plannerBenchBefore.inc`): no worse, planned with no room
kept. It then plans
them all again keeping the default room, each found where it was before, and
prints their poses grown, times and room reads. Run it in a Release build for
times that mean anything.

## Adding a kind or a search

Agent kinds come from a registry: `nav::AgentKinds::add("walker", kind)` with
an `nav::AgentKind` (how it plans, follows and takes up room) adds one without
touching the system. A kind adds its boxes on the ground at a pose to a list
the caller keeps, `footprintInto()`, so the fleet's claims each frame
allocate nothing; `footprint()` returns them in a list of their own for an
answer that's kept. Each kind's path search is swappable the same way: the
vehicle kind's searches are `nav::vehicle::searches()`, `"hybridAStar"` built
in; a search meets `nav::SearchBase`'s contract (node budgets, continuing where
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
- T. Fraichard, A. Scheuer, *From Reeds and Shepp's to continuous-curvature
  paths*, IEEE T-RO 2004.
- H. Banzhaf, N. Berinpanathan, D. Nienhüser, J. M. Zöllner, *From G² to G³
  continuity: continuous curvature rate steering functions for sampling-based
  nonholonomic motion planning*, IV 2018 / *Hybrid curvature steer*, 2017.
- M. Erdmann, T. Lozano-Perez, *On Multiple Moving Objects*, Algorithmica
  1987 (prioritised planning).
- D. Silver, *Cooperative Pathfinding*, AIIDE 2005 (space-time reservations).
