# Lane graphs (roads)

A long trip along roads (or tracks, aisles: whatever a game calls its lanes)
is the textbook split: a **graph search** over the lanes finds the quickest
to take (milliseconds), the vehicle drives the lanes' own lines, fitted
smooth, with no search, and the **hybrid A\*** planner searches only the
short stretches between: getting on, round a corner at a junction, getting off.

The engine knows nothing about roads. The game decides the graph and hands it
over; the engine searches it and joins it to the vehicle planner.

## The graph: `sfs::nav::LaneGraph`

`engine/runtime/navigation/laneGraph.h`.

- **Nodes**: junctions and ends (`addNode(at)`).
- **Lanes**: DIRECTED, from one node to another (`addLane(Lane)`), each with
  - `line`: the polyline it's driven along, from `from`'s end to `to`'s (a
    lane's centreline, on whichever side the game keeps to: a two-way road is
    two lanes, one each way, each on its own side);
  - `speed`: the most it's driven at (m/s);
  - `cost`: a factor on the time it takes (below 1 preferred, above 1
    avoided);
  - `tag`: the game's own (which road it belongs to).
- Lanes meet at nodes: a lane ending at a node goes on along any lane leaving
  it. A one-way street is one lane.

`route(from, to, options, freeSeconds, turnSeconds)` finds the way, priced
in **seconds** (travel-time weights, as OSRM and GraphHopper price roads):

