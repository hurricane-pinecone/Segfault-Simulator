# Navigation internals

How `NavigationSystem` and the vehicle planner work. What they're for and how a
game uses them:
[Navigation (AI agents)](../../../../docs/runtime/navigation/index.md). That
page also describes the planner's two tiers and backing a trailer in.

The vehicle stack (`navigation/vehicle/`, towed rigs, fleet, traffic, lanes) is
a library candidate: it is more than a general engine ships in its core, and is
to become an opt-in library once SFS has them. Until then, keep it general and
self-contained (nothing game-specific, no new ties from core code into it) so it
can move out cleanly.

## Reading the colliders

Each collider becomes a `nav::Shape` (`shape.h`, 64 bytes, plain data): a box,
a sphere or a capsule placed in the world, with its height band over the
ground (`bottom` and `top`, metres above the ground at its centre), and the
entity and part it belongs to. The part is its collider's place in a fixed
order (box 0, sphere 1, capsule 2), so a check names exactly which shape it
touched. The one enumeration of an entity's colliders, their offsets and scale
applied, is `collision::forEachColliderShape()`
(`engine/runtime/collision/colliderShapes.h`): physics builds its bodies from
it, navigation its shapes (`nav::shapesOf()`, `obstacleShapes.h`) and an
agent's boxes.

