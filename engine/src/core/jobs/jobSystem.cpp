#include "engine/core/jobs/jobSystem.h"

#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobCapture.h"
#include "engine/core/jobs/workerPool.h"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace sfs
{

struct JobSystem::Lifetime
{
  // From now on, jobs that come up are dropped, not started; returns those
  // handed to the workers that haven't started, for the caller to drop.
  std::vector<std::shared_ptr<detail::JobState>> beginStop()
  {
    const std::lock_guard lock(mutex);
    stopping = true;
    return std::exchange(waiting, {});
  }

  // A job handed to the workers, not started yet.
  void queue(const std::shared_ptr<detail::JobState>& job)
  {
    const std::lock_guard lock(mutex);
    waiting.push_back(job);
  }

  // Waits for the running jobs, and drops those that start later.
  void stop()
  {
    std::unique_lock lock(mutex);
    stopping = true;
    idle.wait(lock, [this] { return running == 0; });
  }

  std::condition_variable idle;
  std::mutex mutex;
  std::size_t running = 0;
  bool stopping = false;
  // The jobs handed to the workers that haven't started (stop() drops them
  // at once, rather than as the workers come to them).
  std::vector<std::shared_ptr<detail::JobState>> waiting;
};

struct JobSystem::Run
{
  Run(std::shared_ptr<detail::JobState> job, std::shared_ptr<Lifetime> lifetime)
      : job(std::move(job)), lifetime(std::move(lifetime))
  {
  }

  Run(const Run&) = delete;

  Run(Run&&) noexcept = default;

  ~Run()
  {
    if (job)
      job->drop();
  }

  Run& operator=(const Run&) = delete;

  Run& operator=(Run&&) noexcept = default;

  void operator()()
  {
    {
      const std::lock_guard lock(lifetime->mutex);

      if (lifetime->stopping)
        return;

      // Started: no longer one stop() drops.
      std::vector<std::shared_ptr<detail::JobState>>& waiting =
          lifetime->waiting;
      const auto at = std::find(waiting.begin(), waiting.end(), job);

      if (at != waiting.end())
      {
        *at = std::move(waiting.back());
        waiting.pop_back();
      }

      ++lifetime->running;
    }

    job->run();
    job.reset();

    const std::lock_guard lock(lifetime->mutex);
    --lifetime->running;
    lifetime->idle.notify_all();
  }

  std::shared_ptr<detail::JobState> job;
  std::shared_ptr<Lifetime> lifetime;
};

JobSystem::JobSystem(unsigned threads)
    : m_lifetime(std::make_shared<Lifetime>()),
      m_threads(threads > 0 ? threads : workerThreads())
{
}

JobSystem::JobSystem(WorkerPool* workers)
    : m_lifetime(std::make_shared<Lifetime>()), m_threads(workerThreads()),
      m_workers(workers)
{
}

JobSystem::~JobSystem() { stop(); }

void JobSystem::attach(Client& client)
{
  const std::lock_guard lock(m_mutex);
  m_clients.push_back(&client);
}

void JobSystem::deliver()
{
  {
    const std::lock_guard lock(m_mutex);
    m_delivering.swap(m_pending);
    m_deliveringClients.assign(m_clients.begin(), m_clients.end());
  }

  // In submission order: what one job held back is committed before the
  // next's, and the starts they held join the next frame's list.
  for (const std::shared_ptr<detail::JobState>& job : m_delivering)
  {
    job->wait();
    job->capture().commit();
    job->makeReady();
  }

  m_delivering.clear();

  for (Client* client : m_deliveringClients)
    client->atFrameBoundary();
}

void JobSystem::detach(Client& client)
{
  const std::lock_guard lock(m_mutex);
  std::erase(m_clients, &client);
}

bool JobSystem::lockstep() const
{
  const std::lock_guard lock(m_mutex);
  return m_lockstep;
}

JobSystem::LockstepTiming JobSystem::lockstepTiming() const
{
  const std::lock_guard lock(m_mutex);
  return m_lockstepTiming;
}

void JobSystem::runNow(std::span<const std::shared_ptr<detail::JobState>> jobs)
{
  {
    const std::lock_guard lock(m_mutex);
    WorkerPool& pool = poolLocked();

    for (const std::shared_ptr<detail::JobState>& job : jobs)
    {
      // Held like a lockstep job's, but never made ready: its caller
      // commits it.
      job->setLockstep(true);

      if (m_stopping)
      {
        job->drop();
        continue;
      }

      pool.submit(Run(job, m_lifetime));
    }
  }

  for (const std::shared_ptr<detail::JobState>& job : jobs)
    job->wait();
}

void JobSystem::setLockstep(bool lockstep)
{
  const std::lock_guard lock(m_mutex);
  m_lockstep = lockstep;
}

void JobSystem::setLockstepTiming(const LockstepTiming& timing)
{
  const std::lock_guard lock(m_mutex);
  m_lockstepTiming = timing;
}

void JobSystem::stop()
{
  std::vector<std::shared_ptr<detail::JobState>> pending;
  std::vector<std::shared_ptr<detail::JobState>> dropped;
  {
    const std::lock_guard lock(m_mutex);
    m_stopping = true;
    pending.swap(m_pending);
    // In the same step: once a submit is refused, no job queued before it
    // starts either, and those not started are dropped now.
    dropped = m_lifetime->beginStop();
  }

  for (const std::shared_ptr<detail::JobState>& job : dropped)
    job->drop();

  // Outside the lock: a running job that submits takes it, and is waited for
  // here. Its jobs still queued are dropped as they come up. What the
  // lockstep jobs held back is never committed.
  m_lifetime->stop();
}

WorkerPool& JobSystem::workers()
{
  const std::lock_guard lock(m_mutex);
  return poolLocked();
}

unsigned JobSystem::workerThreads()
{
  return std::max(std::thread::hardware_concurrency(), 2u) - 1;
}

void JobSystem::enqueue(std::shared_ptr<detail::JobState> job)
{
  // A lockstep job's own submits start as it's delivered, in its order.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    capture->hold([this, job = std::move(job)]() mutable
                  { start(std::move(job)); });
    return;
  }

  start(std::move(job));
}

WorkerPool& JobSystem::poolLocked()
{
  if (!m_workers)
  {
    m_ownPool = std::make_unique<WorkerPool>(m_threads);
    m_workers = m_ownPool.get();
  }

  return *m_workers;
}

void JobSystem::start(std::shared_ptr<detail::JobState> job)
{
  const std::lock_guard lock(m_mutex);

  if (m_stopping)
  {
    job->drop();
    return;
  }

  job->setLockstep(m_lockstep);

  // Started on the scene's thread, in the frame's order, so each job's place
  // is the same in every run.
  if (m_lockstep)
  {
    job->capture().setOrdinal(m_lockstepStarted++);
    m_pending.push_back(job);
  }

  m_lifetime->queue(job);
  poolLocked().submit(Run(std::move(job), m_lifetime));
}

} // namespace sfs
