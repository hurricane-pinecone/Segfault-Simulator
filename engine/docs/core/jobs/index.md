# Fork-join internals

How engine code splits one piece of work across a worker pool and joins it
again before going on. Background jobs, which hand a result back a frame or
more later, are the game's: [Background jobs](../../../../docs/runtime/jobs/index.md).

The code is `engine/include/engine/core/jobs/forkJoin.h` and
`engine/src/core/jobs/forkJoin.cpp`, over `WorkerPool`
(`engine/include/engine/core/jobs/workerPool.h`). Tests:
`engine/tests/core/jobs/forkJoinTests.cpp`.

## Fork

`Fork` is fork-join, as TBB's `task_group` or Cilk's `spawn` and `sync`:
work run beside the code that forked it and joined before that code goes on.

```cpp
Fork side(&pool, [&] { buildIndex(index); });
searchNear(start);  // runs meanwhile
side.join();        // index built, here or on the pool
```

- The work is queued on the pool. Whichever thread gets to it first takes it,
  with one compare-and-swap on its stage (waiting, running, ended): a free
  worker, or the thread that joins.
- `join()` runs the work itself if no worker has started it, and otherwise
  waits for the worker to end it. It never waits for work no thread has
  started, so a pool's own jobs may fork onto that same pool without
  deadlocking it, however busy it is.
- Nothing forked outlives its join (the destructor joins), so the work may
  capture whatever the forking code owns by reference.
- Whichever thread runs it, it's the same work: a result never depends on how
  busy the pool was, and a deterministic run stays deterministic.
- An exception the work throws is kept and thrown again by `join()`; the
  destructor logs it instead.
- `cancel()` drops work no thread has started, or waits for work one has. Work
  that should stop early when it's no longer wanted checks a flag of its own.
- With no pool (`nullptr`), the join runs it.

The queued task holds the shared state, so a worker that takes it after the
`Fork` has run it on the joining thread finds it ended and does nothing.

## Who uses it

The vehicle planner forks the heading-aware heuristic map's build onto the
planning scheduler's pool while the search starts on its 2D part
(`HybridAStar::startHeading()`). The search joins it when it first needs the
map (`HybridAStar::inform()`), and cancels it if the search ends first.
`PlanningState::Settings::workers` names the pool; with none, the map is
built on the search's own thread.
