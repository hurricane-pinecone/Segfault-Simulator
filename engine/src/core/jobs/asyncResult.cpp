#include "engine/core/jobs/asyncResult.h"

#include "engine/core/jobs/jobCapture.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/profiling.h"

#include <atomic>
#include <exception>
#include <optional>
#include <string>

namespace sfs::detail
{

void JobState::drop() { settle(JobPhase::Dropped); }

bool JobState::failed() const
{
  const JobPhase phase = m_phase.load(std::memory_order_acquire);
  return phase == JobPhase::Failed || phase == JobPhase::Dropped;
}

void JobState::makeReady() { m_ready.store(true, std::memory_order_release); }

bool JobState::ready() const { return m_ready.load(std::memory_order_acquire); }

void JobState::run()
{
  static const profiling::Marker* const unnamed = profiling::marker("job");
  const profiling::Scope timed(m_marker ? m_marker : unnamed);
  JobPhase phase = JobPhase::Finished;
  {
    // In a lockstep run what it sends and logs, its failure's log line too,
    // waits for its delivery.
    std::optional<JobCapture::Scope> held;

    if (m_lockstep)
      held.emplace(m_capture);

    // A job that throws mustn't end the program (an exception leaving a
    // thread does) or its worker: it's logged, and its result is the default.
    try
    {
      execute();
    }
    catch (const std::exception& error)
    {
      LOG_ERROR(std::string("A background job failed: ") + error.what());
      phase = JobPhase::Failed;
    }
    catch (...)
    {
      LOG_ERROR("A background job failed (unknown error)");
      phase = JobPhase::Failed;
    }
  }

  settle(phase);
}

void JobState::setLockstep(bool lockstep) { m_lockstep = lockstep; }

void JobState::setMarker(const profiling::Marker* marker) { m_marker = marker; }

void JobState::wait() const
{
  for (JobPhase phase = m_phase.load(std::memory_order_acquire);
       phase == JobPhase::Queued;
       phase = m_phase.load(std::memory_order_acquire))
    m_phase.wait(phase, std::memory_order_acquire);
}

void JobState::settle(JobPhase phase)
{
  m_phase.store(phase, std::memory_order_release);

  // A lockstep job's owner hears of it only as it's delivered, unless it
  // never ran: one dropped is never delivered.
  if (!m_lockstep || phase == JobPhase::Dropped)
    m_ready.store(true, std::memory_order_release);

  m_phase.notify_all();
}

} // namespace sfs::detail
