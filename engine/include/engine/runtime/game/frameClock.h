#pragma once

#include <chrono>

namespace sfs
{

/**
 * The game loop's frame timing: how long each frame is, measured on the wall
 * clock or fixed, and the frame-rate cap. Game owns one.
 *
 * A measured frame counts as no longer than maxFrameTime(), so a stall (a
 * breakpoint, dragging the window) doesn't make the game jump. A fixed frame
 * is exactly fixedFrameTime() long, however long it really took: no cap, no
 * clamp and no waiting, as Godot's `--fixed-fps` and Unity's
 * `Time.captureDeltaTime`, so a run is the same however fast the machine is.
 */
class FrameClock
{
public:
  /** @return each frame's time when it's fixed; 0 while frames are measured */
  inline double fixedFrameTime() const { return m_fixedFrameTime; }

  /** @return the most frames a second (0: no cap beyond vsync's) */
  inline double maxFrameRate() const { return m_maxFrameRate; }

  /** @return the longest a measured frame counts as, in seconds */
  inline double maxFrameTime() const { return m_maxFrameTime; }

  /**
   * The game loop's real time: the sum of every frame's time (tick()), as
   * measured or fixed, across scene switches. What the log's repeats and
   * flushes are timed on under fixed frames; a scene's own real time is its
   * clock's (the `time()` facility), which starts again with the scene.
   * @return the seconds
   */
  inline double realTime() const { return m_realTime; }

  /**
   * Starts measuring again from now, so time that passed outside the loop (a
   * wait while minimized, the loop not yet started) counts as no frame's.
   */
  void restart();

  /**
   * Sets every frame's time (0: measure them, the default).
   * @param seconds the frame time (below 0: 0)
   */
  void setFixedFrameTime(double seconds);

  /**
   * Sets the most frames a second, slept out by waitOutFrame().
   * @param framesPerSecond the cap (0 or below: none)
   */
  void setMaxFrameRate(double framesPerSecond);

  /**
   * Sets the longest a measured frame counts as.
   * @param seconds the longest frame time (0 or below: unclamped)
   */
  void setMaxFrameTime(double seconds);

  /**
   * Begins a frame, adding its time to realTime().
   * @return its time: fixedFrameTime(), or the wall time since the last
   *         frame began, no more than maxFrameTime()
   */
  double tick();

  /**
   * Sleeps out the rest of the frame under the cap, mostly asleep and the
   * last millisecond spinning (a sleep can overshoot). Nothing with no cap or
   * under fixed frames.
   */
  void waitOutFrame() const;

private:
  using Clock = std::chrono::steady_clock;

  double m_fixedFrameTime = 0.0;
  Clock::time_point m_frameStart = Clock::now();
  double m_maxFrameRate = 0.0;
  double m_maxFrameTime = 0.1;
  double m_realTime = 0.0;
};

} // namespace sfs