The system keeps what it last read of each obstacle on the entity, in a
hidden `NavObstacleState` (its shapes, the hash of its colliders' fields and
its body's kind, and the version of its world transform it read them at). Each
update it compares those with the entity's now: a static wall never changes,
a kinematic door that swings shows a new transform version, an edited
collider a new hash. Only the changed ones are read again. A change of who is
whose part (a hitch, an unhitch, an agent switched off) marks those entities
too. The scan is a compare per obstacle, nothing allocated and nothing looked
up: each obstacle's transform, colliders and body are found once, and found
again only when an entity gains or loses one (`Registry::componentChanges()`),
as physics watches its bodies' parts.

The changes go to one job on the planning scheduler (`nav::Costmap::update()`),
which builds only the tiles they touch and publishes a new snapshot. Plans in
flight keep the snapshot they started with; plans started after it go by the
new one. The first costmap is built at the system's first update, before any
plan. The profiler counts `navigation/obstacles changed` each update
([profiling](../profiling/index.md)).

### What it holds

A `nav::CostmapSnapshot` (`costmap.h`) is immutable and read from any thread:

| Part | What |
| --- | --- |
| Ground layer | per 0.1 m cell, the distance to the nearest shape whose underside is below `CostmapSettings::overheadAbove` (2 m), in steps of 2.5 cm (`DISTANCE_STEP`) saturating at 6.375 m (`DISTANCE_MOST`), in tiles of 128 cells (12.8 m) |
| Overhead layer | the same for the shapes above that (a roof, a beam), with the lowest underside near each cell: only a vehicle taller than that underside meets it |
| Shape index | its shapes, sorted by entity and part, and per tile the ones whose footprints meet it |
| Changes | the areas the last few revisions changed, for `changedSince(revision, area)` |

Only tiles near a shape exist; every other cell reads as far. The distance
field is a Euclidean distance transform over which cells' middles lie in a
footprint (`nav::distanceField()`, Felzenszwalb and Huttenlocher), so a stored
distance can be up to half a cell's diagonal over the true one, twice over:
`clearance(point)` is the stored distance less `slack()`, a true lower bound
on how far the point is from every shape, and everything that must be safe
reads it. Costs read the stored `distance(point)` as it is. A tile an update
didn't touch is shared with the snapshot before, so a door swinging rebuilds a
dozen tiles, never the map.

## Cost layer cells

A `CostLayer` with cells of its own is filled 32 by 32 cells at a time as a
search first reads them, and the blocks are kept on the thread for its next plan
over the same layer. Each tile keeps the bounds of its barred cells, so only
cells within them are looked at.

## The one check

Every collision question goes through `nav::vehicle::RigCheck` (`rig.h`).

- **Broad phase.** One read of the clearance at the vehicle's middle against
  the circle round all its boxes settles a pose in the open (Nav2 Smac's
  circumscribed early-out). Otherwise each box is covered by discs down its
  middle, so close that their sides sag no more than 2 cm inside it (Ziegler
  and Stiller's disc cover), and each disc is compared with the clearance
  there (the overhead layer counted up to the vehicle's top), the overlay's exact distance. Only a disc that can't be cleared that way goes
  on.
- **Narrow phase.** The vehicle's boxes are stood on the ground at the pose,
  yawed and tilted as the ground lies under its wheels (`nav::stanceOf()`; under its corners for a body without any), grown along the ground by a 1 mm rounding tolerance (`nav::CONTACT_TOLERANCE`), and tested in 3D against each shape near
  them (`footprintCheck.h`): box against box by the separating-axis test on all
  15 axes, against a sphere or a capsule by the exact distance to its centre
  or middle line. Shapes that only meet are apart. A touch is named
  (`nav::Hit`: the entity, the part, a point on the ground).
- **Moving.** `clearBetween()` and `walk()` step a motion conservatively
  (Schwarzer, Saha and Latombe): from each pose checked, the next is as far on
  as the clearance there allows, divided by how fast the vehicle's furthest
  point moves per metre, so a motion in the open is one check and one past a
  fence is stepped finely. A trailer's angle on its hitch is integrated at
  every step by THE hitch model (`hitchStep()`), its boxes checked at its pose
  and its angle kept within its limits.

The broad phase never claims "clear" wrongly, and precision comes from the
exact test, never the grid, so a vehicle fits through any gap wider than itself by a little over 2 mm. The
tests' oracle (`nav::oracleHit()`) runs the same exact tests against every
shape with no broad phase.

### The search

**State and bins.** A node holds its continuous pose (x, y, heading) and,
towing, its trailer's angle on the hitch, integrated exactly along every
motion; bins are `Tunables::cell` (0.5 m) by `headingBin` (5 degrees) by
`hitchBin` (0.35 rad) when towing; a bin keeps its cheapest node and is
closed once grown, a node reaching it later dropped (Dolgov's continuous
state). A vehicle that turns tighter than two cells
searches at a quarter of its turning radius instead (never below 0.1 m), so
its motions don't each turn tens of degrees.

**Primitives** (Smac's motion table): per gear the vehicle may drive, a straight
and arcs left and right at full lock and at half lock (Smac's primitive
interpolation, so a path doesn't sit at full lock where a gentler turn does),
each as long as Smac's chord rule says: the fewest whole heading bins whose
chord is at least the square root of two cells. That is 5 motions forward, 10
with reversing. A vehicle in a forward-only mode (`VehicleMode::forwardOnly`)
or towing plans with the forward 5 (Dubins); otherwise both (Reeds-Shepp).

**Cost** is metres times penalties, never time (`RigCheck::stepCost()`):

```
step cost  = length x ground x (1 + costPenalty x inflation) x turn x gear
turn       = 1 + nonStraight x (|k| / kmax)^turnPower
gear       = 1 forward, reverseFactor backing
cusp       = cuspMetres, once per change of direction
```

For travel the turn's term grows with the cube of the lock (`turnPower` 3),
so the same angle turned
costs less the gentler it is taken: a bend at full lock costs `nonStraight`
(1) extra a metre, one at half lock an eighth of that over twice the length.
A turn of angle a at full lock pays a x minRadius in its turn term, at half
lock a quarter of that, so the gentler way is the cheaper one wherever it is
longer by less than three quarters of that: the line a driver takes, full
lock only where the room or the turn needs it (turning right round, the half
lock way's extra arc alone costs more). Both are authored per kind of
request, as `epsilon` is: a tight turn in a caller's keep-in region, such as
a turn at a row's end, prices turning by the radius's length alone
(`nonStraight` 0.3 at `turnPower` 1), so it takes the tightest turn that
fits, as a driver turning on a headland does.

The penalties are derived from the vehicle's properties at the speed it
manoeuvres at, `Tunables::turnSpeed` (v), by `nav::vehicle::searchCosts()`, so
a cost in metres is close to the time at that speed times v:
`reverseFactor` is the spec's `reversePenalty` times how much slower it backs
than it goes forward at v; `cuspMetres` is v times the shuttle, braking from
and pulling away to v and its `cuspPenalty`. `ground` is the cost layer's
factor (below). Time comes after, from the speed profile.

**Guide.** `h = epsilon x max(table x floor, obstacle)`, Smac's:

- the **distance table** (Smac's distance heuristic): the
  closed-form Dubins or Reeds-Shepp length (`nav::vehicle::dubinsLength()`,
  `reedsSheppLength()`) from each pose relative to the goal at the turning
  radius, over a square two times max(20 m, six radii) across, half of it
  stored as the other half is its mirror. Built once per turning radius,
  model, cell and bins as a job, kept in memory for every plan after it and on
  disk under `PlanningState::Settings::tableCache` (the navigation system's is
  the game's `.sfs/cache/navigation` folder), a file a table checked against
  what it's made from and its checksum. Getting it is off the plan's clock
  (`PlanStats::tableMs`). Beyond its square it gives 0. For a goal a
  trailer must come to at an angle (`Goal::hitch`), the table leads to where the straight run in to it starts,
  far enough out for the trailer to straighten, and only to the goals with a
  clear one, if any has: led to the goal itself, the search would try every
  angle beside it before going back out to line up;
- the **obstacle heuristic** (Smac's, built as Silver's
  Reverse Resumable A\*): a 2D Dijkstra from the goals toward the start over
  the costmap, at `Tunables::heuristicCell` (0.5 m), 8-connected, each step
  priced as the search prices one (its ground's least factor and the least
  inflation there: at the clearance the vehicle's inscribed disc round its
  reference point leaves, which its cover's nearest disc can't exceed, so
  the route down it keeps room off solids too), through every cell the
  vehicle's reference point may be
  on (clear by its inscribed half width, under no overhead shape lower than
  its top, ground not barred everywhere in it). It's lazy: a node's guide is
  its cell's settled cost, and an unsettled cell resumes the 2D search until
  it settles, so a long trip settles only the cells its way passes. An agent
  keeps its settled field for its next plan to the same goals over the same
  costmap revision and costs (`PlanRequest::heuristicKeep`, held by its
  `NavAgentState`: Smac's `cache_obstacle_heuristic`).

A goal test request (a region, "anywhere off that lane") has no goal to seed
either, so its guide is 0: those are short "get clear" plans.
`Tunables::epsilon` (2) weights the guide (weighted A\*): a way found costs
at most twice the cheapest within its bins, for far fewer nodes grown; a
caller that wants the cheapest, such as a tight turn, sets it to 1.

**Shots** (Dolgov's analytic expansion, on Smac's schedule): one shot from the
start, so a clear open-ground trip is one continuous-curvature word
(`PlanStats::plain`); then one every `Tunables::goalShotEvery` (6) metres of
the closest any node has come, never more often than every `shotEveryLeast`
(4) nodes grown. A node's shot reaches at most max(five turning radii,
`shotReach`, 15 m); the start's, and the tiers' curves, reach any goal. A
shot is the clear word whose walk costs least among the three cheapest
continuous-curvature Dubins or Reeds-Shepp words (`Steering::paths()`,
Fraichard and Scheuer 2004; Banzhaf et al. 2017) at each steering level, full,
half and quarter lock, checked by THE walk with the trailer integrated, and it
reaches the goal pose exactly. So a gentler word that keeps clear is tried
where tighter ones are cheaper by their estimate and touch, and full lock is
taken only where the gentler words touch or are much longer. Words come
cheapest first by an estimate no walk comes under, so once one is no cheaper
than the best walked, none after it is walked. A word longer
than `Tunables::shotBound` (2) times the closed-form Reeds-Shepp length
between its ends (Dubins' for a forward-only rig), the shortest any way there
can be, is never taken, a lined-up approach's word to its lined-up pose
likewise by its own ends: the steering can't lay a turn smaller than its
clothoids, so such a word is a loop standing in for a short shunt, which the
search lays instead. Nor does any back further than a node's shot reaches, the
start's and the tiers' curves too: otherwise a vehicle hemmed in ahead would
back all the way to its goal, where the search backs it out and drives it on.

**Long trips.** Past `Tunables::longTrip` (150 m) between start and goal, the
field's cells double (Smac's `downsample_costmap`), but never past the width at
which a thin fence no longer shuts the cells along it; bounded areas are
searched at the fine cells. The field stores only the parts of the map it comes
to, so its cells are as fine on a map kilometres wide as on a small one. The whole-trip fallback searches at doubled cells first,
and once more at the fine cells, field and search, if that is exhausted; only
then is the plan `Blocked`.

**Determinism.** Budgets are nodes, never the clock; the open list orders by
cost, then guide, then node index; shapes are sorted by entity and part; the
distance field, the tables and the 2D heuristic are deterministic. So the
same request over the same costmap gives the same path to the bit, on any
thread, under any load.

### After the search

1. **The smoother** (`smoother.h`) makes the path curvature-continuous, since
   the search's arcs meet with jumps in curvature and the follower plays the
   path back exactly. The steering's curves (the direct curve, tier 3's
   curves and every shot) already are, turning their wheel at its rate, so a
   way made only of them, and each stretch in one gear made only of them, is
   kept as laid, unless a stretch bent before it ended a fraction of a
   millimetre off where the search left it: then it's settled back onto its
   own end, so the way still ends on its goal. In the rest, collinear straights and equal arcs are merged,
   then each stretch in one gear the search built any of is fitted as a
   clothoid spline: its curvature at knots a metre apart (never fewer than
   eight spaces), linear between, moved down the gradient of the steering's
   smoothness, its gentleness (the bending energy, curvature squared) and
   the inflation along it, each step closed onto the stretch's end pose by
   Gauss-Newton bounded at full lock, a knot held there while the others close
   it (Dolgov's smoother, in curvature form), and settled by alternating that
   closing with easing the steering back within the wheel's rate. Where the
   vehicle stands at a stretch's end, at a cusp or setting off from a stand,
   the wheel may turn standing, so the curvature there is free to move. The
   fit is taken only when THE check finds it clear, it ends where it should,
   its curvature and its rate of change are within the vehicle's and its cost
   is no higher than driving the stretch as searched, a stand priced at each
   of its curvature jumps. Otherwise the joints get Fraichard-Scheuer clothoid
   transitions at the steer rate for `turnSpeed`, settled and checked the same
   way; failing that the stretch is split in the middle of a straight and each
   part smoothed on its own, so one tight place doesn't leave a long way
   unsmoothed. A part with no straight to split on stays as searched and the
   speed profile stands the vehicle to turn its wheel there.
2. **The speed profile** (`speedProfile.h`): forward and backward passes under
   lateral acceleration, curvature rate, accel and brake, stopping at each
   change of direction. `PlanResult::seconds` and `path.duration()` come from
   it; `nav::vehicle::timeOf(request, from, hitch, segments)` gives the same
   seconds for a way a game laid, and `costOf()` its search cost.
3. **The follower** drives the path exactly, the agent's pose its path's at
   the distance it has come. It brakes at the same derived rate the profile
   used, so it stands exactly on each stop. A stop named nearer than its
   brakes can reach (another agent's body found late on its way) is never
   driven past: it stands there at once and counts as a hard stop
   (`navigation().counters(entity).hardStops`).

## Speed and memory

A plan allocates almost nothing once the worker running it has planned a few
times. The plan's working memory, its searches' nodes, the open heap, the bin
table, the obstacle heuristic's field, the route and the shots' words, is one
`SearchScratch` for all its tiers and searches, borrowed from its thread's
spares (`ThreadSpares`) and given back cleared,
keeping its room; one grown past 16 MB is freed instead. A `RigCheck` borrows
its walk buffers the same way, so a look-ahead calling `touchesAlong()` every
frame allocates nothing. The bin table is a flat open-addressing hash map
(`FlatHashMap`) cleared in constant time; nothing walks it in its own order.
The costmap's tiles are shared between snapshots, and an update builds only
the tiles round what changed.

## Tests and the benchmark

`costmapTests` holds the costmap to its promises: a stored distance less the
slack never over the exact one, an incremental update equal to a full build
tile for tile, a roof driven under and a beam lower than the vehicle in the
way, a change rebuilding only its tiles, and the same snapshot whatever order
the shapes came in. `footprintCheckTests` holds the leaf tests to known
contacts and brute force, and the broad phase to the oracle on random poses
over random shapes, level and sloped. `navigationSystemTests` plans in a scene
with no `PhysicsSystem3D` round its colliders.

`navBenchTests` is the planner's fixed benchmark. Each scenario (`navBench.h`)
is plain data: a world's `Shape`s, a vehicle, its start and goals, and the
ground its reference point may not be over or must stay in. They come in
classes, each with its planning-time targets (p50 and p95 ms, Release builds):

| Class | What | Targets |
| --- | --- | --- |
| `open-short` | trips up to 60 m over open ground | 1, 3 |
| `open-long` | 100-600 m past scattered buildings and trees | 25, 100 |
| `gateway` | the gate suite: a pen whose one gap is the vehicle's width and 2, 5 or 10 cm each side, turned 0 to 90 degrees in 5 degree steps, reached from ahead and from the side; a car, a wide vehicle and a towing rig | 10, 40 |
| `yard-untowed` | about a yard of buildings, a post-and-rail fence, parked vehicles, three-point turns; and into a shed at the end of a lane, facing out, down a lane too narrow to turn in and down one with a bay to turn in at its far end | 20, 100 |
| `yard-towed` | the same towing forward | 40, 150 |
| `row-end` | turns into the next lane kept to a stated zone | 1, 5 |

Every scenario is planned and judged by the behaviour checks
(`behaviourChecks.h`):

| Check | Judges |
| --- | --- |
| B-TOUCH | The brute-force oracle: the way sampled every centimetre, each of the vehicle's boxes (its trailer at its angle there) against every shape by the leaf tests, with no broad phase |
| B-GATE | A gate scenario's way found and clear |
| B-LOOP | The heading turned all told no more than the turn asked and a full turn |
| B-DETOUR | An open-ground way no longer than 1.15 times the longer of its taut 2D way round the solids and the gentlest clear line: of the steering's continuous-curvature words at quarter, half and full lock, gentlest first, the shortest the oracle finds clear (every 5 cm, trailer swung) at the gentlest level with one, forward only for a way that never reverses, cusps allowed for one that does; the full-lock Dubins or Reeds-Shepp length where none is clear |
| B-CUSP | No change of direction where the forward-only way is within 10% of its time |
| B-REVERSE | No backing where the forward-only way is within 10% of its time; once the way has set off forward and backs, no more than 2 rig spans (turning radius plus length) forward after; a final leg backing no more than a rig span longer than the shortest straight backing-in that fits (clear by the oracle, its start reached forward only, tried a metre apart) |
| B-WHEEL | The curvature continuous within a gear |
| B-LOCK | Full lock only where the half-lock way is blocked or more than 10% longer |
| B-ARRIVE | The way ends within 1 mm and 0.001 rad of its goal, the trailer within the goal's tolerance |
| B-SAME | Plans planned again, and on four threads at once with other plans running, the same bit for bit |

It prints each class's plans found, partial and blocked; p50, p95 and slowest
ms; nodes; exact and broad checks; the ways' seconds; and each check's passes,
fails and unknowns. A failing check fails the run; a time never does.

```sh
./navBenchTests                                    # every class
SFS_NAVBENCH_KINDS=gateway,row-end ./navBenchTests # some classes
SFS_NAVBENCH_OUT=/tmp/navbench.jsonl SFS_NAVBENCH_SECONDS=30 ./navBenchTests
```

`SFS_NAVBENCH_ONLY` runs the scenarios whose names hold its text,
`SFS_NAVBENCH_SECONDS` stops a plan after that many real seconds (no limit by
default, so a run is the same on any machine) and
`SFS_NAVBENCH_OUT` writes a line of JSON per plan, and `SFS_NAVBENCH_TABLES`
is where its distance tables are kept on disk. `SFS_NAVBENCH_EPSILON` and
`SFS_NAVBENCH_CELL` override `Tunables::epsilon` and `cell` for every plan.
Gates narrower than 5 cm a side are only reported, never judged, and are skipped
unless `SFS_NAVBENCH_ALL=1`. Run it in a Release build for times that mean
anything.

`wayCheckTests` judges ways by a driver's rules (S-COL no touch by the
oracle, S-HITCH the trailer within its limits, S-GAP the gate suite) over its
own cases. Given `SFS_ROUTE_REPLAY`, a folder of
[route dumps](../../../../docs/runtime/navigation/index.md#the-route-dump), it
plans each dump again and checks the way found instead:

```sh
SFS_ROUTE_REPLAY=/tmp/routes ./wayCheckTests
```

`SFS_WAY_CHECK_PARTS` picks what runs (`self`, `gates`, `corpus`,
`corpus-gates`). `SFS_WAY_CHECK_OUT` and `SFS_WAY_CHECK_LABEL` say where the
corpus's JSON lines go and what they're named, `SFS_WAY_CHECK_SHARD=<i>/<n>`
shares a corpus between processes, and `SFS_WAY_CHECK_SECONDS` limits a plan's
real time.

## What each agent keeps

Everything the navigation knows about one agent is on its entity, as hidden
runtime components the system adds with `NavAgentComponent`: `NavAgentState`,
the fleet's (its path and follower, what it's asked for, its plans in flight,
the costmap its path was planned over, its kept obstacle heuristic, its
counters and status), and `NavTrafficState`, traffic's (its claim this frame,
its schedule, what it holds). An obstacle's is `NavObstacleState`. The fleet
and traffic keep only what's about no one agent: the zones, the deadlocks in
hand, scratch lists reused each frame, and their settings. A game reads the
state through the facility (`navigation().state()`, `schedule()`,
`counters()`), never off the components, which are the engine's to write.

