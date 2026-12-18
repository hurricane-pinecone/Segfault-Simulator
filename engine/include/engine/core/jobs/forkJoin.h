#pragma once

#include <functional>
#include <memory>

namespace sfs
{

class WorkerPool;

/**
 * Work run beside the code that forked it and joined before that code goes
 * on: fork-join, as TBB's task_group or Cilk's spawn and sync. A free thread
 * of a pool runs it if one gets to it first; otherwise the thread that joins
 * runs it itself. Joining never waits for work no thread has started, so a
 * pool's own jobs may fork onto that pool without ever deadlocking it, and
 * nothing forked outlives its join: the work may use whatever the forking
 * code owns. With no pool, the join runs it. Whichever thread runs it, it is
 * the same work, so its result never depends on how busy the pool was.
 *
 * ```cpp
 * Fork side(&pool, [&] { buildIndex(index); });
 * searchNear(start);  // runs meanwhile
 * side.join();        // index built, here or on the pool
 * ```
 *
 * An exception the work throws is thrown again by join().
 */
class Fork
{
public:
  /** Nothing to run: joining it returns at once. */
  Fork() = default;

  /**
   * Forks work onto a pool.
   * @param pool the pool a free thread of which may run it; null: the join
   * runs it
   * @param work what to run
   */
  Fork(WorkerPool* pool, std::move_only_function<void()> work);

  Fork(const Fork&) = delete;

  Fork(Fork&& other) noexcept = default;

  /** Joins it, if it hasn't been; an exception from the work is logged. */
  ~Fork();

  Fork& operator=(const Fork&) = delete;

  /**
   * Joins what it holds, then takes the other's work.
   * @param other the fork taken
   * @return this
   */
  Fork& operator=(Fork&& other) noexcept;

  /**
   * Drops the work if no thread has started it, else waits for it to end:
   * for work no longer wanted (a flag of its own tells it to stop early).
   * Its exception, if it threw, is dropped.
   */
  void cancel();

  /**
   * Whether it's over: run, cancelled, or holding nothing.
   * @return true when joining it won't run or wait
   */
  bool done() const;

  /**
   * Runs the work here if no thread has started it, else waits for it to
   * end. Joining again does nothing.
   * @throws whatever the work threw
   */
  void join();

private:
  struct Shared;

  /** What it shares with the pool's job; null once joined. */
  std::shared_ptr<Shared> m_shared;
};

} // namespace sfs
