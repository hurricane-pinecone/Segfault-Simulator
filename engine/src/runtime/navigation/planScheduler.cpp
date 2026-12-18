#include "engine/runtime/navigation/planScheduler.h"

#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobCapture.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/stopwatch.h"

#include <algorithm>
#include <any>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <typeinfo>
#include <utility>
#include <vector>

namespace sfs::nav
{

// Ids of jobs submitted from lockstep tasks and jobs: apart from the ones
// the game's thread is given in order, so each is known as it's submitted.
// Each is the submitter's order or place, shifted, and how many it submitted
// before: the same in every run.
constexpr PlanScheduler::JobId HELD_IDS = PlanScheduler::JobId{1} << 63;
// Of those, the ones a scheduler's own task submits (the others, a lockstep
// job's).
constexpr PlanScheduler::JobId TASK_IDS = PlanScheduler::JobId{1} << 62;
constexpr int TASK_ID_SHIFT = 20;

struct PlanScheduler::Job
{
  Clock::time_point asked;
  std::atomic<bool> cancel{false};
  // Legs collected so far.
  std::size_t collected = 0;
  Clock::time_point deadline;
  // Done once its forks are.
  bool doneWaits = false;
  // Seconds a step takes, measured as it goes in a normal run.
  double estimate = 0.05;
  // Forked tasks not finished.
  unsigned forks = 0;
  JobId id = 0;
  std::vector<std::any> legs;
  // What the profiler times its tasks under, `job/<kind>`, found as it's
  // submitted while the profiler's on; null: the scheduler's own name.
  const profiling::Marker* marker = nullptr;
  Request request;
  State state = State::Queued;
  // Its next step waits for its forks.
  bool stepWaits = false;
};

struct PlanScheduler::Outcome
{
  // What it threw; empty when it didn't.
  std::string failed;
  // Whether the job has more steps.
  bool more = false;
  // The seconds it took, in a normal run.
  std::optional<double> seconds;
};

struct PlanScheduler::Flight
{
  // Its virtual end.
  Clock::time_point end;
  // Its run: its outcome, and what it held back.
  std::shared_ptr<detail::JobResult<Outcome>> run;
  std::shared_ptr<Task> task;
};

struct PlanScheduler::Task
{
  bool deferred = false;
  bool escalated = false;
  // Empty: the job's step.
  std::function<void(const std::atomic<bool>&)> fork;
  // The soonest it may start: when it was queued.
  Clock::time_point from;
  std::shared_ptr<Job> job;
  uint64_t order = 0;
  // Jobs it has submitted while it ran, on its own thread.
  uint32_t submits = 0;
};

struct PlanScheduler::Running
{
  Running(const PlanScheduler& owner, Task& running)
      : before(current), scheduler(&owner), task(running)
  {
    current = this;
  }

  Running(const Running&) = delete;
  ~Running() { current = before; }
  Running& operator=(const Running&) = delete;

  // The task the calling thread runs, if any.
  static thread_local const Running* current;
  const Running* before;
  const PlanScheduler* scheduler;
  Task& task;
};

thread_local const PlanScheduler::Running* PlanScheduler::Running::current =
    nullptr;

PlanScheduler::PlanScheduler() : PlanScheduler(Settings{}) {}

PlanScheduler::PlanScheduler(Settings settings)
    : m_settings(std::move(settings))
{
  m_threads = m_settings.threads > 0 ? m_settings.threads : defaultThreads();

  if (!m_settings.jobs)
    m_ownJobs = std::make_unique<JobSystem>(m_threads);

  m_jobSystem = m_settings.jobs ? m_settings.jobs : m_ownJobs.get();
  m_pool = &m_jobSystem->workers();

  if (m_settings.jobs)
    m_settings.jobs->attach(*this);
}

PlanScheduler::~PlanScheduler()
{
  if (m_settings.jobs)
    m_settings.jobs->detach(*this);

  std::unique_lock lock(m_mutex);
  m_stopping = true;

  for (auto& [id, job] : m_jobs)
    job->cancel = true;

  m_queue.clear();
  // What a lockstep task held back is never committed.
  m_flights.clear();
  m_idle.wait(lock, [this] { return m_realRunning == 0; });
}

void PlanScheduler::atFrameBoundary()
{
  if (lockstep())
  {
    advance(now());
    return;
  }

  // Deferred work whose time came starts now, though no task ended.
  const std::lock_guard lock(m_mutex);
  dispatchLocked();
}

void PlanScheduler::cancel(JobId id)
{
  // A lockstep task's cancel happens at its virtual end, never while the
  // tasks beside it run.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    capture->hold([this, id] { cancel(id); });
    return;
  }