1. onto the lanes near `from` (the nearest, and any within
   `Options::endSlack` of it: both ways along a road; the search picks), off
   at those near `to`, found through a grid index of the lanes' segments
   (the same answer as a scan of every segment, in a lookup's time);
2. an **edge-based** A\* (Geisberger and Vetter 2011; OSRM's and
   GraphHopper's turn costs): its states are lanes, not nodes, so what a turn
   costs depends on the lane it comes from. Each lane takes its length over
   its speed (held to `Options::topSpeed`, the vehicle's own top speed) times
   its `cost`; getting on and off takes the metres to and from the lane at
   `Options::offSpeed`. Going from one lane onto the next at a node turned
   more than `Options::corner`, the turn costs `turnSeconds(turn, in, out)`:
   the game's price for the angle, given the speeds of the lane it comes off
   and the one it goes onto. **Never a U-turn**: from a lane onto the one
   going back to where it came from, turned more than a right angle, is never
   taken (a dead end is turned at in a window, not on the graph). The
   heuristic is the straight line at the least seconds a metre, on or off
   the lanes;
3. the lanes taken cut into **stretches** to drive without a stop: lanes
   running on straight are joined; at a corner each side is cut back by
   `radius * tan(min(turn, cutTurnMost) / 2) + cornerRoom` to leave room for
   the turn; the first stretch starts `Options::lead` metres on from where it
   gets on, the last ends `lead` short of where it gets off (room to turn on
   and off). A stretch is its lanes' joined line and the metres along it it's
   driven between, `from` and `to`.

Nothing comes back (plan the trip as any other way) when either end is
further than `Options::reach` from every lane, when there's no way through
(one-way lanes the wrong way), or when the way along the lanes takes
`freeSeconds()` or more: the lanes against going there off them, compared in
seconds. `freeSeconds(seconds)`, handed the lanes'
seconds, is asked only when the lanes are no quicker than
straight there at `Options::offSpeed`, the least any way off them takes, so
a long trip the lanes clearly win never pays for working it out.

## Handing it over

```cpp
auto graph = std::make_shared<sfs::nav::LaneGraph>();
const int a = graph->addNode({0, 0}), b = graph->addNode({400, 0});
graph->addLane({a, b, eastLine, 11.0f, 1.0f, roadId}); // keeping left
graph->addLane({b, a, westLine, 11.0f, 1.0f, roadId});
navigation().setLaneGraph(graph); // replaced whole when the lanes change
```

A scene has one lane graph, part of the `World` its agents plan in as its cost
layers are, so there's nothing to set on a vehicle: every order that plans a
trip (`requestGoal()`, `planNow()`, a replan round something) goes by the lanes
where they're quicker. A lane's `cost` says how much a driver
prefers it, or keeps off it, beyond the time it takes. `setLaneGraph(nullptr)` takes the lanes away. A graph is
immutable once handed over: plans hold a `shared_ptr` to the one they started
with, so replacing it never disturbs a plan in progress.

## A trip by the lanes: `vehicle::planByLanes()`

What a vehicle agent's trips call: it plans a lane trip (below) from the
agent's own request and joins its parts into one way, laid under one speed
profile, so the vehicle rolls on from a window onto a lane and off it again
without stopping. The most it goes at each point is

- on a lane, driven along or crossed by a window: the lane's speed and the
  agent's own lane speed, `VehicleSpec::roadSpeed` held to what its rig may
  travel at (`Rig::roadSpeed`, such as what its tyres are good for);
- off them: its `topSpeed`.

Lanes may be joined from anywhere: a far one just takes longer to get to. It
gets on and off them with room for its turning circle and, towing, the length
of what it tows, which needs that to swing in line behind it. A
trip is planned as any other way when the lanes aren't quicker, or when one of
its windows finds no way (`PlanStats::lanesFailed`, logged): each window has
only a small budget, as it's short. A found way says how much of it is lanes
(`PlanStats::laneMetres`, logged as the agent sets off).

## The trip: `vehicle::planLaneTrip()`

`engine/runtime/navigation/vehicle/laneTrip.h`.

```cpp
sfs::nav::vehicle::LaneTripRequest trip;
trip.plan = request;          // the vehicle, costmap, overlay, CostLayer,
                              // from and goal
trip.lanes.radius = 6.0f;     // the rig's turning circle
trip.lanes.lead = 13.6f;      // room to turn on and off
trip.lanes.offSpeed = 5.0f;   // how fast it goes off the lanes
trip.lanes.topSpeed = 11.0f;  // the most it goes along them
trip.reverseOn = false;       // may getting on back up? (corners never do)
trip.reverseOff = true;       // backing into the spot at the end
const auto planned = sfs::nav::vehicle::planLaneTrip(*graph, trip);
```

The trip prices the graph search from its own vehicle, the one model:

- **Corners**: round an arc of `lanes.radius` through the turn's angle at the
  speed the vehicle may corner at there (`VehicleModel::speedAt()`, held to
  the request's `speedCap`), plus the time braking to it from the lane it
  comes off (`speedChangeSeconds()`) and getting up again onto the next
  (`pullAwaySeconds()`), less driving the lanes' lines the arc cuts across.
  A sharp turn costs more than a gentle one, and more for a rig with a wide
  turning circle.
- **Against going off the lanes**: the obstacle heuristic's 2D way from start
  to goal over the costmap (the search's own guide, at the vehicle's inscribed
  half width), at `lanes.offSpeed`, priced by the plan's own costs, never the
  lanes'. It's looked for near the straight line first and further out only
  while a way out there could still be shorter and quicker than the lanes. When it knows no way at all, the lanes are
  taken if they go there.

Each stretch is driven **fitted with clothoids** (G1 Hermite interpolation,
Bertolazzi and Frego 2015): through each of the lane line's points at the
heading of the circle through it and its neighbours, one clothoid to the
next, so its curvature runs on smoothly with no kinks at the line's points
(a lane drawn as a polygon round a circle is driven round the circle). It
comes back as `LaneTrip::Stretch`: a pose every `trip.step` metres, each
with its curvature and its metres along.

The parts come back in order: a window (`Part::window`: `On`, `Corner`,
`Round`, `Off`; its `PlanResult` in `found`, where it went in `to`) or a
lane stretch (`Part::stretch`). Each window is a plain `planNow()` of the
trip's own request (the same vehicle, costmap and CostLayer: one model), from
where the part before ended, rolling as fast as the trip has it going there,
set as the window's `PlanRequest::startSpeed`. Getting on, that's the trip's
own `startSpeed`. After a lane stretch, it's the most the rig may go at the
stretch's end: the lane's speed and the trip's `speedCap`, slowed for the
lane's curvature there by `VehicleModel::speedAt()`, as the speed profile
slows. That is the lane's limit rather than the speed the rig was really
driven at, which may be less. After a window, with no stretch driven between,
the rig stands, as every plan ends. So a window is priced and profiled
rolling on where it leaves a lane, and from a stand where it doesn't. A game
may wrap each window's search (`trip.search`: its own logging, its own retry)
but never checks anything the planner didn't.

**Every stretch is checked whole**, as it's driven, by the planner's own check
of a laid way (`touchesAlong()`: the rig's boxes, the one gap, its trailer
swung on its hitch from its angle where the stretch starts; the trailer's
angle is carried along the stretch and into the next window, `Part::hitch`).
The lane graph is the game's plain geometry: nothing keeps a lane line clear
of a tree beside the road, or of a trailer cutting in on a bend. Where a
stretch touches something, the trip leaves the lane there (the textbook local
repair of a global route): the stretch ends a `lead` short of the touch, a
`Round` window (forward, hybrid A*) goes round it and back onto the lane a
`lead` past it where the rig stands clear, and the rest of the stretch is
checked the same way (`LaneTrip::rounds` counts them, at most
`trip.mostRounds` a stretch). The game's look-ahead
checks the same points with the same function, so the two never disagree,
and nothing that touches is ever handed back: planning the trip again never
returns the same blocked way.

A window that finds no way ends the trip there: `state` is that window's
(Blocked or out of budget), the parts before it are good to drive up to, and
the rest is planned again from there when it's reached. `graphMs` and
`windowMs` say where the time went.

The windows price the lanes with `nav::LaneCost(graph, offSpeed, topSpeed,
prices)`, a cost layer over the same lanes, passed in `trip.windowCost` with
the rest of the ground's costs (`CombinedCost`). A lane is a strip `width` wide
down its line (`Lane::width`: half a two-way road each, the whole road for a
lane driven both ways). On a strip, the lane going the agent's way costs
`offSpeed` over the lane's speed (held between `ownLeast` and `ownMost`), the
lane beside it going the other way `otherLane` more half way across to it and
twice that on it, so an agent keeps to its lane and swings wide only where it
needs the room; where lanes cross (`crossAngle`) it's all the cheapest lane;
the verge, `vergeWidth` past a strip, costs `verge` on top of open ground. It
finds the lanes round a pose through the graph's lane index
(`LaneGraph::beside()`), allocating nothing. `LaneGraph::laneUnder(point)`
is the lane whose strip a point is in, for the speed a window's points go at.
