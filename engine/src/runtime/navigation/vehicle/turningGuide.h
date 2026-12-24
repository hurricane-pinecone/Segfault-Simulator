#pragma once

#include "engine/core/util/flatHashMap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <span>

/**
 * The search's turning guide (routedSearch.cpp, hybridAStar.cpp). Internal to
 * the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * What it costs a vehicle to get to a goal from where it stands, the way it
 * faces and its turning circle counted. The obstacle heuristic knows only
 * where a pose is: with the goal behind a vehicle that has to drive off and
 * come round to it, every pose of the way round looks worse than standing
 * still, and a search led by it tries everything near the start first.
 *
 * It's a coarse search back from the goals towards the start, its poses binned
 * by cell and heading, over the solids and the ground a plan is checked and
 * priced by. A trailer is left out: it follows, and the search it leads swings
 * and checks it.
 */
class TurningGuide
{
public:
  /**
   * Searches back from the goals until the start is reached and somewhat past
   * it, there's nothing left to grow, or it has grown all it may.
   * @param rig the plan's rig: its boxes, turning circle, gears and ground
   * @param area the bounds it keeps within
   * @param goals the goals
   * @param from the start
   * @param most the most the way from the start may cost: past it, the start
   *   isn't reached
   */
  TurningGuide(const RigCheck& rig,
               const Rect& area,
               std::span<const Goal> goals,
               Pose2 from,
               float most = std::numeric_limits<float>::infinity());
  TurningGuide(const TurningGuide&) = delete;
  TurningGuide& operator=(const TurningGuide&) = delete;

  /**
   * The search cost from a pose to the nearest goal.
   * @param pose the pose
   * @return the cost; none where the guide didn't come
   */
  std::optional<float> at(Pose2 pose) const;

  /**
   * What a pose it didn't come to is taken to cost: more than the start does.
   * @return the search cost
   */
  float beyond() const;

  /**
   * The start it was searched to.
   * @return the pose
   */
  inline Pose2 from() const { return m_from; }

  /**
   * How many poses it settled.
   * @return the count
   */
  inline uint32_t grown() const { return m_grown; }

  /**
   * The search cost from the start to the nearest goal.
   * @return the cost; none when the start wasn't reached
   */
  inline std::optional<float> startCost() const { return m_startCost; }

private:
  /**
   * The bin of a pose left in a gear.
   * @param pose the pose
   * @param gear the gear
   * @return its key
   */
  uint64_t binOf(Pose2 pose, int gear) const;

  /**
   * A plan's request for its vehicle alone, driven as its rig may be.
   * @param rig the plan's rig
   * @return the request
   */
  static PlanRequest soloOf(const RigCheck& rig);

  /** Metres across its cells. */
  float m_cell = 1.5f;
  /** The search cost to the nearest goal from each bin. */
  FlatHashMap<uint64_t, float> m_costs;
  /** The start. */
  Pose2 m_from;
  /** The most any pose it settled costs. */
  float m_furthest = 0.0f;
  /** Poses settled. */
  uint32_t m_grown = 0;
  /** The plan's request, for the vehicle alone. */
  PlanRequest m_request;
  /** THE check of the vehicle alone. */
  RigCheck m_solo;
  /** The search cost from the start. */
  std::optional<float> m_startCost;
};

} // namespace sfs::nav::vehicle
