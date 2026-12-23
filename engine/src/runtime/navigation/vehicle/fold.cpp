#include "engine/runtime/navigation/vehicle/fold.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Metres kept between a folded trailer and its towing vehicle. */
constexpr float FOLD_ROOM = 0.05f;
/** Metres of the hitch a trailer's box reaching to is part of its coupling. */
constexpr float COUPLING = 0.1f;
/** Halvings an angle is found to: under a hundredth of a degree. */
constexpr int HALVINGS = 16;
/** The furthest a trailer is ever folded: a quarter turn. */
constexpr float MOST_FOLD = 0.5f * PI;
/** Steps to a quarter turn the trailer is swung in, a degree each. */
constexpr int SWING_STEPS = 90;
/** Steps the wheel's turn from lock to lock is followed in. */
constexpr int WHEEL_STEPS = 32;

/**
 * The largest angle that passes a test, between one that does and one that
 * doesn't.
 * @param good an angle that passes
 * @param bad an angle that doesn't
 * @param passes a bool(float) test of an angle
 * @return radians
 */
template <typename F>
float lastGood(float good, float bad, F&& passes)
{
  for (int i = 0; i < HALVINGS; ++i)
  {
    const float mid = 0.5f * (good + bad);
    (passes(mid) ? good : bad) = mid;
  }

  return good;
}

} // namespace

FoldLimits foldLimits(const VehicleModel& vehicle)
{
  const float touching = touchingFold(vehicle);
  return {.forward = touching,
          .reverse = std::min(touching, recoverableFold(vehicle))};
}

float heldRadius(const VehicleModel& vehicle)
{
  if (!vehicle.trailer || vehicle.trailer->forwardLimit <= 0.0f)
    return 0.0f;

  const Towed& towed = *vehicle.trailer;
  const float fold = std::min(towed.forwardLimit, MOST_FOLD);
  return (std::max(towed.drawbar, LEAST_DRAWBAR) +
          towed.hitchBehind * std::cos(fold)) /
         std::sin(fold);
}

float recoverableFold(const VehicleModel& vehicle)
{
  if (!vehicle.trailer)
    return 0.0f;

  const Towed& towed = *vehicle.trailer;
  const float drawbar = std::max(towed.drawbar, LEAST_DRAWBAR);
  const float kmax = vehicle.maxCurvature();
  const auto held = [&](float angle)
  {
    return std::sin(angle) <
           (drawbar + towed.hitchBehind * std::cos(angle)) * kmax;
  };
  const float most =
      held(MOST_FOLD) ? MOST_FOLD : lastGood(0.0f, MOST_FOLD, held);

  // The metres it backs while the wheel goes from lock to lock.
  const float seconds = 2.0f * kmax / std::max(vehicle.curvatureRate(), 1e-3f);
  const float ds = vehicle.speedAt(-1, kmax, 0.0f) * seconds /
                   static_cast<float>(WHEEL_STEPS);
  const auto caught = [&](float angle)
  {
    for (int i = 0; i < WHEEL_STEPS; ++i)
    {
      const float share = (static_cast<float>(i) + 0.5f) / WHEEL_STEPS;
      angle = hitchStep(towed, angle, -ds, kmax * (2.0f * share - 1.0f));

      if (angle > most)
        return false;
    }

    return true;
  };

  if (!caught(0.0f))
    return 0.0f;

  return caught(most) ? most : lastGood(0.0f, most, caught);
}

float touchingFold(const VehicleModel& vehicle)
{
  if (!vehicle.trailer)
    return 0.0f;

  const Towed& towed = *vehicle.trailer;
  std::vector<std::pair<Footprint, const Box3*>> pairs;
  const Pose2 straight = trailerPose(towed, {}, 0.0f);

  for (const Box3& own : vehicle.boxes)
    for (const Box3& its : towed.boxes)
      if (its.front < towed.drawbar - COUPLING && own.bottom < its.top &&
          its.bottom < own.top &&
          !footprintsMeet(
              footprintOf(own, {}), footprintOf(its, straight), FOLD_ROOM))
        pairs.emplace_back(footprintOf(own, {}), &its);

  const auto clear = [&](float angle)
  {
    for (const float side : {1.0f, -1.0f})
    {
      const Pose2 at = trailerPose(towed, {}, side * angle);

      for (const auto& [own, its] : pairs)
        if (footprintsMeet(own, footprintOf(*its, at), FOLD_ROOM))
          return false;
    }

    return true;
  };

  float last = 0.0f;

  for (int i = 1; i <= SWING_STEPS; ++i)
  {
    const float angle = MOST_FOLD * static_cast<float>(i) / SWING_STEPS;

    if (!clear(angle))
      return lastGood(last, angle, clear);

    last = angle;
  }

  return MOST_FOLD;
}

} // namespace sfs::nav::vehicle