  const std::lock_guard lock(m_mutex);
  cancelLocked(id);
}

PlanScheduler::Collected PlanScheduler::collect(JobId id)
{
  Collected out;
  const std::lock_guard lock(m_mutex);
  const auto it = m_jobs.find(id);

  if (it == m_jobs.end())
    return out;

  Job& job = *it->second;
  out.state = job.state;
  out.legs.reserve(job.legs.size() - job.collected);

  // Only collect() reads a leg, and each once.
  for (std::size_t i = job.collected; i < job.legs.size(); ++i)
    out.legs.push_back(std::move(job.legs[i]));

  job.collected = job.legs.size();

  if (job.state == State::Done || job.state == State::Failed)
  {
    letGo(std::move(it->second));
    m_jobs.erase(it);
  }

  return out;
}

unsigned PlanScheduler::defaultThreads()
{
  const unsigned hw = std::thread::hardware_concurrency();
  return hw > 4 ? hw - 2 : 2u;
}

std::size_t PlanScheduler::pending() const
{
  const std::lock_guard lock(m_mutex);
  return m_queue.size() + m_busy;
}

void PlanScheduler::release(std::shared_ptr<const void> object)
{
  letGo(std::move(object));
}

void PlanScheduler::setDeadline(JobId id, Deadline deadline)
{
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    capture->hold([this, id, deadline] { setDeadline(id, deadline); });
    return;
  }

  const Clock::time_point asked = now();
  const std::lock_guard lock(m_mutex);
  const auto it = m_jobs.find(id);

  if (it == m_jobs.end())
    return;

  it->second->deadline = toTime(deadline, asked);
  dispatchLocked();
}

PlanScheduler::State PlanScheduler::state(JobId id) const
{
  const std::lock_guard lock(m_mutex);
  const auto it = m_jobs.find(id);
  return it == m_jobs.end() ? State::Unknown : it->second->state;
}

PlanScheduler::Stats PlanScheduler::stats() const
{
  const std::lock_guard lock(m_mutex);
  return m_stats;
}

PlanScheduler::JobId PlanScheduler::submit(Request request)
{
  if (!request.step)
  {
    LOG_ERROR("Planning: a job with nothing to do ('" + request.label +
              "'): dropped");
    return 0;
  }

  auto job = std::make_shared<Job>();
  job->estimate = std::max(request.estimate, 0.0f);

  if (profiling::active())
  {
    const std::size_t colon = request.label.rfind(": ");
    const std::string kind = colon == std::string::npos
                                 ? request.label
                                 : request.label.substr(colon + 2);

    if (!kind.empty())
      job->marker = profiling::marker(profiling::label("job/", kind));
  }

  job->request = std::move(request);

  // From a lockstep task or job: queued, and its time asked taken, as that
  // one is delivered, so its place never depends on the threads.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    const JobId id = heldId(*capture);
    capture->hold(
        [this, job = std::move(job), id]() mutable
        {
          const std::lock_guard lock(m_mutex);

          if (!m_stopping)
            enrolLocked(std::move(job), id);
        });
    return id;
  }

  const std::lock_guard lock(m_mutex);
  const JobId id = m_next++;
  enrolLocked(std::move(job), id);
  return id;
}

PlanScheduler::JobId
PlanScheduler::submitOne(uint64_t owner,
                         std::string label,
                         Deadline deadline,
                         std::function<std::any(const std::atomic<bool>&)> work,
                         bool lookAhead)
{
  Request request;
  request.deadline = deadline;
  request.label = std::move(label);
  request.lookAhead = lookAhead;
  request.owner = owner;
  request.step = [work = std::move(work)](Context& context)
  {
    std::any leg = work(context.cancelFlag());

    if (!context.cancelled())
      context.publish(std::move(leg));

    return Step::Done;
  };
  return submit(std::move(request));
}

unsigned PlanScheduler::threads() const
{
  return lockstep() ? m_jobSystem->lockstepTiming().workers : m_threads;
}

