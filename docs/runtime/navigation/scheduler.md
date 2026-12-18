# Planning scheduler

Every path job of a scene goes through ONE scheduler: `sfs::nav::PlanScheduler`
(`engine/runtime/navigation/planScheduler.h`). `NavigationSystem` owns it,
and game code gets it from the navigation facility,
`navigation().scheduler()` (a `std::shared_ptr`); its fleet's plans (trips,
wait spots, look-ahead), the coarse graph build and a game's own planning
(an area's sweep, turns, line-ups) all go through it. There are no other
planning pools. Ask for it where it's used rather than keeping a copy of it
anywhere: a game that keeps job handles beyond a frame (a route's job, a
sweep's) keeps them with a `weak_ptr` to the scheduler, so a handle
dropped after the scene's gone cancels nothing that isn't there.

The problem it solves: with separate first-in-first-out pools, one vehicle's
long job (a 20 s search over many candidates) held a thread while another vehicle's 50 ms turn
waited behind it. The scheduler runs everything at once, splits work into
small tasks, and serves whatever is needed soonest, with a fair turn per
vehicle.

## Workers

The scheduler has no threads of its own: its tasks run on its job system's
workers (`Settings::jobs`; `NavigationSystem` gives its scene's, which runs on
the game's one pool, so planning, asset loads and a game's `jobs()` share the
cores). The pool's threads run below normal priority
(`lowerThisThreadPriority()`, `engine/core/util/threadPriority.h`): they may
use every core they're given, but never take a time slice the game's or the
renderer's thread is waiting for. A scheduler made with no `Settings::jobs`
(a tool, a test) makes a job system of its own; it never runs in lockstep
and, told of no frame boundary, starts deferred look-ahead work at the next
submit or finish rather than the next frame.

At most `Settings::threads` tasks run at once (0: `hardware threads - 2`, at
least 2, `PlanScheduler::defaultThreads()`). No owner (an agent) holds more
than `threads - reserve` of them at once, so another's short job always finds
a worker, however long this one's steps take. `Settings::now` is the clock it
goes by: the scene's `time().realNow()` (virtual under fixed frames), the
steady clock when empty, or a test's own.

## Jobs, steps and legs

A job is a step function the scheduler calls again and again until it returns
`Step::Done`: one leg, one pass, one candidate per call. Between two steps a
worker may take another job's task, so a long job never blocks a short one.

```cpp
nav::PlanScheduler& s = nav->scheduler();
nav::PlanScheduler::Request r;
r.owner = agentId;                 // the fair turn is per owner
r.label = "Sweeper 1: sweeping";   // for the log; its kind, "sweeping", for the profiler
r.deadline = nav::PlanScheduler::Deadline::in(gameSecondsOfPathLeft);
r.step = [state](nav::PlanScheduler::Context& ctx) {
  ctx.publish(planNextPass(*state)); // a leg: streamed, never changed
  return state->more() ? nav::PlanScheduler::Step::More
                       : nav::PlanScheduler::Step::Done;
};
const auto job = s.submit(std::move(r));

// Main thread, each frame: the legs published since last time, in order.
nav::PlanScheduler::Collected c = s.collect(job);
for (const std::any& leg : c.legs)
  drive(std::any_cast<const Pass&>(leg));
```

- **Streaming.** `publish()` hands a leg over as soon as it's ready; legs come
  out of `collect()` in the order published, each once, and a published leg
  never changes. A finished job (`Done` or `Failed`) is forgotten once it's
  collected with nothing left.
- **Deadlines.** `Request::deadline` is a `PlanScheduler::Deadline`: now by
  default (a standing agent), `Deadline::in(gameSeconds)` for game seconds
  from when it's submitted, turned into real time at the game's pace
  (`Settings::pace`, the scene's `time().pace()`, never slower than
  `Settings::slowestPace`), or a moment on the scheduler's clock (a
  `Clock::time_point` converts). Game code never turns game time into real
  time itself.
- **Labels.** `Request::label` names a job in the log ("Sweeper 1:
  sweeping"). What follows its last `": "`, or all of it without one, is the
  job's kind: the [profiler](../profiling/index.md) times its tasks, forks
  included, as `job/<kind>` (`job/sweeping`), so each kind of planning shows
  as a row of its own; a job with an empty label is timed as
  `job/nav::PlanScheduler`.
- **One-step jobs.** `submitOne(owner, label, deadline, work)` publishes the
  one result of `work`. `nav::vehicle::submitPlan(scheduler, owner, label,
  deadline, PlanRequest)` is one vehicle plan: its leg is the `PlanResult`
  `planNow()` gives (same function, same answer), never the clear way so far.
- **Parallel tasks inside a job.** A step may `fork()` tasks that run on any
  free workers (a search's candidates, tried side by side); the job's next step runs
  once they have all finished (and picks the best, exactly as it would one
  after another).
- **Cancel.** `cancel(job)`: its queued tasks never run, a running step sees
  `ctx.cancelled()` (pass `ctx.cancelFlag()` as a `PlanRequest::cancel`) and
  nothing more is published.
- **Wanted.** `Request::wanted`, if set, is asked (under the scheduler's
  lock) before each of the job's tasks is taken; once it says no, the job is
  cancelled and runs no further step. A job responding to a request keeps
  its [Responder](../../core/events/index.md#requests-and-responses) and sets
  `r.wanted = [responder] { return !responder.superseded(); };`, so a newer
  request, a cancel or the entity's destruction stops it. Keep it a cheap check.
- **Answering through a Responder.** A job that answers its request with the
  Responder it copied (`progress()`, `respond()`, `fail()` from the worker)
  is never collected, so it sets `r.collected = false`: the scheduler forgets
  it as it ends (`Done`, `Failed` or cancelled), letting go of what its step
  holds on a worker, and `state()` gives `Unknown` from then on. Left at its
  default (`true`), a finished job waits for its `collect()`. A
  [service](../../core/services/index.md#a-planner) planning this way uses the
  scene's scheduler.
- **Errors.** A step that throws is caught and logged (`LOG_ERROR`), its job
  ends `Failed`; nothing escapes into the game loop.
- **Letting go off the game thread.** `release(object)` hands something heavy
  (a finished plan's copy of the world, its checkers) to a worker, which drops
  the last hold on it: freeing it never costs the game thread. A job forgotten
  by `collect()` (finished), as it ends uncollected, or by `cancel()` is let
  go the same way. Make heavy
  per-job state on the worker too (in the job's first step), so the game
  thread's part of planning is only handing requests over and taking legs in.

## Which task goes next

When a worker is free it takes, in order:

1. **Escalated** tasks first: a queued task that will miss its deadline (now +
   its expected step time is past it) has its deadline made now. The expected
   step time starts at `Request::estimate` and is measured as the job runs.
2. Then the **owner with fewer tasks running** (a fair turn per vehicle).
3. Then the **earliest deadline**, then the order asked.

The deadline is when the result is needed by: now for a standing vehicle,
otherwise when it runs out of known path. `setDeadline(job, deadline)`
changes it (a vehicle stopped early).

**Overload.** Look-ahead jobs (`Request::lookAhead`: the next leg of a vehicle
with plenty of path left) are shed first: one with more than
`Settings::shedSlack` seconds to spare isn't started while that would leave
fewer than `Settings::reserve` workers free. It starts when the load drops, or
when its deadline comes close (and is escalated if it's then going to miss).

## Missed deadlines

- Nothing unplanned is ever driven. A vehicle whose next leg is late eases off
  and stands at the end of what it has: the speed profile's normal stop. It
  pulls away when the leg comes in.
- No partial legs: a search's "clear way so far" is never published or driven.
- Every leg published after its job's deadline is a miss: counted in `stats()`
  (`misses`, `latestMiss`) and logged once it's over `Settings::logLateAfter`
  (0.25 s) with the real seconds it was late, which is how long the vehicle
  stood waiting for it:
  `Planning: 'agent 3: trip' leg 1 came 0.41 s after it was needed (0.41 s after it was asked)`.
- No way at all is not a miss: the planner proves `Blocked` and the agent's
  usual handling (wait, plan again, report blocked) applies.
- Standing while a route is still being planned is not a failure.

## Look-ahead

`nav::Fleet::planAhead(id, ask)` (`navigation().planAhead(entity, ask)`)
plans an agent's next way from where its current path ends (its last sample's
pose and hitch), needed by when it gets there: its speed profile's game
seconds left, `Deadline::in()`, which the scheduler turns into real time at
the game's pace. `ahead(id)` hands the finished
plan over once (none meanwhile); the game drives it with `setPath()` when the
current path ends. One look-ahead per agent at a time: a new one replaces it.

## Deterministic mode (lockstep)

When its job system runs in lockstep (`SceneBackends::lockstep`, a
[deterministic run](../headless/index.md#background-jobs)'s), the scheduler plays the same policy
over virtual time, so a run's plans, and when each is delivered, are the same
on every machine and with any number of real threads. Game code changes
nothing and never checks for it.

- **Virtual clock.** The scheduler's now is the scene's `time().realNow()`,
  which under fixed frames counts the fixed frame times. At each frame
  boundary (`JobSystem::deliver()`, before the scene's systems run) it plays
  its queue on to that instant.
- **Virtual workers.** It has `LockstepTiming::workers` workers (default 4),
  set by the host (`SceneBackends::lockstep`; `--plan-workers`), whatever the pool's real
  threads: those change only how fast a frame runs.
- **Start and end.** A free virtual worker picks a task at a virtual instant
  by the usual policy. The task runs at once, for real; the tasks starting at
  one instant run in parallel and the boundary waits for them. What it did is
  held, by the same capture a lockstep job's sends use, and committed at its
  virtual end, in (time, task order) order: its legs, its forks, its next
  step, its sends and responses, its log lines and the jobs it submits.
- **Latency.** How long a task takes in virtual time is
  `LockstepTiming::latency`: `Zero` (the default: a job and all its steps are
  done by the next frame) or `Estimate`, the task's `Request::estimate` times
  `LockstepTiming::scale`, varied by up to `LockstepTiming::jitter` either way
  by a draw from `LockstepTiming::seed` and the task, the same each run.
- **Escalation and shedding** go by virtual time, the expected step time
  being the latency's (no measurement).
- **Cancel and wanted** apply at virtual instants: `cancel()` and a no from
  `Request::wanted` drop a task under way whole at its end (nothing it did is
  seen), and its cancel flag is never raised while it runs. A
  `Responder::superseded()` read in a step is as the request stood at the
  boundary the task started at: the game waits there while it runs.
- **Submits from a step** are queued, in order, at that step's virtual end;
  `submit()` gives their ids at once.

A lockstep step must never wait for the game (it runs while the game waits
for it), and a step that returns `More` with nothing between its calls plays
round at one virtual instant: give each a cost (`Estimate`) or let it finish.

## Tests

`engine/tests/runtime/navigation/schedulerTests.cpp`: earliest deadline first,
escalation of a job that will miss, fairness (one owner's work, parallel tasks
included, never holds every worker), streaming order, cancel, look-ahead
shedding under load, parallel tasks inside a job, errors and misses. They hold
however fast the machine runs: the schedulers go by a test clock
(`Settings::now`) that only moves when a test moves it, and the tests wait on
what they check, never for a while. The lockstep tests check that 1 and 8
real threads deliver the same legs at the same frames, that escalation,
shedding and a game-seconds deadline go by virtual time, that a cancelled task
delivers nothing, that the jitter is the same for a seed and that the
`Estimate` latency delays delivery by the estimate.
`fleetTests` checks no partial leg is ever driven and the look-ahead hand-over;
`navigationSystemTests` that a lockstep scene drives the same on 1 and 8 real
threads.
