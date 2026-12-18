#pragma once

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

namespace sfs
{

/**
 * The most bytes one scratch a thread keeps for its next run may hold: one a
 * run grew past it is freed once that run is done, so one huge run doesn't
 * hold its memory for good, while ordinary runs allocate nothing once their
 * thread's scratch has grown. THE cap: every scratch kept by a thread
 * (ThreadSpares' objects and plain thread_local buffers) goes by it.
 */
inline constexpr std::size_t MAX_KEPT_SCRATCH_BYTES = std::size_t{16} << 20;

/**
 * Frees a buffer a thread keeps for its next run, a thread_local, if a run
 * grew it past MAX_KEPT_SCRATCH_BYTES: called once the run is done with it.
 * @tparam T what the buffer holds
 * @param buffer the buffer
 */
template <typename T>
inline void trimKept(std::vector<T>& buffer)
{
  if (buffer.capacity() * sizeof(T) > MAX_KEPT_SCRATCH_BYTES)
    std::vector<T>().swap(buffer);
}

/**
 * Scratch objects kept on each thread for its next user: a search, a check or
 * a parse that runs again and again takes one when it starts and gives it back
 * when it's done, so once a thread's buffers have grown, those runs allocate
 * nothing. Each thread keeps at most `Most` of a type; one given back past
 * that, or as its thread ends, is freed. Objects aren't emptied here: what
 * gives one back empties what it must.
 *
 * Memory: a thread's spares are a small vector of pointers, made the first
 * time the thread takes or gives one, and freed with the thread. Taking and
 * giving back are a few instructions with no lock: every thread has its own.
 * An object taken on one thread may be given back on another, becoming that
 * thread's spare.
 * @tparam T the scratch's type, default-constructible
 * @tparam Most the most a thread keeps
 */
template <typename T, std::size_t Most>
class ThreadSpares
{
public:
  /**
   * Gives an object back, kept for this thread's next take() unless the
   * thread keeps enough already or is ending.
   * @param spare the object; null is ignored
   */
  static void give(std::unique_ptr<T> spare)
  {
    if (!spare || life() == Life::Gone)
      return;

    std::vector<std::unique_ptr<T>>& kept = list().kept;

    if (kept.size() < Most)
      kept.push_back(std::move(spare));
  }

  /**
   * One of this thread's spares, the latest given back, or a new object.
   * @return the object
   */
  static std::unique_ptr<T> take()
  {
    if (life() != Life::Gone)
    {
      std::vector<std::unique_ptr<T>>& kept = list().kept;

      if (!kept.empty())
      {
        std::unique_ptr<T> spare = std::move(kept.back());
        kept.pop_back();
        return spare;
      }
    }

    return std::make_unique<T>();
  }

private:
  /** Where a thread's spares are in their life. */
  enum class Life
  {
    /** Not made yet. */
    Unmade,
    /** Kept. */
    Kept,
    /** Freed, as the thread ends: nothing more is kept. */
    Gone,
  };

  /** A thread's spares, freed as it ends. */
  struct List
  {
    List() { life() = Life::Kept; }

    List(const List&) = delete;

    ~List() { life() = Life::Gone; }

    List& operator=(const List&) = delete;

    /** The spares, the latest given back last. */
    std::vector<std::unique_ptr<T>> kept;
  };

  /**
   * Where this thread's spares are in their life: plain data with no
   * destructor, so it can still be read once they're freed, as by an object
   * kept in a static and freed at exit.
   * @return the state
   */
  static Life& life()
  {
    thread_local Life state = Life::Unmade;
    return state;
  }

  /**
   * This thread's spares, made the first time they're asked for. Never asked
   * for once they're Gone.
   * @return the spares
   */
  static List& list()
  {
    thread_local List spares;
    return spares;
  }
};

} // namespace sfs