void PlanScheduler::advance(Clock::time_point until)
{
  {
    // Tasks started for real before the run went lockstep end first.
    std::unique_lock lock(m_mutex);
    m_idle.wait(lock, [this] { return m_realRunning == 0; });
    m_timing = m_jobSystem->lockstepTiming();
    m_advancing = true;
  }

  Clock::time_point t = m_instant;

  for (;;)
  {
    m_instant = t;
    commitEnded(t);
    startAt(t);

    const std::optional<Clock::time_point> next = nextEvent(t);

    if (!next || *next > until)
      break;

    t = *next;
  }

  const std::lock_guard lock(m_mutex);
  m_instant = std::max(t, until);
  m_advancing = false;
}

void PlanScheduler::cancelLocked(JobId id)
{
  dropTasksLocked(id);
  const auto it = m_jobs.find(id);

  if (it == m_jobs.end())
    return;

  it->second->cancel = true;
  letGo(std::move(it->second));
  m_jobs.erase(it);
}

void PlanScheduler::commitEnded(Clock::time_point t)
{
  for (;;)
  {
    // The earliest end, then the first in task order.
    const auto first =
        std::min_element(m_flights.begin(),
                         m_flights.end(),
                         [](const Flight& a, const Flight& b) {
                           return std::tie(a.end, a.task->order) <
                                  std::tie(b.end, b.task->order);
                         });

    if (first == m_flights.end() || first->end > t)
      return;

    Flight flight = std::move(*first);
    m_flights.erase(first);

    bool dropped = false;
    {
      const std::lock_guard lock(m_mutex);
      dropped =
          flight.task->job->cancel || flight.task->job->state == State::Failed;
    }

    // A task cancelled before its end is dropped whole: nothing it did is
    // seen.
    if (!dropped)
      flight.run->capture().commit();

    Outcome outcome = std::move(flight.run->value);

    if (flight.run->failed())
      outcome.failed = "it never ran: its job system stopped";

    const std::lock_guard lock(m_mutex);
    finishLocked(*flight.task, outcome, t);
  }
}

double PlanScheduler::cost(const Task& task) const
{
  if (m_timing.latency == JobSystem::LockstepTiming::Latency::Zero)
    return 0.0;

  double seconds = task.job->request.estimate * m_timing.scale;

  if (m_timing.jitter > 0.0)
  {
    const double jitter = std::min(m_timing.jitter, 1.0);
    const double unit = randomUnit(m_timing.seed, task.order);
    seconds *= 1.0 + jitter * (2.0 * unit - 1.0);
  }

  return std::max(seconds, 0.0);
}

void PlanScheduler::dispatchLocked()
{
  if (m_stopping || lockstep())
    return;

  const Clock::time_point at = now();

  while (m_busy < m_threads)
  {
    Clock::time_point wake;
    std::shared_ptr<Task> task = pick(at, wake);

    if (!task)
      return;

    startLocked(*task);
    ++m_realRunning;
    m_pool->submit([this, task = std::move(task)] { runReal(task); });
  }
}

void PlanScheduler::dropTasksLocked(JobId id)
{
  std::erase_if(m_queue,
                [id](const std::shared_ptr<Task>& task)
                { return task->job->id == id; });
}

void PlanScheduler::enqueueLocked(
    const std::shared_ptr<Job>& job,
    std::function<void(const std::atomic<bool>&)> fork,
    Clock::time_point from)
{
  auto task = std::make_shared<Task>();
  task->fork = std::move(fork);
  task->from = from;
  task->job = job;
  task->order = m_order++;

  if (task->fork)
    ++job->forks;

  m_queue.push_back(std::move(task));
}

void PlanScheduler::enrolLocked(std::shared_ptr<Job> job, JobId id)
{
  job->asked = now();
  job->deadline = toTime(job->request.deadline, job->asked);
  job->id = id;
  m_jobs.emplace(id, job);
  enqueueLocked(job, {}, job->asked);
  ++m_stats.jobs;
  dispatchLocked();
}

PlanScheduler::Outcome PlanScheduler::execute(Task& task)
{
  Outcome outcome;
  Job& job = *task.job;
  const Running running(*this, task);

  if (job.cancel)
    return outcome;

  try
  {
    if (task.fork)
    {
      task.fork(job.cancel);
      return outcome;
    }

    Context context;
    context.m_job = &job;
    context.m_scheduler = this;
    outcome.more = job.request.step(context) == Step::More;
  }
  catch (const std::exception& error)
  {
    outcome.failed = error.what();
  }
  catch (...)
  {
    outcome.failed = "unknown error";
  }

  return outcome;
}

