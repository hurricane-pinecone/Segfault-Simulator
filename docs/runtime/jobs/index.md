# Background jobs

Some work takes longer than a frame can spare: a path search over a big map,
a level chunk generated ahead of the player, a navmesh baked again after a
wall was built. Run it on the frame's thread and the game hitches. A
**background job** runs it on one of the engine's worker threads instead, and
the game picks up its result when it's ready, as Unity's C# Job System and
Unreal's `UE::Tasks` do.

The game has one pool of worker threads (one fewer than the machine's cores,
at least one) that every scene's `jobs()` facility runs its jobs on, so a
second scene adds no threads. Systems, services, game objects and scenes
reach it as `jobs()`. A scene made without a game (a tool's, or a test's) has
a pool of its own, made the first time a job is submitted.

```cpp
#include <sfs/sfs.h>

class ChunkSystem : public sfs::System
{
protected:
  void create() override { registerComponent<Chunk>(); }

  void update(double) override
  {
    for (auto [entity, chunk] : getEntities<Chunk>())
    {
      // Started: build it off the frame, from a copy of what it needs.
      if (!chunk.building.valid() && !chunk.built)
      {
        chunk.building = jobs().submit([seed = chunk.seed, size = chunk.size]
                                       { return generateTerrain(seed, size); });
        continue;
      }

      // Ready: take it in.
      if (chunk.building.ready())
      {
        chunk.heights = chunk.building.take();
        chunk.built = true;
      }
    }
  }
};
```

## Submitting a job

`jobs().submit(job)` queues a callable that takes no arguments and returns its
result (or nothing), and hands back an `sfs::AsyncResult<T>` for it at once.
The job runs on a worker thread as soon as one is free.

An `AsyncResult<T>` is move-only, like `std::future`:

| Call | What it does |
| --- | --- |
| `valid()` | whether it stands for a job (a default one doesn't) |
| `ready()` | whether the job's result is there; never waits |
| `get()` | the result, waiting for it if it isn't ready yet |
| `take()` | moves the result out, waiting if need be; the `AsyncResult` stands for no job after |
| `wait()` | waits until the job has run (for tests and tools: in a game, poll `ready()` instead) |
| `failed()` | once ready, whether the job threw or was dropped |

Check `ready()` each frame and take the result when it's there: `get()` and
`take()` on a job that isn't ready stop the frame until it is.

A result type must be default-constructible (or `void`): a job that fails
gives the default.

## What a job may touch

A job runs on another thread while the game goes on, so it must not read or
change the scene: no entities, components, scene data or facilities. Give it
copies of what it needs (capture them by value), or data that nothing changes
while it runs (a `std::shared_ptr<const T>` to a shared map, say), and give the
game what it made through its result.

A job may also tell the game things through the event API's thread-safe parts:

- a **responder** answers a request
  (`responder.respond(...)`, `progress(...)`): a service handling a request in
  its handler can hand the `Responder` to a job and answer when the work is
  done (see [events](../../core/events/index.md));
- a **broadcast** sends news (`EventBroadcast<T>::send()`), kept as a member
  and copied into the job;
- the **log** (`LOG_INFO`, `LOG_WARN`, `LOG_ERROR`);
- and it may submit more jobs.

## When a job fails

A job that throws is caught on its worker: its message is logged as an error,
its result is the default, and `failed()` says so. A job the scene drops
(below) is failed too. Nothing else stops: the game goes on, and decides what a
failed result means (keep the last one, try again).

## When the scene ends

A scene's jobs end with it: jobs not yet started are dropped (their results
ready and failed), and the scene waits for the ones running to finish before it
lets go of its entities. A job submitted once the scene is ending is failed at
once.

## Deterministic runs

A job's real duration differs from run to run and machine to machine, so in a
normal game a result is ready on whatever frame it happens to finish. For a run
that must play the same every time (a test or a replay on
[fixed frames](../headless/index.md)), the scene runs its jobs in
**lockstep**: the host makes it so (`SceneBackends::lockstep`, which a game run
with `--deterministic` sets for every scene it makes), and game code is the
same either way:

- a job submitted on frame *k* is ready at the start of frame *k* + 1, exactly:
  the frame waits for it if it's still running, and it isn't ready a moment
  sooner if it finished early;
- what the job told the game (its responses, news and log lines) is held while
  it runs and handed on at that same moment, before the frame's events are
  taken in, job by job in the order they were submitted, and in each job in the
  order it sent them;
- a job a job submits starts once its parent is delivered, and is ready the
  frame after that.

So in lockstep the game sees the same thing on the same frame in every run,
whichever thread ran what and however long it took. A normal run holds
nothing back: a job's results, answers and log lines arrive as soon as it
makes them.

Inside a job in lockstep, `Responder::superseded()` is always false (whether a
request was asked again depends on when the job happens to run): don't wait in
a job for a request to be superseded, and its responses to a superseded request
are dropped as it's delivered. Work that should stop once its request is
superseded goes on the [planning scheduler](../navigation/scheduler.md) with
`Request::wanted`: its tasks run while the game waits at a frame boundary, so
there `superseded()` reads the request as it stood at that boundary, the same
in every run.

## Without a scene

A registry with no scene (a unit test's, say) has no worker threads:
`facility::Jobs::in(&registry).submit(job)` runs the job at once, on the caller,
and returns it ready.
