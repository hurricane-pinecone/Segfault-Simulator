#pragma once

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <functional>
#include <limits>

namespace sfs::nav
{

/**
 * How the ground lies over an area, as bounds a check can trust: its lowest
 * and highest heights there and its steepest slope. Each is a bound, never a
 * guess: the true heights are within low..high and no slope there is
 * steeper. Infinite where the ground can't say.
 */
struct GroundRelief
{
  /** Metres: no height in the area is above it. */
  float high = 0.0f;
  /** Metres: no height in the area is below it. */
  float low = 0.0f;
  /**
   * The steepest rise per metre between any two points of the area; infinite
   * where the ground isn't smooth there, such as across a step.
   */
  float slope = 0.0f;
};

/**
 * THE ground a navigation Space stands agents on: its height at a point, and
 * bounds on how it lies over an area for a broad phase to grow its reach by
 * the most the ground can tilt a body. A game gives its own, such as a
 * terrain's heights with whatever is pressed into them, to
 * NavigationSystem::setGround(); it's read from planning threads, so it must
 * be safe to read from any thread and never change once given: a changed
 * ground is a new one.
 */
class Ground
{
public:
  virtual ~Ground() = default;

  /**
   * The ground's height under a point.
   * @param point where
   * @return metres
   */
  virtual float heightAt(glm::vec2 point) const = 0;

  /**
   * Bounds on how the ground lies over an area. The default can't say:
   * every bound is infinite, so nothing on it is cleared without the exact
   * check.
   * @param area the area
   * @return the bounds
   */
  virtual GroundRelief reliefIn(const Rect& area) const;
};

/**
 * Ground from a height function and the steepest slope it has anywhere, for
 * tests, tools and games whose ground is a formula. Its relief is the slope
 * alone, so give the steepest it has: a function steeper than that is checked
 * wrongly.
 */
class FunctionGround final : public Ground
{
public:
  /**
   * Ground from a function.
   * @param height the height at a point, in metres, safe to call from any
   *   thread
   * @param steepest the steepest rise per metre it has anywhere; infinite
   *   when it has steps or isn't known
   */
  explicit FunctionGround(
      std::function<float(glm::vec2)> height,
      float steepest = std::numeric_limits<float>::infinity());

  float heightAt(glm::vec2 point) const override;
  GroundRelief reliefIn(const Rect& area) const override;

private:
  std::function<float(glm::vec2)> m_height;
  float m_steepest;
};

/** Level ground at one height everywhere. */
class LevelGround final : public Ground
{
public:
  /**
   * Level ground.
   * @param height its height, in metres
   */
  explicit LevelGround(float height = 0.0f);

  float heightAt(glm::vec2 point) const override;
  GroundRelief reliefIn(const Rect& area) const override;

private:
  float m_height;
};

/** Where a body's boxes really are, standing at a pose on the ground. */
struct Stance
{
  /** Radians it's pitched, nose up negative, as `rotation` turns it. */
  float pitch = 0.0f;
  /** The reference point, on the ground under it. */
  glm::vec3 position{0.0f};
  /** Radians it's rolled, left side up positive, as `rotation` turns it. */
  float roll = 0.0f;
  /** Its yaw, pitch and roll together. */
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

/**
 * The most the ground can tilt a body standing on it, as stanceOf() tilts
 * it: bounds on its pitch and roll.
 */
struct Tilt
{
  /** Radians, at most, either way. */
  float pitch = 0.0f;
  /** Radians, at most, either way. */
  float roll = 0.0f;
};

/**
 * THE stance of a body on uneven ground: at the ground under its reference
 * point, yawed to its heading and tilted as the ground under it lies, by the
 * ground under the four corners of what it stands on: its wheels, or its
 * boxes for a body without any. A Space's exact checks and a game's live
 * look-ahead stand boxes by this one function, so a tall body's top on a slope
 * is where the physics has it.
 * @param pose where it stands
 * @param span what it stands on, CheckBody::span
 * @param ground the ground; null for level ground at 0
 * @return its position and rotation
 */
Stance stanceOf(Pose2 pose, const BoxBounds& span, const Ground* ground);

/**
 * How far from its reference point stanceOf() reads the ground: every point
 * it samples is within this of the pose.
 * @param span what it stands on, CheckBody::span
 * @return metres
 */
float stanceReach(const BoxBounds& span);

/**
 * The most stanceOf() can tilt a body over ground with the given relief: its
 * ends and sides are `length` and `width` apart, so their heights' difference
 * is at most the relief's height range and its slope times that distance.
 * @param relief the ground's relief over everything stanceReach() covers
 * @param span what it stands on, CheckBody::span
 * @return the bounds
 */
Tilt tiltIn(const GroundRelief& relief, const BoxBounds& span);

} // namespace sfs::nav
