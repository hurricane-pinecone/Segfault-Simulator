#pragma once

#include "engine/core/util/uniqueFunction.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace sfs::detail
{

/**
 * What a job running on a worker in a lockstep run (JobSystem::setLockstep())
 * holds back instead of doing at once: its sends (a Responder's responses, an
 * EventBroadcast's news), its log lines and the jobs it submits. Each is held
 * as the action that does it, and the job system commits them, in the order
 * they were held, as it delivers the job at a frame boundary, so what a job
 * does never depends on when its thread ran. The events, the log and the job
 * system check current() where they would act at once; normal runs never set
 * one and pay a thread-local read.
 */
class JobCapture
{
public:
  /**
   * While it lives, what the calling thread sends, logs and submits is held
   * by a capture; the one before it (if any) is put back after.
   */
  class Scope
  {
  public:
    /** @param capture what holds the thread's side effects meanwhile */
    explicit Scope(JobCapture& capture);

    Scope(const Scope&) = delete;

    ~Scope();

    Scope& operator=(const Scope&) = delete;

  private:
    JobCapture* m_before = nullptr;
  };

  /**
   * Runs every action held, in the order they were held, and forgets them.
   * On the thread that delivers the job, once the job has finished.
   */
  void commit();

  /**
   * The capture holding the calling thread's side effects.
   * @return it; null when none is (every normal run, and the thread that owns
   *         the events)
   */
  static JobCapture* current();

  /**
   * Holds an action, run by commit(). Only the thread the capture is current
   * on holds.
   * @param action what the side effect does, when it's committed
   */
  void hold(UniqueFunction<void()> action);

  /**
   * A number for the next thing its holder names as it runs (an id it hands
   * out for a job it submits), counted from 0 for each capture. With
   * ordinal(), what names it is the same in every run, whatever the threads.
   * Only the thread the capture is current on asks.
   * @return the number
   */
  inline uint32_t nextNumber() { return m_numbers++; }

  /**
   * Its holder's place among the lockstep jobs its job system started, in
   * the order they started: the same in every run.
   * @return the place, from 0
   */
  inline uint64_t ordinal() const { return m_ordinal; }

  /**
   * Whether its holder runs while the thread that owns the game waits at a
   * frame boundary (a lockstep scheduler's task), so what it reads of the
   * game, such as whether a request was superseded, is as it stood there:
   * the same in every run. A background job runs beside the game's frame,
   * so it doesn't, and reads nothing that changes.
   * @return whether it reads the game live
   */
  inline bool readsLive() const { return m_readsLive; }

  /**
   * @param ordinal its holder's place among its job system's lockstep jobs
   *        (see ordinal()); set before it runs
   */
  inline void setOrdinal(uint64_t ordinal) { m_ordinal = ordinal; }

  /**
   * @param readsLive whether its holder runs while the game waits at a frame
   *        boundary (see readsLive()); set before it runs
   */
  inline void setReadsLive(bool readsLive) { m_readsLive = readsLive; }

private:
  std::vector<UniqueFunction<void()>> m_held;
  uint32_t m_numbers = 0;
  uint64_t m_ordinal = 0;
  bool m_readsLive = false;
};

} // namespace sfs::detail
