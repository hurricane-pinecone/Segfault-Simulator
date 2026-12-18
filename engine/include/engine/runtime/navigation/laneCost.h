#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <memory>
#include <vector>

namespace sfs::nav
{

/**
 * A lane graph's lanes as a cost layer, for the fine searches a trip along
 * them makes where it gets on, rounds a corner and gets off
 * (vehicle::planLaneTrip()): its own lane, the one going its way, is cheapest,
 * by how much quicker it is to drive along it than off the lanes; the lane
 * beside it going the other way is a little dearer, rising from its own
 * lane's line to past the other's, so an agent keeps to its lane and swings
 * wide only where it needs the room; the verge just off a road is dearer than
 * open ground; and where lanes cross, at a junction, it's all its own lane.
 * Lanes are found through the graph's lane index, so a price reads only the
 * lanes near it, and allocates nothing.
 */
class LaneCost : public CostLayer
{
public:
  /** What the lanes and verges cost, as factors on time. */
  struct Prices
  {
    /**
     * Radians two lanes' ways must differ by, other than running opposite
     * ways, for a point on both to be where they cross.
     */
    float crossAngle = 0.35f;
    /**
     * What the lane going the other way costs on top of its own lane, half
     * way from its own lane's line to the other's; twice this at the other
     * lane's line and past it.
     */
    float otherLane = 0.12f;
    /** The least its own lane costs, however quick it is to drive along. */
    float ownLeast = 0.25f;
    /**
     * The most its own lane costs, so a lane is always cheaper than open
     * ground beside it.
     */
    float ownMost = 0.8f;
    /** What the verge costs on top of open ground. */
    float verge = 0.3f;
    /** Metres past a lane's strip the verge reaches. */
    float vergeWidth = 2.5f;
  };

  /**
   * Prices a graph's lanes for an agent.
   * @param lanes the lanes; null for none, ordinary ground everywhere
   * @param offSpeed m/s the agent goes off the lanes
   * @param topSpeed m/s the most it goes along any lane
   * @param prices what the lanes and verges cost
   */
  LaneCost(std::shared_ptr<const LaneGraph> lanes,
           float offSpeed,
           float topSpeed,
           const Prices& prices);

  /**
   * The factor at a pose: its own lane's (the nearest lane running along
   * the lanes it's on, going its way), and the other lane's on top where
   * it's toward it (the nearest running against it); the cheapest own lane
   * where lanes cross; the verge's beside them; 1 elsewhere.
   * @param pose where the agent's reference point is and which way it faces
   * @param mode unused, every mode paying the same
   * @return the factor
   */
  float factor(Pose2 pose, int mode) const override;

  /**
   * The least factor anywhere.
   * @return the cheapest own lane's
   */
  inline float floor() const override { return m_floor; }

  /**
   * Lower bounds of factor() over a raster's cells: each lane's own price
   * over the cells its strip comes into, 1 elsewhere.
   * @param origin the raster's lowest corner
   * @param cell a cell's size in metres
   * @param width cells across
   * @param height cells up
   * @param mode unused
   * @param out the bounds, row by row
   */
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override;

private:
  /**
   * How far two unit directions are from running along one line, either way:
   * the sine of the angle between them, unsigned.
   * @param a one direction
   * @param b the other
   * @return 0 along one line, 1 square across it
   */
  static float crossOf(glm::vec2 a, glm::vec2 b);
  /**
   * A lane's own price: the off-lane speed over the speed it's driven at,
   * kept between Prices::ownLeast and Prices::ownMost.
   * @param lane the lane
   * @return the factor
   */
  float own(const LaneGraph::Lane& lane) const;

  /** The least factor anywhere. */
  float m_floor = 1.0f;
  /** The lanes; null for none. */
  std::shared_ptr<const LaneGraph> m_lanes;
  /** m/s the agent goes off the lanes. */
  float m_offSpeed = 0.0f;
  /** What the lanes and verges cost. */
  Prices m_prices;
  /**
   * Metres round a point the lanes that bear on its price are looked for in:
   * past the far side of the lane beside its own, or its verge.
   */
  float m_reach = 0.0f;
  /** m/s the most the agent goes along any lane. */
  float m_topSpeed = 0.0f;
};

} // namespace sfs::nav
