#pragma once

#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/common.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>
#include <cstddef>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A stretch of a path: `length` metres in one gear (+1 forward, -1 backing
 * up), its curvature (1/m, + turning the vehicle left, as the wheel is)
 * going linearly from k0 to k1: a straight, an arc or a clothoid.
 */
struct Segment
{
  int gear = 1;
  float length = 0.0f;
  float k0 = 0.0f, k1 = 0.0f;
};

/** A point of a sampled path (every few centimetres). */
struct PathPoint
{
  float s = 0.0f; // metres along (driven either way)
  Pose2 pose;
  float curvature = 0.0f; // 1/m, the wheel's (+ left)
  int gear = 1;
  float hitch = 0.0f; // a trailer's angle on its hitch here
  float speed = 0.0f; // m/s, its speed profile (unsigned)
  float time = 0.0f;  // s from the start, by the profile
  int leg = 0;        // a caller's tag (which leg of its trip)
};

/**
 * A path's point part way between two of its samples.
 * @param a the sample before
 * @param b the sample after
 * @param s metres along the path, from a's to b's
 * @return the point there, in a's gear and leg
 */
inline PathPoint between(const PathPoint& a, const PathPoint& b, float s)
{
  const float t =
      b.s > a.s ? glm::clamp((s - a.s) / (b.s - a.s), 0.0f, 1.0f) : 0.0f;
  PathPoint out = a;
  out.s = s;
  out.pose.position = a.pose.position + t * (b.pose.position - a.pose.position);
  out.pose.heading =
      a.pose.heading + t * math::wrapAngle(b.pose.heading - a.pose.heading);
  out.curvature = a.curvature + t * (b.curvature - a.curvature);
  out.hitch = a.hitch + t * math::wrapAngle(b.hitch - a.hitch);
  out.speed = a.speed + t * (b.speed - a.speed);
  return out;
}

/** A path to follow: its segments from `start`, and their samples. */
struct VehiclePath
{
  int cusps() const
  {
    int n = 0;

    for (std::size_t i = 1; i < segments.size(); ++i)
      n += segments[i].gear != segments[i - 1].gear;

    return n;
  }
  float duration() const { return points.empty() ? 0.0f : points.back().time; }
  bool empty() const { return points.size() < 2; }
  Pose2 end() const { return points.empty() ? start : points.back().pose; }
  float length() const { return points.empty() ? 0.0f : points.back().s; }

  Pose2 start;
  float startHitch = 0.0f;
  std::vector<Segment> segments;
  std::vector<PathPoint> points;
};

/** Metres a way may end off where it was aimed and still arrive. */
constexpr float ARRIVES_METRES = 0.01f;

/** Radians a way may end off the heading it was aimed at and still arrive. */
constexpr float ARRIVES_RADIANS = 0.005f;

/**
 * Whether a way really got where it was aimed: a degenerate steering word may
 * not, and is dropped.
 * @param end where the way ends
 * @param target where it was aimed
 * @return true within ARRIVES_METRES and ARRIVES_RADIANS
 */
inline bool arrives(Pose2 end, Pose2 target)
{
  return glm::length(end.position - target.position) < ARRIVES_METRES &&
         std::abs(math::wrapAngle(end.heading - target.heading)) <
             ARRIVES_RADIANS;
}

} // namespace sfs::nav::vehicle
