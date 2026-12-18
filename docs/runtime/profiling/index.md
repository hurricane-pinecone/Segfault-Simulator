# Profiling

The engine has one profiler, as Unreal's `TRACE_CPUPROFILER_EVENT_SCOPE` and
Unity's `ProfilerMarker` are: named scopes and counters that the engine times
itself and, in a build with [Tracy](https://github.com/wolfpld/tracy) compiled
in, sends to the Tracy profiler while it's connected. A game marks what it
wants measured with three macros and never includes Tracy itself; the engine
already times every system, service, game object, render module, background
job and scene phase, so a game sees what each of its systems costs without
writing anything.

## Marking what to measure

```cpp
#include <engine/core/util/profiling.h>

void SwarmSystem::update(double deltaTime)
{
  SFS_PROFILE_FUNCTION(); // "SwarmSystem::update"

  {
    SFS_PROFILE_SCOPE("swarm/steer");
    steerAgents();
  }

  SFS_PROFILE_SCOPE("swarm/avoid");
  avoidEachOther();
  SFS_PROFILE_COUNT("swarm/agents", agents.size());
}
```

| Macro | Does |
| --- | --- |
| `SFS_PROFILE_SCOPE(name)` | Times the rest of the enclosing block under `name`. |
| `SFS_PROFILE_FUNCTION()` | The same, named after the function: its class and its own name (`SwarmSystem::update`). |
| `SFS_PROFILE_COUNT(name, n)` | Adds `n` to a counter: how many of something the frame did (agents moved, draw calls recorded). |

A name is a string literal, or a name made at run time with
`sfs::profiling::label(prefix, name)`, which keeps one lasting copy per text
(`label("spawn/", waveName)`). Scopes with the same name add up, wherever and
on whichever thread they run; scopes nest, so a scope's time includes the
scopes inside it. A slash in a name is only a convention for grouping
(`swarm/steer`).

Off, when nothing is asking for times and no Tracy profiler is connected, a
scope costs a call and a branch. A build configured with
`SFS_DEBUG_FEATURES=OFF` compiles the macros to nothing.

## What the engine times for you

| Name | What |
| --- | --- |
| `frame` | A whole frame: `input`, `update`, `render`, then `frame cap` (waiting for the frame's time to pass, or for the display). |
| `scene/flush`, `scene/deliver jobs`, `events/update` | The start of a scene's update: entities made and destroyed, the last frame's lockstep jobs delivered, the events' frame begun. |
| `scene/steps` | Every game-time step: `services` (each `service/<Service>`) and each system's `update/<System>`. |
| `update/<GameObject>`, `update/scene`, `update/game` | Each game object's handlers and `onUpdate`, the scene's and the game's own. |
| `scene/late update` | Each system's `lateUpdate/<System>`. |
| `render/<System>`, `update/<Module>`, `render/prepare <Module>`, `render/emit <Module>` | Each system's render, each render module's update, what it keeps current for game code (`prepare()`, the only one of the three a headless run does) and the draws it emits. |
| `deformation/press` | The `DeformationSystem` pressing deformers into the ground, within its `update/DeformationSystem`: for each mesh pressed, `deformation/underside` (its underside found), `deformation/ground under` (the ground and its softness under that) and `deformation/map press` (each press into the map, with `deformation/push up` and `deformation/slump`, the soil pushed aside and the walls settling). Its counters: `deformation/meshes looked at` and `deformation/meshes pressed` (those that had moved far enough), and `deformation/underside triangles` (the triangles near enough the ground to look at). |
| `job/<Owner>` | Each [background job](../jobs/index.md), named after what submitted it: the system, service, game object or scene whose `jobs()` it came through; `job` when the submitter isn't known. |
| `job/<kind>` | Each task of a [plan scheduler](../navigation/scheduler.md): route plans, and the game's own plans run on one, under its job's kind, the end of its label (`job/trip` for "Sweeper 1: trip"); `job/nav::PlanScheduler` for a job with no label. |
| `navigation/...` | The [navigation](../navigation/index.md): its update's `navigation/sync agents`, `navigation/sync world`, `navigation/poll`, `navigation/claims` (with `navigation/claims: narrow places`, an agent's new path looked along for narrow places), `navigation/traffic`, `navigation/drive` and `navigation/deadlocks`; `navigation/coarse graph` (each build of the coarse graph, on a worker) and `nav/plan (workers)` (each vehicle plan). Its counters: `nav/plan nodes`, `nav/plan exact checks`, `nav/plan broad checks` and `nav/plan cost reads` (each plan's poses grown, collision checks and cost reads); `navigation/coarse graphs asked` (each coarse graph build), by cause: `navigation/coarse graphs asked: statics changed` (the frozen colliders it's built over hold other bodies, its first build among them), `: space given` (a game's own space) and `: edges changed` (a game's coarse edges); and, each time the colliders are frozen again, `navigation/statics frozen`, with the bodies `navigation/statics added`, `removed` and `moved`, or `navigation/statics unchanged` when they hold the same bodies, as when only a body they leave out changed (an agent's part), and the frozen colliders are kept as they were. |

### The GPU's passes

While the profiler is on (`--profile`, `SFS_PROFILE=1`, Tracy connected),
the WebGPU renderer times each of its passes on the GPU with timestamp
queries, on a device that has them, and adds them under
`gpu time/<pass>` (`gpu time/lit`, `gpu time/bloom`, `gpu time/point
shadows`...), with `gpu time/frame` the span from the frame's first pass to
its last. Every frame is measured: its timestamps are read back a few frames
later, so a report's GPU rows line up with its CPU ones over the run, if not
frame by frame. Where the device can time inside a pass too (requested with
`SFS_GPU_TIMING=1`, at start), the lit pass's big draws get rows of their own
(see [Timing](../rendering/meshes-and-lighting/index.md#timing)).

The GPU runs beside the CPU, a frame or two behind: when the CPU waits on it
(`backend/acquire (late)`, or the frame cap with vsync), `gpu time/frame` is
what's holding the frame up. With vsync on, a frame waits for the display
however fast the GPU is; set `SFS_PRESENT_MODE=mailbox` to see the GPU's
own pace.

A job runs on a worker thread, beside the frame, so its time adds to the
frame's total rather than being part of it: the `share` of all jobs together
can pass 100 %. In a [deterministic run](../headless/index.md) the frame waits
for the jobs due by its end, so their time shows in the frame too, as
`scene/deliver jobs`: with `--latency zero` a job is due the frame it was
asked in, and a long one holds that frame up for as long as it runs.

## The log

Two settings in the environment, each a
[debug feature](../rendering/debug-drawing/index.md#debug-features) (a shipped
game ignores them):

- `SFS_PROFILE=1` logs every scope's milliseconds a frame (and its calls a
  frame, where it isn't once) every 5 seconds, and the counters' amounts a
  frame on a line after it:

  ```
  CPU ms/frame over 300 frames (60.0 fps, 16.667 ms): frame 4.812; input 0.031; update 2.204; services 0.112; update/SwarmSystem 1.402; ...
  CPU counts/frame over 300 frames: swarm/agents 240.0; ...
  ```

  In a run on [fixed frames](../headless/index.md#running-on-fixed-frames)
  (a deterministic run's included) the lines come every 5 game seconds' worth
  of frames, so at the same frames in every run.
- `SFS_SLOW_FRAME_MS=<ms>` logs one line for each frame longer than that, end
  to end, with its biggest scopes, to catch a hitch rather than an average:

  ```
  Slow frame 1207 at 20.13 s: 41.3 ms: update 38.2; update/SwarmSystem 37.9; swarm/avoid 37.0;
  ```

The numbers are wall time, so they differ from run to run, and which frames
get a slow-frame line follows the wall clock too: leave both kinds of line
out of logs that are compared line by line.

## The report

The player's `--profile FILE` ([the command line](../headless/index.md#the-command-line))
writes, as the run ends, every scope and counter of the whole run as JSON,
sorted by total time, and logs its first rows as a table:

```json
{
  "frames": 36000,
  "frameMs": {"total": 51840.0, "mean": 1.44, "max": 9.12},
  "scopes": [
    {"name": "frame", "totalMs": 50112.4, "calls": 36000, "meanMsPerFrame": 1.392, "maxMsPerFrame": 9.0, "share": 0.9667},
    {"name": "update/SwarmSystem", "totalMs": 12001.2, "calls": 36000, "meanMsPerFrame": 0.3334, "maxMsPerFrame": 2.1, "share": 0.2315}
  ],
  "counters": [
    {"name": "swarm/agents", "total": 8640000, "meanPerFrame": 240.0, "maxPerFrame": 240}
  ]
}
```

`meanMsPerFrame` is the scope's total over every frame of the run (frames it
didn't run in count as 0); `maxMsPerFrame` is its most in one frame; `share`
is its total over the frames' total time, end to end. A headless,
deterministic run is the steadiest place to measure a game's update:

```
SfsPlayer --game MyGame --module MyGame/.sfs/build/linux-release/module/MyGame.so \
  --headless --deterministic --seconds 600 --profile profile.json
```

## Connecting Tracy

Tracy is compiled into `relwithdebinfo` builds only (see
[fast builds](../headless/index.md#fast-builds)): their editor, player and
exports. Such a build records nothing until the Tracy profiler connects
(Tracy's on-demand mode), and then every profiled scope is a Tracy zone,
every counter a plot, and each frame ends with a frame mark, with nothing else
for the game to do. Run the Tracy profiler (the version the engine vendors:
v0.13.1), start the game, and connect to it from the profiler's window. On a
machine whose CPU timestamp counter isn't steady (some virtual machines) Tracy
times with the system's monotonic clock instead.

## Timing a piece of work by hand

For a diagnostic's own numbers (how long a search spent in each step, kept
with its result), rather than the profiler's, `sfs::Stopwatch` and
`sfs::StopwatchScope` (`engine/core/util/stopwatch.h`) measure wall time:

```cpp
const sfs::StopwatchScope timed(stats.searchMs);       // adds the block's ms
const sfs::StopwatchScope<8> sampled(stats.lookupMs, stats.lookups++);
```

The second times every 8th call and counts it for 8, for calls so cheap that
reading the clock twice costs as much as the call. Wall time is for
measuring, never for a decision a game makes: those read the
[`time()` facility](../facilities/index.md).

## Reference

- `engine/core/util/profiling.h`: `SFS_PROFILE_SCOPE`, `SFS_PROFILE_FUNCTION`,
  `SFS_PROFILE_COUNT`, `profiling::label()`, `profiling::Scope`,
  `profiling::addTime()` (a span timed elsewhere, as the GPU's).
- `engine/core/util/stopwatch.h`: `Stopwatch`, `StopwatchScope`.
- `engine/runtime/game/runOptions.h`: `RunOptions::profile` (`--profile`).
