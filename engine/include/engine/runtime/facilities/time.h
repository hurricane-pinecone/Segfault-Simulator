#pragma once

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/stepClock.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <cstdint>

namespace sfs
{

namespace facility
{

/**
 * The scene's clocks, as game code reads them (`time()` on a System, Service,
 * GameObject or Scene), as Unity's `Time` and Godot's `Engine`: game time,
 * real time, the frame and step counts, the time scale and the pace the game
 * achieves,
 * and now on the clock real-time deadlines use. Under a fixed frame time
 * (Game::setFixedFrameTime(), the player's `--fixed-fps`) every one of them
 * is the same in every run: game code that times itself by them, never by a
 * wall clock, plays the same way each time. For how long something took, in
 * a log line, use sfs::Stopwatch.
 *
 * A value handle over the scene's StepClock, valid for the step that got it:
 * get it where it's used and keep it in no member. Before the scene's first
 * frame, and in a registry with no scene, everything reads zero, the pace the
 * time scale.
 */
class Time
{
public:
  /** @return the frames begun: 1 during the first frame, 0 before it */
  inline uint64_t frame() const { return m_clock->frame(); }

  /**
   * Game seconds since play began: the sum of the game time the scene's
   * systems have been given. A Stepped system reads the time at the end of
   * the step it is given; Frame and Real systems and game objects read the
   * frame's end.
   * @return the game time
   */
  inline double gameTime() const { return m_clock->gameTime(); }

  /**
   * The clocks of a registry's scene, as the accessors give them.
   * @param registry the registry (null: a clock that reads zero)
   * @return its facade
   */
  static Time in(const Registry* registry);

  /**
   * Game seconds per real second over the last frames: what the game actually
   * achieves, which falls behind timeScale() when a frame would need more
   * steps than the scene allows. Eased over a fraction of a second; exact
   * under a fixed frame time. To turn a game duration into a real one (how
   * soon, in real seconds, a vehicle reaches the end of its path), divide by
   * it.
   * @return the pace
   */
  inline double pace() const { return m_clock->pace(); }

  /**
   * Whether the game is paused (StepClock::paused()): the engine's own moving
   * parts (animations, particles) stand still while it is; game time goes on
   * as the time scale gives it, and each system decides what a pause stops
   * for it by reading this.
   * @return whether it's paused
   */
  inline bool paused() const { return m_clock->paused(); }

  /**
   * Now, as a time point on the clock real-time deadlines use
   * (nav::PlanScheduler::Clock): the wall clock, or under a fixed frame time
   * a virtual one, the start plus realTime(), so a deadline set from it is
   * the same in every run.
   * @return the time point
   */
  inline StepClock::Clock::time_point realNow() const
  {
    return m_clock->realNow();
  }

  /**
   * Real (unscaled) seconds since play began: the sum of the frames' times,
   * as Unity's `Time.unscaledTime`. For what follows the player's time
   * rather than the game's (a UI's blink, a camera's ease). Under a fixed
   * frame time, the sum of the fixed times.
   * @return the real time
   */
  inline double realTime() const { return m_clock->realTime(); }

  /**
   * The steps begun since play began: 1 during the first step, 0 before it.
   * A frame of several steps counts each, so it names the step a system is
   * given, which game time can't (two steps of a long game may share a game
   * time's float): key what's kept for a step, or for some steps, on it. The
   * same in every run under a fixed frame time.
   * @return the step count
   */
  inline uint64_t step() const { return m_clock->step(); }

  /** @return how fast game time runs against real time (2: twice as fast) */
  inline double timeScale() const { return m_clock->timeScale(); }

private:
  inline explicit Time(const StepClock& clock) : m_clock(&clock) {}

  const StepClock* m_clock = nullptr;
};

} // namespace facility

inline facility::Time System::time() const
{
  return facility::Time::in(registry);
}

inline facility::Time Service::time() const
{
  return facility::Time::in(m_registry);
}

inline facility::Time GameObject::time() const
{
  return m_scene ? m_scene->time() : facility::Time::in(nullptr);
}

inline facility::Time Scene::time() const
{
  return facility::Time::in(&m_registry);
}

} // namespace sfs
