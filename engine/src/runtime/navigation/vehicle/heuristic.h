#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "heuristic2d.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstdint>
#include <memory>

/**
 * The window search's obstacle heuristic as a search reads it
 * (hybridAStar.cpp).
 * Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * A search's obstacle heuristic (ObstacleHeuristic, shared by the plans over
 * the same area), read through here. Before it's set, as for a search's first
 * shot from its start, it knows nothing: nothing's blocked, and nowhere is in
 * the area.
 */
class Heuristic
{
public:
  /**
   * The obstacle heuristic's seconds from a point.
   * @param p the point
   * @return seconds; 0 for a goal region, UNKNOWN outside or unreached
   */
  float at(glm::vec2 p) const;

  /**
   * Whether the reference point there certainly touches, with a solid within
   * the rig's inscribed half width: a word through it needn't be checked.
   * @param p the point
   * @return true when it's blocked
   */
  bool blocked(glm::vec2 p) const;

  /**
   * Whether a point is in the area searched.
   * @param p the point
   * @return true when it's in
   */
  bool contains(glm::vec2 p) const;

  /**
   * The metres of the obstacle heuristic's way from a point.
   * @param p the point
   * @return metres; 0 for a goal region, UNKNOWN outside or unreached
   */
  float metresAt(glm::vec2 p) const;

  /**
   * Whether there's no heuristic, for a goal region.
   * @return true for a goal region
   */
  inline bool none() const { return m_obstacle && m_obstacle->none(); }

  /**
   * The obstacle heuristic.
   * @return it; null before it's set
   */
  inline const ObstacleHeuristic* obstacle() const { return m_obstacle.get(); }

  /**
   * Sets the obstacle heuristic, or lets it go.
   * @param obstacle the heuristic; null for none
   */
  void reset(std::shared_ptr<const ObstacleHeuristic> obstacle);

private:
  /**
   * The obstacle heuristic's cell a point is in.
   * @param p the point
   * @return its row-major index; -1 outside, or before the heuristic is set
   */
  int64_t indexOf(glm::vec2 p) const;

  /** The obstacle heuristic, shared. */
  std::shared_ptr<const ObstacleHeuristic> m_obstacle;
};

} // namespace sfs::nav::vehicle
