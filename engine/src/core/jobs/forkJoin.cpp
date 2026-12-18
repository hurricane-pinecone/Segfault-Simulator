#include "engine/core/jobs/forkJoin.h"

#include "engine/core/jobs/workerPool.h"
#include "engine/core/logger/logger.h"

#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace sfs
{

/**
 * A fork's work and how far it has got, shared by the fork and the pool's
 * job, so a job the pool runs after the fork is gone finds nothing to do.
 */
struct Fork::Shared
{
  /** How far it has got. */
  enum class Stage : int
  {
    Waiting,
    Running,
    Ended
  };

  /**
   * Runs the work here if no thread has taken it.
   * @return false when another thread took it first
   */
  bool runIfWaiting()
  {
    if (!take())
      return false;

    try
    {
      work();
    }
    catch (...)
    {
      error = std::current_exception();
    }

    work = nullptr;
    end();
    return true;
  }

  /** Marks it ended and wakes a thread waiting on it. */
  void end()
  {
    {
      const std::lock_guard lock(mutex);
      stage.store(Stage::Ended, std::memory_order_release);
    }

    ended.notify_all();
  }

  /**
   * Takes the work for this thread, if no thread has.
   * @return true when this thread has it
   */
  bool take()
  {
    Stage waiting = Stage::Waiting;
    return stage.compare_exchange_strong(
        waiting, Stage::Running, std::memory_order_acq_rel);
  }

  /** Waits till the thread that took the work has run it. */
  void waitEnded()
  {
    std::unique_lock lock(mutex);
    ended.wait(lock,
               [this] {
                 return stage.load(std::memory_order_acquire) == Stage::Ended;
               });
  }

  /** Signalled when it ends. */
  std::condition_variable ended;
  /** What the work threw, if it did. */
  std::exception_ptr error;
  /** Guards the wait for its end. */
  std::mutex mutex;
  /** How far it has got. */
  std::atomic<Stage> stage{Stage::Waiting};
  /** What to run; emptied once run. */
  std::move_only_function<void()> work;
};

Fork::Fork(WorkerPool* pool, std::move_only_function<void()> work)
    : m_shared(std::make_shared<Shared>())
{
  m_shared->work = std::move(work);

  if (pool)
    pool->submit([shared = m_shared] { shared->runIfWaiting(); });
}

Fork::~Fork()
{
  try
  {
    join();
  }
  catch (const std::exception& error)
  {
    LOG_ERROR(std::string("Forked work failed: ") + error.what());
  }
  catch (...)
  {
    LOG_ERROR("Forked work failed (unknown error)");
  }
}

Fork& Fork::operator=(Fork&& other) noexcept
{
  if (this != &other)
  {
    // What it held is joined as `held` goes.
    const Fork held(std::move(*this));
    m_shared = std::move(other.m_shared);
  }

  return *this;
}

void Fork::cancel()
{
  if (!m_shared)
    return;

  if (m_shared->take())
  {
    m_shared->work = nullptr;
    m_shared->end();
  }
  else
    m_shared->waitEnded();

  m_shared.reset();
}

bool Fork::done() const
{
  return !m_shared || m_shared->stage.load(std::memory_order_acquire) ==
                          Shared::Stage::Ended;
}

void Fork::join()
{
  if (!m_shared)
    return;

  if (!m_shared->runIfWaiting())
    m_shared->waitEnded();

  const std::exception_ptr error = m_shared->error;
  m_shared.reset();

  if (error)
    std::rethrow_exception(error);
}

} // namespace sfs
