#pragma once

#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobCapture.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/util/profiling.h"

#include <any>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace sfs
{
class WorkerPool;
} // namespace sfs

namespace sfs::nav
{

/**
 * THE planning scheduler: every path request of a scene goes through it
 * (NavigationSystem owns it; nav::Fleet, a game's own planning and the coarse
 * graph build all submit to it). Work is split into small tasks: a job is a
 * step function the scheduler calls again and again (one leg, one pass, one
 * candidate per call) until it says it's done, and between two steps a
 * worker may take up another job's, so one owner's long job never holds
 * another's short one up.
 *
 * Which task a free worker takes:
 * - Each job carries the time it's NEEDED BY (its deadline: now for a
 *   standing agent, else when it runs out of known path). A queued task that
 *   will miss it (now + its expected step time past the deadline) is
 *   ESCALATED: it goes ahead of every task that isn't.
 * - Then a fair turn per owner (an agent): an owner with fewer tasks running
 *   goes first, and no owner holds more than (workers - reserve) at once, so
 *   another's short job always finds one free.
 * - Then earliest deadline first (then the order asked).
 * - Look-ahead jobs (the next leg of an agent with plenty of path left) are
 *   shed first under load: one with more than Settings::shedSlack seconds to
 *   spare isn't started while that would leave fewer than Settings::reserve
 *   workers free for what's asked next; it runs when the load drops or its
 *   deadline comes close (then, if it's going to miss, escalated as any).
 *
 * A job's legs are STREAMED: it publishes each one as it's ready, in order;
 * a published leg never changes. The consumer collects them on its own
 * thread (collect(): the legs since the last call). A leg published after
 * its job's deadline is a miss: counted, and logged with the seconds it was
 * late once that's over Settings::logLateAfter.
 *
 * A step may fork tasks that run in parallel (a search's candidates): the
 * job's next step runs once they've all finished. Errors thrown by a step or
 * a forked task are caught, logged and end the job (Failed); nothing escapes
 * into the game loop.
 *
 * Its tasks run on its job system's workers (Settings::jobs: the scene's,
 * which shares the game's one pool), never threads of its own. In a normal
 * run a task starts as soon as the policy gives it a worker and its results
 * are seen as it makes them. In a lockstep run (the job system's, a
 * deterministic run's) the same policy plays over virtual time instead, at
 * each frame boundary (JobSystem::Client): there are LockstepTiming::workers
 * virtual workers, a free one picks a task at a virtual instant, the task
 * runs at once for real (those started together in parallel, the boundary
 * waiting for them), and what it did (its legs, forks, next step, sends, log
 * lines and submits) is held and committed at its virtual end, by the
 * LockstepTiming's latency, in (time, task order) order. Cancel and wanted()
 * are applied at virtual instants, and a task's cancel flag is never raised
 * while it runs, so results never depend on the real threads. A lockstep
 * task never waits for the game (it runs while the game waits for it).
 *
 * Memory: a job is one allocation, a task another (its place in the queue);
 * a lockstep task's run holds what it held back till its virtual end. The
 * queue, the batch and the in-flight list keep their room.
 */
class PlanScheduler : private JobSystem::Client
{
public:
  using Clock = std::chrono::steady_clock;
  using JobId = uint64_t;

  class Context;

  /**
   * When a job is needed by: a moment on the scheduler's clock, or game
   * seconds from when it's submitted, turned into real time at the game's
   * pace (Settings::pace), so game code never converts game time into real
   * time itself. The default is now.
   */
  class Deadline
  {
  public:
    /** Needed now. */
    Deadline() = default;

    /**
     * Needed by a moment on the scheduler's clock.
     * @param at the moment
     */
    Deadline(Clock::time_point at);

    /**
     * Needed in so many game seconds from when it's submitted.
     * @param gameSeconds the game seconds (0: now)
     * @return the deadline
     */
    static Deadline in(double gameSeconds);

  private:
    friend class PlanScheduler;

    std::optional<Clock::time_point> m_at;
    double m_in = 0.0;
  };

