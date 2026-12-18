#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace sfs
{

/**
 * A registry's clocks, and how its frames are stepped: how fast game time runs
 * against real time, how a frame's game time is split into steps, and what has
 * passed (game time, real time, frames, the pace the game achieves). Game code
 * reads it through the `time()` facility (docs/runtime/facilities); the scene
 * that runs the registry moves it on a frame and a step at a time.
 *
 * Its memory is a few numbers inside the registry; nothing allocates. The
 * scene's thread moves it on; what other threads may read (frame(), step(),
 * realTime(), realNow(), pace()) is held in atomics, so a worker turning a
 * deadline into real time reads it safely.
 */
class StepClock
{
public:
  /** The clock real-time deadlines are measured on (PlanScheduler's). */
  using Clock = std::chrono::steady_clock;

  /** How a frame's game time is split into the Stepped systems' steps. */
  struct Steps
  {
    /** How many steps the frame has (at least one). */
    int count = 1;
    /** The frame's game time, in all. */
    double gameTime = 0.0;
    /** Each step's game time. */
    double step = 0.0;
  };

  /**
   * Starts a frame: real time and the frame count move on, the frame's game
   * time is worked out from the time scale (no more than maxTimeStep() ×
   * mostTimeSteps(): past that the game falls behind), and the pace is
   * measured from it.
   * @param realSeconds the frame's real (unscaled) time
   * @param fixed whether the frame's time was set rather than measured
   *        (Game::setFixedFrameTime()): realNow() then counts from the first
   *        frame by realTime(), and the pace is this frame's own, unsmoothed
   * @return how its game time is split into steps
   */
  Steps beginFrame(double realSeconds, bool fixed);

  /**
   * Starts a step, before its services and systems run: the step count moves
   * on and the step's game time is added.
   * @param seconds the step's game seconds
   */
  inline void beginStep(double seconds)
  {
    m_gameTime += seconds;
    m_step.fetch_add(1, std::memory_order_relaxed);
  }

  /** @return the frames begun: 1 during the first frame, 0 before it */
  inline uint64_t frame() const
  {
    return m_frame.load(std::memory_order_relaxed);
  }

  /**
   * Game seconds since the registry began updating: the sum of the game time
   * its systems have been given. A Stepped system reads the time at the end
   * of the step it is given; Frame and Real systems read the frame's end.
   * @return the game time
   */
  inline double gameTime() const { return m_gameTime; }

  /** @return the longest step a Stepped system takes (0: a whole frame's) */
  inline double maxTimeStep() const { return m_maxTimeStep; }

  /** @return the most steps a frame has */
  inline int mostTimeSteps() const { return m_mostTimeSteps; }

  /**
   * Game seconds per real second over the last frames: the time scale the
   * game actually achieves (less than timeScale() once a frame needs more than
   * mostTimeSteps() steps). Eased over about a quarter of a real second, as
   * measured frames vary; a fixed frame's is exact. The time scale before the
   * first frame.
   * @return the pace
   */
  inline double pace() const { return m_pace.load(std::memory_order_relaxed); }

  /**
   * Whether the game is paused. The engine's own moving parts (animations,
   * particles) stand still while it is. Systems keep the game time the time
   * scale gives them, and each decides what a pause stops for it by reading
   * paused(). Like the time scale, it takes effect from the next frame.
   * @return whether it's paused
   */
  inline bool paused() const { return m_paused; }

  /**
   * Now, on the clock real-time deadlines use: the wall clock, or under
   * fixed frames the moment the clock was made (its scene started) plus
   * realTime(), so a deadline set from it is the same in every run. Before
   * the first frame no real time has passed: the moment the clock was made.
   * @return the time point
   */
  Clock::time_point realNow() const;

  /**
   * Real (unscaled) seconds since the registry began updating: the sum of its
   * frames' times up to the end of the frame under way, as Unity's
   * `Time.unscaledTime`. Under fixed frames, the sum of the fixed times.
   * @return the real time
   */
  inline double realTime() const
  {
    return m_realTime.load(std::memory_order_relaxed);
  }

  /**
   * Sets the longest step a Stepped system takes (0, the default: a frame's
   * game time in one step), and the most steps a frame has: past that many
   * the game falls behind (runs slower than its time scale) rather than take
   * longer steps, so a slow frame can't make the next one slower still.
   * @param seconds the longest step, in game seconds
   * @param mostSteps the most steps a frame
   */
  void setMaxTimeStep(double seconds, int mostSteps);

  /** @param paused whether the game is paused (see paused()) */
  inline void setPaused(bool paused) { m_paused = paused; }

  /**
   * Sets how fast game time runs against real time (2: twice as fast, 0:
   * stopped; see System::TimeStep). Read as a frame begins, so a change made
   * during one takes effect from the next.
   * @param scale the time scale (below 0: 0)
   */
  void setTimeScale(double scale);

  /**
   * The steps begun: 1 during the first step, 0 before it. Every step of
   * every frame counts, so it names a step as game time can't: two steps
   * never share it, however long the game runs or however short its steps.
   * @return the step count
   */
  inline uint64_t step() const
  {
    return m_step.load(std::memory_order_relaxed);
  }

  /** @return how fast game time runs against real time */
  inline double timeScale() const { return m_timeScale; }

private:
  std::atomic<bool> m_fixed = false;
  std::atomic<uint64_t> m_frame = 0;
  double m_gameTime = 0.0;
  double m_maxTimeStep = 0.0;
  int m_mostTimeSteps = 16;
  // The time scale until the first frame measures one.
  std::atomic<double> m_pace = 1.0;
  bool m_paused = false;
  std::atomic<double> m_realTime = 0.0;
  // Fixed frames' real time counts from here: the clock as the registry was
  // made.
  Clock::time_point m_started = Clock::now();
  std::atomic<uint64_t> m_step = 0;
  double m_timeScale = 1.0;
};

} // namespace sfs
