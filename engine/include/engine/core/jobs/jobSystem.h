#pragma once

#include "engine/core/jobs/asyncResult.h"
#include "engine/core/util/profiling.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace sfs
{

class WorkerPool;

/**
 * A scene's background jobs (the `jobs()` facility, docs/runtime/jobs): each
 * runs on a worker thread and hands back an AsyncResult. Its threads start
 * with its first job.
 *
 * Its jobs run on a WorkerPool: the one its host shares between scenes (a
 * Game's), or, with none, one of its own made with its first job.
 *
 * In a normal run a result is ready as soon as its job has run. In a lockstep
 * run (setLockstep(), the deterministic mode a host turns on) a job submitted
 * during frame k is ready at frame k+1's boundary (deliver()), exactly: the
 * boundary waits for the frame's jobs, which run in parallel meanwhile, and
 * what each sent, logged and submitted as it ran is committed then, job by job
 * in the order they were submitted (detail::JobCapture). Results and what jobs
 * do then never depend on how fast the threads ran. Game code never asks
 * which run it's in.
 *
 * An engine scheduler that queues its own tasks (nav::PlanScheduler) runs
 * them on the same workers (workers(), runNow()) and is told of each frame
 * boundary (attach()), so in a lockstep run its work is delivered there too,
 * over virtual time (LockstepTiming): one mechanism, the job system's
 * captures and boundary, at a finer grain.
 *
 * Memory: a job is one allocation (its state, callable and result together);
 * the lockstep list and the boundary's list of clients keep their room from
 * frame to frame.
 */
class JobSystem
{
public:
  /**
   * An engine scheduler told of each frame boundary: one that runs its own
   * tasks on the job system's workers and, in a lockstep run, delivers them
   * at the boundary as the job system does its jobs.
   */
  class Client
  {
  public:
    virtual ~Client() = default;

    /**
     * The frame boundary, after the job system's own jobs are delivered, on
     * the thread that owns the scene; in lockstep runs and normal ones.
     */
    virtual void atFrameBoundary() = 0;
  };

  /**
   * How a lockstep run times work a scheduler plays over virtual time: how
   * many tasks run at once and how long each takes. The host's settings, as
   * the lockstep setting is; never measured, so the same in every run.
   */
  struct LockstepTiming
  {
    /** How long a task takes in virtual time. */
    enum class Latency : uint8_t
    {
      /** No time: a job and all its steps are done by the next frame. */
      Zero,
      /** The estimate its submitter gave, times `scale`. */
      Estimate
    };

    /**
     * How much each task's time is varied: by a factor between 1 - jitter
     * and 1 + jitter (0 to 1), drawn from `seed` and the task; 0: none.
     */
    double jitter = 0.0;
    /** How long a task takes. */
    Latency latency = Latency::Zero;
    /** What estimates are multiplied by (Latency::Estimate). */
    double scale = 1.0;
    /** Seeds the jitter: a seed varies each task the same in every run. */
    uint64_t seed = 0;
    /**
     * How many tasks a scheduler runs at once: virtual workers, the same on
     * every machine whatever its real threads.
     */
    unsigned workers = 4;
  };

  /**
   * Runs its jobs on a pool of its own, made with the first job.
   * @param threads how many threads the pool has (0: workerThreads())
   */
  explicit JobSystem(unsigned threads = 0);

  /**
   * Runs its jobs on a pool shared with other job systems.
   * @param workers the pool, outliving this; null: a pool of its own, as
   *        JobSystem()
   */
  explicit JobSystem(WorkerPool* workers);

  JobSystem(const JobSystem&) = delete;

  /** Stops it (stop()). */
  ~JobSystem();

  JobSystem& operator=(const JobSystem&) = delete;

  /**
   * Tells a scheduler of each frame boundary (Client::atFrameBoundary()),
   * after those attached before it, until it's detached. On the thread that
   * owns the scene.
   * @param client the scheduler, detached before it goes
   */
  void attach(Client& client);

  /**
   * The frame boundary, on the thread that owns the scene: in a lockstep run,
   * waits for the jobs submitted since the last one, commits what each held
   * back in submission order, and makes their results ready; then tells the
   * attached schedulers, which deliver their own work in a lockstep run.
   */
  void deliver();

  /**
   * Stops telling a scheduler of the frame boundaries.
   * @param client a scheduler attached before
   */
  void detach(Client& client);

  /** @return whether jobs run in lockstep (setLockstep()) */
  bool lockstep() const;

  /** @return how a lockstep run times a scheduler's work */
  LockstepTiming lockstepTiming() const;

  /**
   * Runs jobs on the workers at once, in parallel, whatever the lockstep
   * setting, and waits for them all: a lockstep scheduler's tasks that start
   * at one virtual instant. What each sends, logs and submits is held in its
   * capture (detail::JobCapture) for the caller to commit at the task's
   * virtual end; their results are never made ready. After stop() they're
   * dropped unrun (ready and failed). On the thread that owns the scene.
   * @param jobs the jobs, made with detail::makeJob()
   */
  void runNow(std::span<const std::shared_ptr<detail::JobState>> jobs);

  /**
   * Runs jobs in lockstep, or not, from the next one submitted. A host's
   * setting (a deterministic run); game code never reads it.
   * @param lockstep whether a job's result and side effects wait for the
   *        frame boundary after it was submitted
   */
  void setLockstep(bool lockstep);

  /**
   * Sets how a lockstep run times a scheduler's work, from its next frame
   * boundary. A host's setting, with setLockstep().
   * @param timing the virtual workers and how long a task takes
   */
  void setLockstepTiming(const LockstepTiming& timing);

  /**
   * Drops the jobs not started yet (their results ready and failed when it
   * returns) and waits for the running ones; later submits are dropped too. Its
   * scene does this before what jobs may read goes. Its workers stay till it
   * goes, for the schedulers still running tasks on them.
   */
  void stop();

  /**
   * Runs a job on a worker thread. Its callable takes copies of what it reads
   * (a snapshot, shared immutable data), never a reference to game state that
   * changes while it runs. Any thread; a job submitted from a lockstep job
   * starts once that one is delivered.
   * @param job what to run; its result type must be void or
   *        default-constructible
   * @param marker the profiler's name its run is timed under
   *        (profiling::marker()); null: "job"
   * @return its result, ready later
   */
  template <typename TFunction>
  AsyncResult<detail::JobResultOf<TFunction>>
  submit(TFunction&& job, const profiling::Marker* marker = nullptr)
  {
    auto state = detail::makeJob(std::forward<TFunction>(job));
    state->setMarker(marker);
    enqueue(state);
    return AsyncResult<detail::JobResultOf<TFunction>>(std::move(state));
  }

  /**
   * The pool its jobs run on, made now if it's its own and not made yet: for
   * a scheduler that queues its own tasks there. It lives as long as the job
   * system.
   * @return the pool
   */
  WorkerPool& workers();

  /**
   * The threads a pool for jobs has by default: one fewer than the machine
   * has, at least one, so the main thread keeps a core.
   * @return how many threads
   */
  static unsigned workerThreads();

private:
  // Which of its jobs are running, shared with each job it hands a pool, so
  // stop() can wait for them and drop the rest, whoever owns the pool.
  struct Lifetime;
  // A job as a worker holds it: run once, or dropped unrun when its job
  // system stops first.
  struct Run;

  // Starts a job, or holds its start for the delivery of the lockstep job
  // submitting it.
  void enqueue(std::shared_ptr<detail::JobState> job);
  // The pool, made if it's its own and not made yet. Under m_mutex.
  WorkerPool& poolLocked();
  // Hands a job to the workers (and to the lockstep list).
  void start(std::shared_ptr<detail::JobState> job);

  // The schedulers told of each frame boundary, in the order attached.
  std::vector<Client*> m_clients;
  // deliver()'s list of the frame's lockstep jobs, its room reused.
  std::vector<std::shared_ptr<detail::JobState>> m_delivering;
  // deliver()'s copy of m_clients, its room reused.
  std::vector<Client*> m_deliveringClients;
  std::shared_ptr<Lifetime> m_lifetime;
  bool m_lockstep = false;
  // Lockstep jobs started so far: the next one's place among them
  // (detail::JobCapture::ordinal()).
  uint64_t m_lockstepStarted = 0;
  LockstepTiming m_lockstepTiming;
  // Guards the lockstep list and timing, the clients, its own pool and
  // stopping.
  mutable std::mutex m_mutex;
  // Its own pool, made with the first job when it shares none.
  std::unique_ptr<WorkerPool> m_ownPool;
  // Lockstep jobs submitted since the last deliver(), in submission order.
  std::vector<std::shared_ptr<detail::JobState>> m_pending;
  bool m_stopping = false;
  // Its own pool's threads.
  unsigned m_threads = 1;
  // The pool its jobs run on: the shared one, or m_ownPool once made.
  WorkerPool* m_workers = nullptr;
};

} // namespace sfs
