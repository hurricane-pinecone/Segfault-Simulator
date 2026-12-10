#pragma once

#include "engine/core/jobs/jobCapture.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace sfs
{

namespace detail
{

/** Where a submitted job is. */
enum class JobPhase : uint8_t
{
  /** Waiting for a worker, or running. */
  Queued,
  /** It ran: its result is set. */
  Finished,
  /** It threw (logged): its result is the type's default. */
  Failed,
  /** It never ran: its job system stopped first. */
  Dropped
};

/**
 * One submitted job, whatever its result: where it is, whether its owner may
 * read its result yet, and in a lockstep run what it held back
 * (JobCapture). Shared by the job system, until the job has run and been
 * delivered, and the job's AsyncResult. Engine-internal.
 */
class JobState
{
public:
  JobState() = default;

  JobState(const JobState&) = delete;

  virtual ~JobState() = default;

  JobState& operator=(const JobState&) = delete;

  /** @return what the job held back as it ran (lockstep runs) */
  inline JobCapture& capture() { return m_capture; }

  /**
   * Settles it unrun, as its job system stops: ready at once in any run (it
   * will never be delivered), and failed.
   */
  void drop();

  /** @return whether it threw or never ran (once it settled) */
  bool failed() const;

  /** Lets its owner read the result: what delivering it does. */
  void makeReady();

  /** @return whether its owner may read its result now */
  bool ready() const;

  /**
   * Runs it on the calling thread (a worker's, or the caller's where there
   * are no workers), its side effects held in its capture when it's lockstep,
   * and settles it. An exception it throws is logged and settles it failed.
   */
  void run();

  /**
   * @param lockstep whether it's ready only once delivered, its side
   *        effects held till then; set before it's run
   */
  void setLockstep(bool lockstep);

  /**
   * @param marker the profiler's name its run is timed under ("job/" and its
   *        submitter's type); null: "job". Set before it's run.
   */
  void setMarker(const profiling::Marker* marker);

  /** Waits until it has run, or been dropped. */
  void wait() const;

protected:
  /** Runs the job's callable and keeps its result. */
  virtual void execute() = 0;

private:
  // Where it is now, and its owner told: at once in a normal run or when it
  // never ran, at its delivery in a lockstep run.
  void settle(JobPhase phase);

  JobCapture m_capture;
  bool m_lockstep = false;
  const profiling::Marker* m_marker = nullptr;
  std::atomic<JobPhase> m_phase{JobPhase::Queued};
  std::atomic<bool> m_ready{false};
};

/** A job's state with its result. */
template <typename T>
class JobResult : public JobState
{
public:
  /** The result: the type's default until the job finishes. */
  T value{};
};

/** A job's state with no result. */
template <>
class JobResult<void> : public JobState
{
};

/** A job's state with the callable that makes its result. */
template <typename T, typename TFunction>
class Job final : public JobResult<T>
{
public:
  /** @param function what the job runs */
  explicit Job(TFunction function) : m_function(std::move(function)) {}

protected:
  void execute() override
  {
    if constexpr (std::is_void_v<T>)
      (*m_function)();
    else
      this->value = (*m_function)();

    // What it captured (copies of its inputs) goes as soon as it's done.
    m_function.reset();
  }

private:
  std::optional<TFunction> m_function;
};

/** The result type of a callable submitted as a job. */
template <typename TFunction>
using JobResultOf = std::invoke_result_t<std::decay_t<TFunction>&>;

/**
 * A job's state, holding a callable.
 * @param function what the job runs
 * @return the state, queued
 */
template <typename TFunction>
std::shared_ptr<Job<JobResultOf<TFunction>, std::decay_t<TFunction>>>
makeJob(TFunction&& function)
{
  using Result = JobResultOf<TFunction>;
  static_assert(
      std::is_void_v<Result> || std::is_default_constructible_v<Result>,
      "A job's result type must be default-constructible: it's "
      "the result of a job that failed");
  return std::make_shared<Job<Result, std::decay_t<TFunction>>>(
      std::forward<TFunction>(function));
}

} // namespace detail

/**
 * The result of a background job (`jobs().submit(...)`, docs/runtime/jobs),
 * as Unity's JobHandle and C++'s std::future: check ready() as the frames go
 * by, then get() or take() it. A job that throws is logged and failed(): its
 * result is T's default.
 *
 * When it's ready depends on the run, never on the code: in a normal run as
 * soon as the job has run; in a lockstep run (a deterministic run) at the
 * start of the frame after it was submitted, exactly, however long it really
 * took. Code that polls ready() each frame works the same in both.
 *
 * Moving it is cheap (one shared pointer); copying isn't allowed. Dropping
 * it doesn't stop the job: its result is thrown away when it's done.
 */
template <typename T>
class AsyncResult
{
public:
  /** No job: never ready. */
  AsyncResult() = default;

  /**
   * A job's result, as the job system hands it out. Engine-internal: game
   * code gets one from submit().
   * @param job the job's state
   */
  explicit AsyncResult(std::shared_ptr<detail::JobResult<T>> job)
      : m_job(std::move(job))
  {
  }

  AsyncResult(const AsyncResult&) = delete;

  AsyncResult(AsyncResult&&) noexcept = default;

  AsyncResult& operator=(const AsyncResult&) = delete;

  AsyncResult& operator=(AsyncResult&&) noexcept = default;

  /**
   * Whether its job threw (logged) or never ran (its scene ended first):
   * its result is T's default. False until it's ready; a job that never ran
   * is ready at once.
   * @return whether it failed
   */
  bool failed() const { return m_job && ready() && m_job->failed(); }

  /**
   * The result, waiting for the job first if it isn't ready (wait()). For
   * no job: logged, and T's default.
   * @return the result, valid while this holds the job
   */
  std::add_lvalue_reference_t<const T> get() const
    requires(!std::is_void_v<T>)
  {
    if (!m_job) [[unlikely]]
    {
      LOG_ERROR("AsyncResult::get() on a result with no job");
      static const T NONE{};
      return NONE;
    }

    wait();
    return m_job->value;
  }

  /**
   * Whether the result may be read now without waiting.
   * @return true once the job has run (normal runs) or been delivered
   *         (lockstep runs); false for no job
   */
  bool ready() const { return m_job && m_job->ready(); }

  /**
   * Moves the result out, waiting for the job first if it isn't ready
   * (wait()), and lets the job go: this then has none. For no job: logged,
   * and T's default.
   * @return the result
   */
  T take()
    requires(!std::is_void_v<T>)
  {
    if (!m_job) [[unlikely]]
    {
      LOG_ERROR("AsyncResult::take() on a result with no job");
      return T{};
    }

    wait();
    T out = std::move(m_job->value);
    m_job.reset();
    return out;
  }

  /** @return whether it holds a job */
  bool valid() const { return m_job != nullptr; }

  /**
   * Blocks until the job has run (or been dropped), and makes its result
   * ready, even before a lockstep run would deliver it. For shutdown,
   * tools and tests: a game polls ready(). A job never waits for one it
   * submitted itself (in a lockstep run that starts only once it's
   * delivered).
   */
  void wait() const
  {
    if (!m_job)
      return;

    m_job->wait();
    m_job->makeReady();
  }

private:
  std::shared_ptr<detail::JobResult<T>> m_job;
};

} // namespace sfs