double PlanScheduler::expected(const Job& job) const
{
  if (!m_advancing)
    return job.estimate;

  return m_timing.latency == JobSystem::LockstepTiming::Latency::Zero
             ? 0.0
             : job.request.estimate * m_timing.scale;
}

void PlanScheduler::failLocked(Job& job, const std::string& what)
{
  LOG_ERROR("Planning: '" + job.request.label + "' failed: " + what);
  job.state = State::Failed;
  job.cancel = true;
  dropTasksLocked(job.id);
  forgetUncollectedLocked(job);
}

void PlanScheduler::finishLocked(Task& task,
                                 const Outcome& outcome,
                                 Clock::time_point at)
{
  --m_busy;
  Job& job = *task.job;
  const auto running = m_running.find(job.request.owner);

  if (running != m_running.end() && --running->second == 0)
    m_running.erase(running);

  if (task.fork)
    --job.forks;

  if (job.cancel || job.state == State::Failed)
    return;

  if (!outcome.failed.empty())
  {
    failLocked(job, outcome.failed);
    return;
  }

  if (!task.fork)
  {
    if (outcome.seconds)
      job.estimate = 0.5 * job.estimate + 0.5 * *outcome.seconds;

    finishStepLocked(task.job, outcome.more, at);
    return;
  }

  if (job.forks > 0)
    return;

  if (job.stepWaits)
  {
    job.stepWaits = false;
    enqueueLocked(task.job, {}, at);
    return;
  }

  if (job.doneWaits)
  {
    job.state = State::Done;
    forgetUncollectedLocked(job);
  }
}

void PlanScheduler::finishStepLocked(const std::shared_ptr<Job>& job,
                                     bool more,
                                     Clock::time_point at)
{
  if (more)
  {
    if (job->forks > 0)
    {
      job->stepWaits = true;
      return;
    }

    enqueueLocked(job, {}, at);
    return;
  }

  if (job->forks > 0)
  {
    job->doneWaits = true;
    return;
  }

  job->state = State::Done;
  forgetUncollectedLocked(*job);
}

void PlanScheduler::forgetUncollectedLocked(const Job& job)
{
  if (job.request.collected)
    return;

  const auto it = m_jobs.find(job.id);

  if (it == m_jobs.end())
    return;

  letGo(std::move(it->second));
  m_jobs.erase(it);
}

void PlanScheduler::fork(Job& job,
                         std::function<void(const std::atomic<bool>&)> work)
{
  const Clock::time_point from = now();
  const std::lock_guard lock(m_mutex);

  if (job.cancel || !work)
    return;

  const auto it = m_jobs.find(job.id);

  if (it == m_jobs.end())
    return;

  enqueueLocked(it->second, std::move(work), from);
  dispatchLocked();
}

PlanScheduler::JobId PlanScheduler::heldId(detail::JobCapture& capture)
{
  const Running* running = Running::current;

  if (running && running->scheduler == this)
    return HELD_IDS | TASK_IDS | (running->task.order << TASK_ID_SHIFT) |
           running->task.submits++;

  return HELD_IDS | (capture.ordinal() << TASK_ID_SHIFT) | capture.nextNumber();
}

const profiling::Marker* PlanScheduler::jobMarker(const Job& job)
{
  static const profiling::Marker* const unnamed =
      profiling::marker("job/", typeid(PlanScheduler));
  return job.marker ? job.marker : unnamed;
}

void PlanScheduler::letGo(std::shared_ptr<const void> object)
{
  if (!object)
    return;

  // Freed on a worker, off the thread that let it go.
  m_pool->submit([held = std::move(object)]() mutable { held.reset(); });
}

bool PlanScheduler::lockstep() const { return m_jobSystem->lockstep(); }

std::optional<PlanScheduler::Clock::time_point>
PlanScheduler::nextEvent(Clock::time_point t) const
{
  std::optional<Clock::time_point> next;
  const auto consider = [&next](Clock::time_point at)
  {
    if (!next || at < *next)
      next = at;
  };

  for (const Flight& flight : m_flights)
    consider(flight.end);

  const std::lock_guard lock(m_mutex);

  for (const std::shared_ptr<Task>& task : m_queue)
    if (task->from > t)
      consider(task->from);

  if (m_wake > t && m_wake != Clock::time_point::max())
    consider(m_wake);

  return next;
}