  /** What a scheduler is given. */
  struct Settings
  {
    /**
     * The job system its tasks run on, whose lockstep setting it follows and
     * whose frame boundary tells it (NavigationSystem gives its scene's);
     * outliving the scheduler. Null: one of its own, with `threads` threads,
     * never in lockstep and never told of a frame boundary.
     */
    JobSystem* jobs = nullptr;
    /** Seconds late a miss is logged from (all are counted). */
    float logLateAfter = 0.25f;
    /**
     * The time it goes by: the scene's `time().realNow()`, virtual under
     * fixed frames; empty for the steady clock. A test gives its own.
     */
    std::function<Clock::time_point()> now;
    /**
     * The game seconds a real second now (`time().pace()`), turning a
     * Deadline::in() into real time; empty for 1.
     */
    std::function<double()> pace;
    /** Workers look-ahead work leaves free. */
    unsigned reserve = 1;
    /** Seconds to spare a look-ahead job may be deferred with. */
    float shedSlack = 5.0f;
    /**
     * The slowest pace a game-seconds deadline is turned into real time at,
     * so a paused game's deadline is far off rather than never.
     */
    double slowestPace = 1e-3;
    /**
     * How many tasks run at once in a normal run (0: defaultThreads()). A
     * lockstep run's are its virtual workers, LockstepTiming::workers.
     */
    unsigned threads = 0;
  };

  enum class Step
  {
    /** Call me again. */
    More,
    Done,
  };

  struct Request
  {
    /**
     * Whether its owner collects it (collect()), which forgets a finished
     * job. False for a job that answers through a Responder and is never
     * collected: it's forgotten as it ends (Done, Failed or cancelled), what
     * it holds let go on a worker as release() does, and state() gives
     * Unknown from then on.
     */
    bool collected = true;
    /** When it's needed by. */
    Deadline deadline;
    /**
     * Seconds a step is expected to take: in a normal run, measured from
     * there as the job runs; in a lockstep run with Latency::Estimate, how
     * long each of its tasks takes (times LockstepTiming::scale).
     */
    float estimate = 0.05f;
    /**
     * For the log ("Sweeper 1: travel"). What follows its last ": ", or all
     * of it without one, is its kind ("travel"): the profiler times its
     * tasks as `job/<kind>`, `job/nav::PlanScheduler` for an empty one.
     */
    std::string label;
    /** Whether it's shed first under load. */
    bool lookAhead = false;
    /** Whose it is (an agent's id): the fair turn is per owner. */
    uint64_t owner = 0;
    /** One step of the job. */
    std::function<Step(Context&)> step;
    /**
     * Whether the job is still wanted, asked (under the scheduler's lock)
     * for each of its queued tasks whenever a worker looks for a task: on a
     * worker in a normal run, at the virtual instant on the scene's thread
     * in a lockstep one. Once it says no, or throws (logged), the job is
     * cancelled and runs no further step. Keep it to a cheap check, such as
     * `[responder] { return !responder.superseded(); }` for a job
     * responding to a request. Empty: always wanted.
     */
    std::function<bool()> wanted;
  };

  enum class State
  {
    /**
     * No such job (never was, cancelled, finished and collected, or
     * finished uncollected: Request::collected false).
     */
    Unknown,
    Queued,
    Running,
    Done,
    Failed,
  };

  struct Collected
  {
    /** The job's state. */
    State state = State::Unknown;
    /** Legs published since the last collect(). */
    std::vector<std::any> legs;
  };

  struct Stats
  {
    /** Look-ahead tasks held back under load (once each). */
    uint64_t deferred = 0;
    /** Tasks moved to the top: going to miss. */
    uint64_t escalated = 0;
    /** Forked tasks run. */
    uint64_t forks = 0;
    /** Jobs submitted. */
    uint64_t jobs = 0;
    /** The most seconds late any leg was. */
    double latestMiss = 0.0;
    /** Legs published after their deadline. */
    uint64_t misses = 0;
    /** Steps run. */
    uint64_t steps = 0;
  };

  PlanScheduler();

  explicit PlanScheduler(Settings settings);

  PlanScheduler(const PlanScheduler&) = delete;

  /** Cancels every job and waits for the running steps to end. */
  ~PlanScheduler() override;

  PlanScheduler& operator=(const PlanScheduler&) = delete;

  /**
   * Drops a job: its queued tasks never run, a running step is told to stop
   * (in a normal run), and in a lockstep run a task under way in virtual time
   * is dropped whole at its end.
   * @param job the job
   */
  void cancel(JobId job);

  /**
   * The legs since the last call, and its state. A finished job (Done or
   * Failed) is forgotten once it's collected with nothing left.
   * @param job the job
   * @return its state and new legs
   */
  Collected collect(JobId job);

  /**
   * The number of tasks run at once in a normal run on this machine.
   * @return hardware threads - 2, at least 2
   */
  static unsigned defaultThreads();

  /** @return tasks queued or running (in a lockstep run, in virtual time) */
  std::size_t pending() const;

