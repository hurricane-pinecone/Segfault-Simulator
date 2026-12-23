# Headless, deterministic and automated runs

A game normally measures each frame on the wall clock: a slow frame is a long
one, and the game moves on by however long it took. That's right for playing,
and wrong for testing. Two runs of the same scene then differ in their frame
times, so physics steps, timers and AI decisions land differently, and a test
that passes on one machine can fail on a slower one.

A **fixed-frame run** makes every frame exactly as long as you say, however
long it really takes, as Godot's `--fixed-fps` and Unity's
`Time.captureDeltaTime` do. Game time then follows from the frame count alone,
and the game runs as fast as the machine allows. A **deterministic run** goes
further: background jobs and planning in lockstep and the engine's random
source seeded, so the same scene plays exactly the same way every time, on any
machine and any number of threads. Add a **headless** run (no window,
graphics or audio), limits that end it with an exit code, and a state trace
that says where two runs part, and a script can test a game unattended.

## The command line

The player takes these, Godot-style; everything after `--` is the game's own
(`Game::arguments()`, below):

```
MyGame --headless --deterministic --seconds 600 --until "Wave 10 cleared" \
       --fail-on "ERROR" --log runs/wave.log -- --difficulty hard
```

| Flag | Meaning |
| --- | --- |
| `--game FOLDER` | The game's folder: an export's, or a project's, played read-only as it's being made (with its debug features) from the start scene its `project.sfsproj` names. Default: the executable's own. |
| `--module FILE` | The game's code, a module built anywhere (a project's build output). Default: the one its game.json names. |
| `--scene FILE` | The scene to start in, in the game's folder. Default: the game's start scene (its game.json's, or a project's `startScene`). |
| `--headless` | No window, graphics, audio, input or dialogs ([below](#running-without-a-screen)). |
| `--log FILE` | The log file, exactly there (folders made); nothing else rotates. Default: `log.txt` in the game's own folder for its files, the last run's kept as `log.prev.txt`. |
| `--save-dir FOLDER` | Where the game's [saves](../saves/index.md) go, so a test run starts from none and leaves the player's alone. Default: `saves/` in the game's own folder for its files. |
| `--fixed-fps N` | Each frame is 1/N seconds long ([fixed frames](#running-on-fixed-frames)). |
| `--deterministic` | A [deterministic run](#deterministic-runs): fixed frames (60 a second unless `--fixed-fps`), lockstep, seeded. |
| `--seed N` | Seeds the engine's random source (`sfs::random`); 0 under `--deterministic` unless given. |
| `--threads N` | The real threads background jobs run on. Only the speed changes with it. Default: one fewer than the machine has. |
| `--latency zero\|estimate[:scale]` | How lockstep planning is timed ([Planning](#planning)). Default: `zero`. |
| `--jitter SEED[:AMOUNT]` | Varies each lockstep planning task's time by up to AMOUNT (0 to 1, default 0.5) either way, drawn from SEED. |
| `--plan-workers N` | Lockstep planning's virtual workers. Default: 4. |
| `--seconds S` | Ends the run, timed out (exit code 3), after S game seconds. |
| `--frames N` | Ends the run, timed out (exit code 3), after N frames. |
| `--until REGEX` | Ends the run, passed (exit code 0), at the first log line it matches. |
| `--fail-on REGEX` | Ends the run, failed (exit code 1), at the first log line it matches. |
| `--set TARGET=JSON` | Sets a field in the first scene played ([overrides](#overrides)); repeatable. |
| `--overrides FILE` | A JSON object of overrides: `{ "TARGET": value, ... }`, set in the file's order. |
| `--hash-every S` | Every S game seconds, a line of the scene's state hashes ([traces](#state-traces-and-dumps)). |
| `--trace FILE` | Where those lines go. Default: the log. |
| `--dump-at S[,S...]` | The scene's whole state written out at these game seconds. |
| `--dump-dir DIR` | Where the dumps go. Default: the working folder. |
| `--profile FILE` | At the run's end, each [profiled](../profiling/index.md) scope's total, calls, mean and most a frame and share of the frame, as JSON, and its top rows in the log. |

An argument the player doesn't know, before `--`, stops it with exit code 2,
so a misspelt limit (`--second 600`) never runs on unbounded; so does a flag
with no value after it, or one with a value it can't take (a regular
expression that isn't one, a count that isn't a whole number). A project
folder whose `project.sfsproj` can't be read or names no start scene needs
`--scene`; without either the player stops with exit code 2.
`--set`, `--overrides`, `--hash-every`, `--trace`,
`--dump-at`, `--dump-dir` and `--profile` reach into a game's state or
measure it: they're
[debug features](../rendering/debug-drawing/index.md#debug-features), refused (exit code 2)
where those aren't allowed: a shipped game takes none.

A test of a game being made plays its project folder with the module its
build made, from the project's start scene as Godot plays a project's main
scene, or from the scene `--scene` names:

```
SfsPlayer --game ~/MyGame --module ~/MyGame/.sfs/build/linux/module/MyGame.so \
          --scene scenes/arena.scene --headless --deterministic --seconds 120
```

From code, the same options are a `RunOptions`, read from a command line with
`RunOptions::parse()` and given to the game with `Game::setRunOptions()` after
`init()` and before `setup()`. What to load and how to show it (`game`,
`module`, `scene`, `headless`, `log`) is the host's; the game takes the rest.

### The game's own arguments

What follows `--` is the game's: `Game::arguments()`, as Godot's
`OS.get_cmdline_user_args()`. Game code reads it through the game its scene
runs in:

```cpp
if (sfs::Game* game = scene().tryGame())
  for (const std::string& argument : game->arguments())
    if (argument == "--difficulty=hard")
      m_hard = true;
```

## Running on fixed frames

From the player:

```
MyGame --fixed-fps 60
```

From code, on your `Game`, before `run()`:

```cpp
game.setFixedFrameTime(1.0 / 60.0); // each frame is 1/60 s of real time
```

`setFixedFrameTime(0)` goes back to measured frames.

Under fixed frames:

- each frame is the fixed time long: it isn't clamped, capped
  (`setMaxFrameRate` has no effect) or slept out;
- the game doesn't wait while its window is minimized;
- the player turns vsync off, so frames aren't held to the display's rate;
- the time scale still applies: at `setTimeScale(2)` each frame is twice its
  fixed time of game time, in as many steps as stepped systems need.

## Time under fixed frames

Read time through the [`time()` facility](../facilities/index.md#time), never
the wall clock. Under fixed frames every value it gives follows from the frame
count:

| Call | Measured frames | Fixed frames |
| --- | --- | --- |
| `frame()` | frames begun | the same |
| `realTime()` | seconds of frames run, as measured | frames × the fixed time |
| `gameTime()` | game seconds played | the sum of the frames' scaled steps |
| `pace()` | game seconds a real second, eased over about a quarter second | exactly the time scale |
| `realNow()` | the wall clock | the moment the scene started, plus `realTime()` |

`realNow()` is for deadlines on work that runs off the game's clock (a
background job due within so many real seconds). Under fixed frames a deadline
then falls on the same frame in every run.

## Deterministic runs

`--deterministic` (`RunOptions::deterministic`) makes a run the same every
time: on fixed frames, every scene the game makes runs its jobs and planning
in lockstep (below), the log is stamped with game time, and the engine's
random source (`sfs::random`, which the engine draws new ids from) is seeded.
The same build of the game, scene, overrides and seed then play exactly the
same game every time, with any number of threads (`--threads` changes only how
fast); another build may round floats differently ([below](#fast-builds)).

Game code keeps it so by drawing its randomness from `sfs::random` or from
generators it seeds itself, reading time through the `time()` facility, and
doing slow work through `jobs()` and the planning scheduler; a thread or a
clock of its own isn't in lockstep. `sfs::random` is one sequence shared by
every thread, so draw from it on the scene's thread (in an update or a
handler): jobs running at once would take its numbers in whatever order their
threads get there. A job that needs random numbers is handed a seed drawn as
it's submitted and runs a generator of its own. A state trace
([below](#state-traces-and-dumps)) finds where a game isn't deterministic.

Play must also be the same whatever ids a scene's entities get. Ids follow
what a scene and its prefabs hold, so a prefab given one more part moves every
id after it: never seed a generator, pick an update or break a tie with an
entity's id (`getId()`), or go over a hash map keyed by ids when the order
matters. Draw such a value from something authored, an entity's name or a
field, as the engine's own animation does when it spreads off-screen work over
updates. A query goes over its entities in id order, which moving every id
keeps; a result that hangs on that order (the first one found, a float sum)
still changes when entities are added or made in another order, so break such
ties by something authored too.

[Lua scripts](../../core/scripting/index.md) keep to it too: a VM's
`math.random` is seeded from `sfs::random` as the VM starts, so it draws the
same numbers in every run of the same seed, and `pairs()` goes over a table's
string and number keys in the same order every time. A table keyed by other
tables, functions or userdata is ordered by where they sit in memory, which
changes from run to run: sort such keys before going over them when the order
matters.

## Background jobs

A [background job](../jobs/index.md) takes as long as it takes, so on measured
frames its result is ready on whatever frame it happens to finish. A
deterministic run's scenes run their jobs in lockstep: a job submitted on frame
*k* is then ready at the start of frame *k* + 1 exactly, the frame waiting for
it if need be, and what it sent (responses, news, log lines) arrives at that
moment, job by job in the order they were submitted. Game code doesn't change:
it polls `ready()` as it always does, and gets the same answer on the same
frame in every run. Lockstep is how a scene is made (`SceneBackends::lockstep`,
which `Game` sets for every scene under `--deterministic`), never switched in
play.

### Planning

The scene's [planning scheduler](../navigation/scheduler.md) follows the same
setting: in lockstep it plays its policy (deadlines, fair turns, shedding)
over virtual time, on a fixed number of virtual workers, and delivers each
task's results at its virtual end. The host sets how
(`SceneBackends::lockstep`; from the command line `--latency`, `--jitter` and
`--plan-workers`):

| `JobSystem::LockstepTiming` | Default | Meaning |
| --- | --- | --- |
| `workers` | 4 | Tasks run at once, whatever the real threads |
| `latency` | `Zero` | `Zero`: a job and its steps are done by the next frame; `Estimate`: each task takes its `Request::estimate` |
| `scale` | 1 | What `Estimate` multiplies the estimates by |
| `jitter` | 0 | Varies each task's time by up to this fraction either way |
| `seed` | 0 | Draws the jitter: the same seed varies each task the same |

With `Zero` nothing ever waits for a plan, so it finds logic errors fastest;
`Estimate` makes agents wait for their plans as in a real game, and a few
jitter seeds hunt timing races, each failing seed a case that plays the same
way again. See the
[scheduler's deterministic mode](../navigation/scheduler.md#deterministic-mode-lockstep).

## Overrides

`--set TARGET=JSON` sets a field in the first scene the game plays, after its
file loads and before its scripts start, as if the scene file said so: a test
varies a scene without a copy of it. The target names an entity (by name or
path, as `findEntity()` takes it) and a component or a game object script on
it, or the scene's data:

```
--set "Player:Health.max=250"
--set "Spawner:WaveScript.interval=0.5"
--set "Gate/Door:sfs::TransformComponent.position=[0, 2, 0]"
--set "Spawner:WaveScript.waves.2.count=40"
--set "scene:sfs::Wind={\"speed\": 12}"
```

After the colon comes the component's or script's type, with its namespace (its
[key](../../core/reflection/index.md)), then a path of
fields: names, and indices into lists. An object value is merged into what's
there (JSON Merge Patch, RFC 7386: fields it doesn't name keep their values);
anything else replaces it. The value is read as the scene file's own is, so it
takes the same JSON. A string must be quoted as JSON (`'Sign:Label.text="Hi"'`
in a shell). A target that names nothing (no such entity, component or
field), or an entity reference, is an error: the scene isn't played, and the
run ends with exit code 2. `--overrides FILE` holds several, in order:

```json
{
  "Player:Health.max": 250,
  "scene:sfs::Wind": { "speed": 12 }
}
```

## Ending a run

A run ends by itself, with an exit code, at the first of:

- a log line `--fail-on` matches: failed (1);
- a log line `--until` matches: passed (0);
- `--seconds` game seconds or `--frames` frames played: timed out (3).

They're checked after each frame, a failing line before a passing one. The log
is watched on whatever thread writes it; in lockstep a job's lines arrive as
it's delivered, so a deterministic run ends on the same frame every time.
Game code can still end it itself with `quit()` ([exit codes](#exit-codes)).

However it ends (a limit, a line, `quit()`, an error), a headless run or one
with a limit logs one last line saying how and when:

```
The run ends with exit code 3 (timed out) after 36000 frames, 600.000 game seconds
```

## State traces and dumps

`--hash-every S` writes, every S game seconds, one line of the scene's state:

```
f 301 g 5.000 entities 9c1f0b2e44d7a310 scene 51e0aa8f02c3b977
```

the frame, the game time, a hash of every entity's reflected components (in
id order, each component's fields as the serializer reads them, an entity
reference and a relationship's target as the other entity's id) and a hash of
the scene's data; and a last line, `end f ...`, as the run ends. Lines go to
`--trace FILE`, or to the log. Two deterministic runs that should match
compare line by line (`diff`): the first line that differs says when they
parted. `--dump-at S,...` then writes the whole state at those game seconds
to `dump-<S>.json` in `--dump-dir`:

```json
{ "frame": 301, "gameTime": 5.0,
  "entities": [ { "id": 12, "sfs::TransformComponent": { ... }, "Health": { ... } } ],
  "sceneData": { "Wind": { ... } } }
```

and the same dump from both runs, compared, says where. What's hidden from
reflection (`[[sfs::hide]]`) isn't in the trace, and neither are meshes (one
built at run time has no name to give). Each line costs a pass over
every entity's components, so trace every few seconds, not every frame;
`StateTrace::hash()` and `StateTrace::state()` give the same from code.

### Checking a game plays the same

Run the same scene twice, once on one thread and once on many, and compare:

```
MyGame --headless --deterministic --seconds 600 --hash-every 10 --threads 1 \
       --trace one.txt --log one.log
MyGame --headless --deterministic --seconds 600 --hash-every 10 --threads 8 \
       --trace eight.txt --log eight.log
diff one.txt eight.txt
```

No difference means the game is deterministic over that run. When the traces
differ, the first differing line's game time is when; run both again with
`--dump-at` a little before it and diff the two dumps (a JSON diff tool, or
`diff` on the files) to see which entity and field parted first. Their logs
compare too, once wall-clock numbers a game prints in diagnostics (timings in
milliseconds) are masked. The usual causes are game code that reads the wall
clock, a random generator nobody seeded, work on a thread of the game's own,
and iterating a container whose order isn't fixed (a hash map keyed by
pointers).

## The log

A fixed-frame run stamps each log line with the game time and frame (as the
frame began), instead of the time of day:

```
g 12.500 f 750 | Spawner: wave 3
```

so two runs' logs compare line by line. Repeats of one line are counted, and
the log written out, on the same clock: a line repeated over a second of game
time is one line and a count, however fast the run went. A game sets its own
clock with `Logger::setClock({seconds, stamp})` (an empty one goes back to the
wall clock), and calls `Logger::update()` once a frame, as `Game` does.

The [profiler's](../profiling/index.md) lines measure wall time, so their
numbers differ from run to run. Under fixed frames its periodic lines
(`SFS_PROFILE=1`) come every 5 game seconds' worth of frames, so they're at
the same frames in every run; its slow-frame lines (`SFS_SLOW_FRAME_MS`)
follow the wall clock, so which frames have one differs. Leave both out of
logs compared line by line.

## Exit codes

`Game::run()` returns the code the game ended with, and the player exits with
it, so a script running the game can tell how it went:

| Code | `sfs::exitCodes::` | Meaning |
| --- | --- | --- |
| 0 | `PASSED` | The game quit normally, or a run's checks passed |
| 1 | `FAILED` | A run's checks failed (`--fail-on`) |
| 2 | `COULD_NOT_START` | No game files, code, scene or graphics it can use, an argument it can't take, or an override that names nothing |
| 3 | `TIMED_OUT` | A run went on past the time it was given (`--seconds`, `--frames`) |
| 4 | `CRASHED` | An uncaught exception or a fatal error stopped it |

Game code ends the game with a code through the game its scene runs in:

```cpp
void Checker::onUpdate(double deltaTime)
{
  if (time().gameTime() < 60.0)
    return;

  if (sfs::Game* game = scene().tryGame())
    game->quit(allArrived() ? sfs::exitCodes::PASSED : sfs::exitCodes::FAILED);
}
```

Set `SFS_NO_ERROR_DIALOG=1` for an automated run: an error is then only a log
line and an exit code, never a dialog waiting for a click.

## Running without a screen

A **headless run** plays the game with no window, graphics device, audio or
input, as Unreal's `-nullrhi`, Godot's `--headless` and Unity's `-nographics`
do: for tests on a machine without a GPU, servers and batch jobs. From the
player:

```
MyGame --headless --fixed-fps 60
```

From code, give your `Game` the null render backend:

```cpp
std::unique_ptr<sfs::IRenderBackend> MyGame::makeRenderBackend()
{
  return std::make_unique<sfs::NullRenderBackend>();
}
```

or register it with `sfs::registerNullRenderBackend()` and name `"null"` as
the backend to make. A game that asks for a window never falls back to it:
when no backend that shows a picture can start, the game doesn't start.

In a headless run:

- SDL starts without video or audio (fonts still work: text is laid out on
  the CPU), and there's no window: `pixelSize()` and `windowSize()` are the
  size `init()` was given, so UI layout and screen maths have a size; changes
  to the window are ignored;
- no input is read: every frame's `Input` is empty;
- errors are only log lines and an exit code, never a dialog;
- scenes play as in a drawn game, on a `NullRenderer`. It hands out a handle
  for every mesh, material and grass field, as a real renderer does, so mesh
  bounds, a mesh's CPU copy and a grass field's maps work as they do on
  screen, and it keeps no pixels;
- each frame's render pass does only what game code reads: the transform pass
  caches world matrices, the camera follows its entity, and each render module
  prepares what's read of it (`IRenderModule::prepare()`: a grass field's
  maps around the camera). No module updates or emits, nothing is sorted or
  submitted, and nothing is presented: the UI isn't laid out, and since no
  mesh is drawn every animator is posed as one off screen is, every 8th
  update (see [Animation](../animation/index.md)). The ground's
  state is pressed as in a seen game, but no marks are made in it;
- [presentation systems](../../core/ecs/index.md#presentation-systems) are left
  out: the engine, not the game, keeps visual-only work off a headless run.

Mark a system that only presents (an effect, a cosmetic animation) as a
presentation system, and a headless run never runs it. For a rare piece of
visual-only work inside a system that also plays, `graphics().headless()`
tells it inline:

```cpp
void Sparkles::onUpdate(double deltaTime)
{
  if (graphics().headless())
    return; // nobody sees them

  // ...
}
```

`graphics().headless()` is also true in a scene that doesn't render at all.
Gameplay must never depend on either: a headless run plays the same game.
`SFS_HEADLESS_PRESENT=1` (a debug feature) makes a headless run present
anyway, presentation systems, module updates and draws and all (the draws go
to the null renderer), so its state trace can be compared with a plain
headless run's: what the game keeps must be the same. Only the poses of
animated nodes differ (an animator seen there is posed every update), so
game code must not play by where an animation has put a node.

`NullRenderer` is also what a tool uses to load scenes without showing them.

## Fast builds

A Debug build is the one to write and debug a game in, and the slowest to run
it in: unoptimised code that leans on templates and vector maths is several
times slower. For long runs, or many of them, use the optimised
`relwithdebinfo` build of the engine and player, and a game module built
against it:

```
conan install . --build=missing -s build_type=Release -s "&:build_type=RelWithDebInfo"
cmake --preset relwithdebinfo
cmake --build --preset relwithdebinfo-player
```

That puts `SfsPlayer` in `build/RelWithDebInfo/bin` and the engine SDK that
game modules build against in `build/RelWithDebInfo/sdk`. It's optimised and
keeps its symbols, so a crash's stack trace and a debugger still make sense,
and the debug features are compiled in: a project played with `--game` has
them, as in the editor. The dependencies are the Release ones.

Build the game's module against that SDK, in a build folder of its own so it
never replaces the Debug module the editor builds:

```
cmake -S MyGame -B MyGame/.sfs/build/linux-release -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_TOOLCHAIN_FILE=<engine>/build/RelWithDebInfo/generators/conan_toolchain.cmake \
  -DCMAKE_PREFIX_PATH=<engine>/build/RelWithDebInfo/sdk \
  -DSFS_CODEGEN_EXECUTABLE=<engine>/build/RelWithDebInfo/bin/sfs-codegen
cmake --build MyGame/.sfs/build/linux-release
```

and play it with the optimised player:

```
<engine>/build/RelWithDebInfo/bin/SfsPlayer --game MyGame \
  --module MyGame/.sfs/build/linux-release/module/MyGame.so \
  --headless --deterministic --seconds 600 --hash-every 10 --trace trace.txt
```

Add `--profile profile.json` to see where its time goes
([Profiling](../profiling/index.md)).

Afterwards, `cmake --build --preset relwithdebinfo-player` and the module's
`cmake --build` rebuild only what changed.

A deterministic run is the same every time on one build. A Debug build and an
optimised one are different programs, though: the compiler may round a float
calculation differently in each (fusing a multiply and an add, say), and a
game's simulation can grow a last-bit difference into a different run. So
compare runs made with the same build, and record a baseline with the build
its runs will use. On x86-64 that kind of difference is rare, though: when two
builds play differently, or one build changes its play after an unrelated edit
(a log line added), suspect undefined behaviour first, such as memory read
before it is set or a reference to an object that has gone. A run of an
AddressSanitizer and UndefinedBehaviorSanitizer build finds most of it. An
optimised build also logs from Info up: `LOG_DEBUG` lines are written in Debug
builds only.

## Reference

- `engine/runtime/game/game.h`: `Game::setFixedFrameTime`, `Game::quit`,
  `Game::run`, `Game::headless`, `Game::setRunOptions`, `Game::arguments`,
  `sfs::exitCodes`.
- `engine/runtime/game/runOptions.h`: `RunOptions`, the command line.
- `engine/runtime/game/runLimits.h`: `RunLimits`, when a run ends.
- `engine/runtime/game/stateTrace.h`: `StateTrace`, traces and dumps.
- `engine/runtime/serialization/sceneOverride.h`: `SceneOverride`.
- `engine/runtime/rendering/backend/nullRenderBackend.h`: `NullRenderBackend`,
  `registerNullRenderBackend()`.
- `engine/runtime/rendering/nullRenderer.h`: `NullRenderer`.
- `engine/runtime/facilities/graphics.h`: `graphics().headless()`.
- `engine/runtime/game/frameClock.h`: how frames are timed.
- `engine/runtime/facilities/time.h`: the `time()` facility.
- `engine/core/jobs/jobSystem.h`: `JobSystem::LockstepTiming`.
- `engine/runtime/navigation/planScheduler.h`: the planning scheduler.
- `engine/core/logger/logger.h`: `Logger::setClock`, `Logger::update`.