PlanScheduler::Clock::time_point PlanScheduler::now() const
{
  if (m_advancing)
    return m_instant;

  return m_settings.now ? m_settings.now() : Clock::now();
}

std::shared_ptr<PlanScheduler::Task>
PlanScheduler::pick(Clock::time_point now, Clock::time_point& wake)
{
  wake = Clock::time_point::max();
  // Jobs no longer wanted are found in one pass, then cancelled.
  m_unwanted.clear();

  for (const std::shared_ptr<Task>& task : m_queue)
    if (!wanted(*task->job))
      m_unwanted.push_back(task->job->id);

  for (const JobId id : m_unwanted)
    cancelLocked(id);

  const unsigned workers = m_advancing ? m_timing.workers : m_threads;
  const std::size_t free = workers > m_busy ? workers - m_busy : 0;
  const bool loaded = free <= m_settings.reserve;
  // One owner never holds every worker: another's short job always finds
  // one, however long this one's steps are.
  const std::size_t perOwner =
      workers > m_settings.reserve ? workers - m_settings.reserve : 1;
  using Key = std::tuple<bool, unsigned, Clock::time_point, uint64_t>;
  std::optional<Key> bestKey;
  std::size_t best = m_queue.size();

  for (std::size_t i = 0; i < m_queue.size(); ++i)
  {
    Task& task = *m_queue[i];

    if (!pickable(task, now, loaded, wake))
      continue;

    const auto running = m_running.find(task.job->request.owner);
    const unsigned busy = running == m_running.end() ? 0u : running->second;

    if (busy >= perOwner)
      continue;

    const Key key{!task.escalated, busy, task.job->deadline, task.order};

    if (!bestKey || key < *bestKey)
    {
      best = i;
      bestKey = key;
    }
  }

  if (best == m_queue.size())
    return nullptr;

  std::shared_ptr<Task> task = std::move(m_queue[best]);
  m_queue.erase(m_queue.begin() + static_cast<std::ptrdiff_t>(best));
  return task;
}

bool PlanScheduler::pickable(Task& task,
                             Clock::time_point now,
                             bool loaded,
                             Clock::time_point& wake)
{
  if (task.from > now)
    return false;

  const Job& job = *task.job;
  const double expect = expected(job);

  // Going to miss: ahead of everything that isn't.
  if (!task.escalated && now + toDuration(expect) >= job.deadline)
  {
    task.escalated = true;
    ++m_stats.escalated;
  }

  if (!job.request.lookAhead || task.escalated || !loaded)
    return true;

  // Look-ahead with plenty to spare, the workers loaded: deferred.
  const Clock::time_point due =
      job.deadline - toDuration(expect + m_settings.shedSlack);

  if (now >= due)
    return true;

  if (!task.deferred)
  {
    task.deferred = true;
    ++m_stats.deferred;
  }

  wake = std::min(wake, due);
  return false;
}

void PlanScheduler::publish(Job& job, std::any leg)
{
  const Clock::time_point at = now();
  double late = 0.0;
  std::size_t index = 0;
  {
    const std::lock_guard lock(m_mutex);

    if (job.cancel)
      return;

    job.legs.push_back(std::move(leg));
    index = job.legs.size();
    late = secondsOf(at - job.deadline);

    if (late > 0.0)
    {
      ++m_stats.misses;
      m_stats.latestMiss = std::max(m_stats.latestMiss, late);
    }
  }

  if (late <= m_settings.logLateAfter)
    return;

  char text[160];
  std::snprintf(text,
                sizeof(text),
                "' leg %zu came %.2f s after it was needed (%.2f s after it "
                "was asked)",
                index,
                late,
                secondsOf(at - job.asked));
  LOG_INFO("Planning: '" + job.request.label + text);
}

double PlanScheduler::randomUnit(uint64_t seed, uint64_t key)
{
  // SplitMix64: a well-mixed number from the seed and the key alone.
  uint64_t z = seed + (key + 1) * 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  z ^= z >> 31;
  return static_cast<double>(z >> 11) * 0x1.0p-53;
}