  /**
   * Lets go of something heavy without freeing it on this thread (the game
   * thread): a worker drops the last hold on it (a finished plan's copy of
   * the world, its checkers). Thread-safe. A job forgotten here (collected
   * finished, finished uncollected, or cancelled) is let go the same way.
   * @param object what to let go
   */
  void release(std::shared_ptr<const void> object);

  /**
   * Needed sooner (or later) than asked: an agent stopped early.
   * @param job the job
   * @param deadline when it's needed by now
   */
  void setDeadline(JobId job, Deadline deadline);

  /** @return what it was given */
  inline const Settings& settings() const { return m_settings; }

  /**
   * @param job the job
   * @return its state
   */
  State state(JobId job) const;

  /** @return what it has done so far */
  Stats stats() const;

  /**
   * Starts a job. Any thread. One submitted from a lockstep task or job is
   * queued at that one's delivery, in its order; its id is known at once.
   * @param request the job
   * @return its id; 0 for a job with no step (logged)
   */
  JobId submit(Request request);

  /**
   * Starts a one-step job publishing one leg (the result of `work`).
   * @param owner whose it is
   * @param label for the log
   * @param deadline when it's needed by
   * @param work makes the leg, given the job's cancel flag
   * @param lookAhead whether it's shed first under load
   * @return its id
   */
  JobId submitOne(uint64_t owner,
                  std::string label,
                  Deadline deadline,
                  std::function<std::any(const std::atomic<bool>& cancel)> work,
                  bool lookAhead = false);

  /** @return how many tasks run at once: virtual workers in a lockstep run */
  unsigned threads() const;

  /**
   * The pool its tasks run on, which a task may fork work beside it onto
   * (Fork): a thread takes it only when one is free.
   * @return the pool
   */
  inline WorkerPool& workers() const { return *m_pool; }

private:
  struct Job;
  // A lockstep task under way in virtual time: its run and when it ends.
  struct Flight;
  // What a task's run came to.
  struct Outcome;
  // Marks the task the calling thread runs while it lives.
  struct Running;
  struct Task;

  // Plays the queue on to the virtual instant `until` (a lockstep run): free
  // virtual workers pick tasks, which run for real a batch at a time and are
  // committed at their virtual ends. On the scene's thread.
  void advance(Clock::time_point until);
  void atFrameBoundary() override;
  void cancelLocked(JobId job);
  // Commits every task in flight whose virtual end is at or before `t`, in
  // (end, order) order.
  void commitEnded(Clock::time_point t);
  // The virtual seconds a lockstep task takes.
  double cost(const Task& task) const;
  // Starts what the policy gives the free workers now (a normal run). Under
  // m_mutex.
  void dispatchLocked();
  // Drops a job's queued tasks. Under m_mutex.
  void dropTasksLocked(JobId job);
  // Queues a job's step (`fork` empty) or a forked task. Under m_mutex.
  void enqueueLocked(const std::shared_ptr<Job>& job,
                     std::function<void(const std::atomic<bool>&)> fork,
                     Clock::time_point from);
  // Registers a submitted job, asked now, and queues its first step. Under
  // m_mutex.
  void enrolLocked(std::shared_ptr<Job> job, JobId id);
  // Runs a task's step or fork, its errors caught.
  Outcome execute(Task& task);
  // The seconds a job's step is expected to take, which escalation and
  // shedding go by: measured in a normal run, the latency's in a lockstep one.
  double expected(const Job& job) const;
  // Ends a job Failed, logged. Under m_mutex.
  void failLocked(Job& job, const std::string& what);
  // After a task: its worker freed, and the job's next step queued, or the
  // job done or failed. Under m_mutex.
  void finishLocked(Task& task, const Outcome& outcome, Clock::time_point at);
  void finishStepLocked(const std::shared_ptr<Job>& job,
                        bool more,
                        Clock::time_point at);
  // A job just ended (Done or Failed) that nobody collects
  // (Request::collected false): forgotten now, let go on a worker. Under
  // m_mutex.
  void forgetUncollectedLocked(const Job& job);
  void fork(Job& job, std::function<void(const std::atomic<bool>&)> task);
  // The id of a job submitted from a lockstep task or job, known before it's
  // queued: the submitter's order (a task of this scheduler's) or place (a
  // job, JobCapture::ordinal()) and how many it submitted before, the same in
  // every run.
  JobId heldId(detail::JobCapture& capture);
  // What the profiler times a job's tasks under, in either run: `job/` and
  // its label's kind.
  static const profiling::Marker* jobMarker(const Job& job);
  // Hands something to a worker to free.
  void letGo(std::shared_ptr<const void> object);
  bool lockstep() const;
  // The next virtual instant at or after `t` something happens at, if any.
  std::optional<Clock::time_point> nextEvent(Clock::time_point t) const;
  // The scheduler's clock: the virtual instant during advance(), else
  // Settings::now's time or the steady clock's.
  Clock::time_point now() const;
  // The task a free worker takes at `now` (null: none; `wake`: when to look
  // again for a deferred one). Under m_mutex.
  std::shared_ptr<Task> pick(Clock::time_point now, Clock::time_point& wake);
  // Whether a queued task may start at `now`, marked escalated or deferred
  // as it's found; a deferred one's due time lowers `wake`. Under m_mutex.
  bool pickable(Task& task,
                Clock::time_point now,
                bool loaded,
                Clock::time_point& wake);
  void publish(Job& job, std::any leg);
  // A number in [0, 1) from a seed and a key alone.
  static double randomUnit(uint64_t seed, uint64_t key);
  // Runs a task on a worker, in a normal run.
  void runReal(const std::shared_ptr<Task>& task);
  static double secondsOf(Clock::duration duration);
  // Starts tasks on the free virtual workers at the instant `t` and runs
  // them for real, waiting for them.
  void startAt(Clock::time_point t);
  // A task taking a worker. Under m_mutex.
  void startLocked(Task& task);
  static Clock::duration toDuration(double seconds);
  // A deadline as a moment on the clock, for a job asked at `asked`.
  Clock::time_point toTime(const Deadline& deadline,
                           Clock::time_point asked) const;
  // The job's Request::wanted, its throw caught and logged as unwanted.
  static bool wanted(const Job& job);

