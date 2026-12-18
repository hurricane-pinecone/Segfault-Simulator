#pragma once

#include "engine/core/util/uniqueFunction.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace sfs
{

/**
 * A few threads that run jobs in the background, oldest first: slow work
 * (reading and decoding files, drawing previews) kept off the main thread.
 * A job hands its result back itself, e.g. into a queue the main thread
 * drains; nothing here touches the game or the GPU. Game code submits work
 * through the `jobs()` facility (JobSystem), which runs on one of these. Its
 * threads run below normal priority (lowerThisThreadPriority()), so they
 * never take a time slice the game's or the renderer's thread is waiting for.
 *
 * Destroying the pool drops the jobs not yet started (destroying them unrun)
 * and waits for the running ones to finish. A job that throws is logged, and
 * the pool carries on.
 */
class WorkerPool
{
public:
  /** @param threads how many threads run jobs (at least one) */
  explicit WorkerPool(unsigned threads = 2);

  WorkerPool(const WorkerPool&) = delete;

  ~WorkerPool();

  WorkerPool& operator=(const WorkerPool&) = delete;

  /** Jobs queued or running. */
  std::size_t pending() const;

  /**
   * Queues a job, to run on the first free thread. Any thread.
   * @param job what to run; it may be move-only
   */
  void submit(UniqueFunction<void()> job);

  /**
   * How many threads run its jobs.
   * @return the threads, at least one
   */
  inline std::size_t threads() const { return m_threads.size(); }

private:
  // A thread's loop: the oldest job, until the pool stops.
  void run();

  // Guards the queue, the running count and stopping.
  mutable std::mutex m_mutex;
  std::deque<UniqueFunction<void()>> m_queue;
  std::size_t m_running = 0;
  bool m_stopping = false;
  std::vector<std::thread> m_threads;
  std::condition_variable m_wake;
};

} // namespace sfs