void PlanScheduler::runReal(const std::shared_ptr<Task>& task)
{
  const Stopwatch took;
  Outcome outcome;
  {
    const profiling::Scope timed(jobMarker(*task->job));
    outcome = execute(*task);
  }
  outcome.seconds = took.seconds();
  const Clock::time_point ended = now();
  const std::lock_guard lock(m_mutex);
  finishLocked(*task, outcome, ended);
  --m_realRunning;
  dispatchLocked();
  // Under the lock: the destructor may end the scheduler once it's woken.
  m_idle.notify_all();
}

double PlanScheduler::secondsOf(Clock::duration duration)
{
  return std::chrono::duration<double>(duration).count();
}

void PlanScheduler::startAt(Clock::time_point t)
{
  m_batch.clear();
  {
    const std::lock_guard lock(m_mutex);
    m_wake = Clock::time_point::max();

    while (!m_stopping && m_busy < m_timing.workers)
    {
      std::shared_ptr<Task> task = pick(t, m_wake);

      if (!task)
        break;

      startLocked(*task);
      m_batch.push_back(std::move(task));
    }
  }

  if (m_batch.empty())
    return;

  m_batchRuns.clear();

  for (const std::shared_ptr<Task>& task : m_batch)
  {
    auto run = detail::makeJob([this, task] { return execute(*task); });
    run->setMarker(jobMarker(*task->job));
    // It runs while the game waits here: what it reads of the game is as it
    // stands at this boundary.
    run->capture().setReadsLive(true);
    m_batchRuns.push_back(run);
    m_flights.push_back({.end = t + toDuration(cost(*task)),
                         .run = std::move(run),
                         .task = task});
  }

  m_jobSystem->runNow(m_batchRuns);
}

void PlanScheduler::startLocked(Task& task)
{
  ++m_busy;
  ++m_running[task.job->request.owner];

  if (task.job->state == State::Queued)
    task.job->state = State::Running;

  ++(task.fork ? m_stats.forks : m_stats.steps);
}

PlanScheduler::Clock::duration PlanScheduler::toDuration(double seconds)
{
  return std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(seconds));
}

PlanScheduler::Clock::time_point
PlanScheduler::toTime(const Deadline& deadline, Clock::time_point asked) const
{
  if (deadline.m_at)
    return *deadline.m_at;

  if (deadline.m_in <= 0.0)
    return asked;

  const double pace = m_settings.pace ? m_settings.pace() : 1.0;
  return asked +
         toDuration(deadline.m_in / std::max(pace, m_settings.slowestPace));
}

bool PlanScheduler::wanted(const Job& job)
{
  const std::function<bool()>& check = job.request.wanted;

  if (!check)
    return true;

  try
  {
    return check();
  }
  catch (const std::exception& error)
  {
    LOG_ERROR("Planning: '" + job.request.label +
              "' is cancelled: its wanted check threw: " + error.what());
  }
  catch (...)
  {
    LOG_ERROR("Planning: '" + job.request.label +
              "' is cancelled: its wanted check threw");
  }

  return false;
}

PlanScheduler::Deadline::Deadline(Clock::time_point at) : m_at(at) {}

PlanScheduler::Deadline PlanScheduler::Deadline::in(double gameSeconds)
{
  Deadline deadline;
  deadline.m_in = gameSeconds;
  return deadline;
}

const std::atomic<bool>& PlanScheduler::Context::cancelFlag() const
{
  return m_job->cancel;
}

bool PlanScheduler::Context::cancelled() const
{
  return cancelFlag().load(std::memory_order_relaxed);
}

void PlanScheduler::Context::fork(
    std::function<void(const std::atomic<bool>&)> task)
{
  // A lockstep step's forks are queued at its virtual end.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    capture->hold(
        [scheduler = m_scheduler, job = m_job, task = std::move(task)]() mutable
        { scheduler->fork(*job, std::move(task)); });
    return;
  }

  m_scheduler->fork(*m_job, std::move(task));
}

void PlanScheduler::Context::publish(std::any leg)
{
  // A lockstep step's legs are published at its virtual end.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    ++m_held;
    capture->hold(
        [scheduler = m_scheduler, job = m_job, leg = std::move(leg)]() mutable
        { scheduler->publish(*job, std::move(leg)); });
    return;
  }

  m_scheduler->publish(*m_job, std::move(leg));
}

std::size_t PlanScheduler::Context::published() const
{
  const std::lock_guard lock(m_scheduler->m_mutex);
  return m_job->legs.size() + m_held;
}

} // namespace sfs::nav