  // Whether advance() is under way: now() is then its virtual instant.
  bool m_advancing = false;
  // advance()'s tasks starting at one instant, and their runs; room reused.
  std::vector<std::shared_ptr<Task>> m_batch;
  std::vector<std::shared_ptr<detail::JobState>> m_batchRuns;
  // Tasks started and not finished, real or virtual.
  std::size_t m_busy = 0;
  // Lockstep tasks under way in virtual time.
  std::vector<Flight> m_flights;
  // Wakes the destructor and advance() as real runs end.
  std::condition_variable m_idle;
  // The virtual instant a lockstep run has played to.
  Clock::time_point m_instant = Clock::time_point::min();
  JobSystem* m_jobSystem = nullptr;
  std::map<JobId, std::shared_ptr<Job>> m_jobs;
  mutable std::mutex m_mutex;
  JobId m_next = 1;
  uint64_t m_order = 0;
  // Its own job system, with no Settings::jobs.
  std::unique_ptr<JobSystem> m_ownJobs;
  WorkerPool* m_pool = nullptr;
  std::vector<std::shared_ptr<Task>> m_queue;
  // Tasks handed to the workers in a normal run and not finished.
  std::size_t m_realRunning = 0;
  // Per owner: its tasks running, real or virtual.
  std::map<uint64_t, unsigned> m_running;
  Settings m_settings;
  Stats m_stats;
  bool m_stopping = false;
  unsigned m_threads = 0;
  // The lockstep timing advance() goes by, read as it starts.
  JobSystem::LockstepTiming m_timing;
  // pick()'s scratch: jobs to cancel.
  std::vector<JobId> m_unwanted;
  // The soonest a deferred task may start, as advance()'s last pick found.
  Clock::time_point m_wake = Clock::time_point::max();
};

/** What a step is given: publish its legs, fork parallel tasks. */
class PlanScheduler::Context
{
public:
  /**
   * The job's cancel flag, for a planner's PlanRequest::cancel. In a lockstep
   * run it's never raised while the step runs.
   * @return the flag
   */
  const std::atomic<bool>& cancelFlag() const;

  /** @return whether the step should end soon */
  bool cancelled() const;

  /**
   * A task run in parallel with this job's others (any worker); the job's
   * next step waits for all of them. It's handed the job's cancel flag.
   * @param task the task
   */
  void fork(std::function<void(const std::atomic<bool>& cancel)> task);

  /**
   * A leg, in order; it never changes once published.
   * @param leg the leg
   */
  void publish(std::any leg);

  /** @return legs published so far, this step's included */
  std::size_t published() const;

private:
  friend class PlanScheduler;

  // Publishes this step held back, in a lockstep run.
  std::size_t m_held = 0;
  Job* m_job = nullptr;
  PlanScheduler* m_scheduler = nullptr;
};

} // namespace sfs::nav
