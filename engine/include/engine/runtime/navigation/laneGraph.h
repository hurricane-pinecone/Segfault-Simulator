#pragma once

#include "engine/core/util/functionRef.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav
{

/**
 * A network of lanes to drive along (roads, tracks, aisles: whatever the game
 * says they are). The game decides the graph: its nodes (junctions, ends),
 * its DIRECTED lanes between them, each with the line it's driven along (a
 * lane's centreline, on whichever side of its road the game keeps to), how
 * fast it may be driven and what a second along it costs. Lanes meet at
 * nodes: a lane ending at a node goes on along any lane starting there but
 * the one back the way it came.
 *
 * route() is the coarse stage of a long trip, the textbook road router: onto
 * the lanes near the start, an edge-based A* over the lanes (Geisberger and
 * Vetter 2011, as OSRM and GraphHopper search), each lane priced by its time
 * and each turn from one lane onto the next by its angle, and off at the
 * lanes near the goal; handed back as stretches to drive without a stop,
 * each joined to the next (a corner at a junction) and to the trip's ends by
 * a short fine search (vehicle::planLaneTrip()). Immutable once handed to the
 * NavigationSystem (setLaneGraph()): any number of plans use it at once.
 *
 * Memory: each lane's line and its points' distances along it, a list of the
 * lanes leaving each node, and a uniform grid of lane segments over the
 * lanes' bounds (the lane index), all built by addLane(); a search allocates
 * its own per-lane arrays.
 */
class LaneGraph
{
public:
  /** A directed lane from one node to another. */
  struct Lane
  {
    /** The node it leaves. */
    int from = -1;
    /** The node it comes to. */
    int to = -1;
    /** The line it's driven along, from `from`'s end to `to`'s. */
    std::vector<glm::vec2> line;
    /** m/s: the most it's driven at. */
    float speed = 10.0f;
    /** What a second along it costs, a factor: below 1 preferred. */
    float cost = 1.0f;
    /** The game's own, such as which road it belongs to. */
    uint32_t tag = 0;
    /**
     * Metres across the strip it's driven in, `line` down its middle: half
     * its road's carriageway for a lane beside another going the other way,
     * the whole of it for one lane driven both ways.
     */
    float width = 3.5f;
  };

  /** A lane near a point, as beside() finds it. */
  struct Beside
  {
    /**
     * Metres from the lane's line to the point, less than 0 where the point
     * is on the line's right the way the lane is driven.
     */
    float across = 0.0f;
    /** Metres along the lane to the line's nearest point. */
    float along = 0.0f;
    /** Metres from the point to the line's nearest point. */
    float distance = 0.0f;
    /** The lane. */
    int lane = -1;
    /** The unit direction the lane is driven at its nearest point. */
    glm::vec2 way{1.0f, 0.0f};
  };

  /**
   * A stretch of lanes to drive without a stop: their lines joined, and how
   * much of it is driven, cut back at its ends for the turns either side.
   */
  struct Stretch
  {
    /** Metres along `line` where it's driven from. */
    float from = 0.0f;
    /** Its lanes' line, in the order it's driven. */
    std::vector<glm::vec2> line;
    /** m/s: the least of its lanes' speeds. */
    float speed = 10.0f;
    /** Its lanes' tags, in order, each once where lanes with it run on. */
    std::vector<uint32_t> tags;
    /** Metres along `line` where it's driven to. */
    float to = 0.0f;
  };

  /** How a trip takes the lanes, for the rig driving it. */
  struct Options
  {
    /** Radians: a junction turned more than this is a corner. */
    float corner = 0.35f;
    /** Metres cut back either side of a corner on top of the turn's own. */
    float cornerRoom = 3.0f;
    /**
     * Radians: the sharpest turn a corner's cut is reckoned for; a sharper
     * one is cut as this.
     */
    float cutTurnMost = 2.6f;
    /**
     * Metres: lanes this much further from a trip's end than the nearest are
     * still taken as its ends (the other way along the same road, a road
     * beside it): the search picks.
     */
    float endSlack = 6.0f;
    /**
     * Metres along the first lane before the first stretch starts, and short
     * of where it leaves the last: room to turn on and off.
     */
    float lead = 8.0f;
    /**
     * Metres: a stretch shorter than this after its cuts is left out (the
     * searches either side join it).
     */
    float least = 4.0f;
    /** m/s the rig goes off the lanes, getting on and off. */
    float offSpeed = 5.0f;
    /** Metres: the rig's turning radius, which corners are cut back for. */
    float radius = 6.0f;
    /** Metres: the most a trip's ends may be from a lane. */
    float reach = 30.0f;
    /** m/s the most the rig goes along any lane, whatever its speed. */
    float topSpeed = std::numeric_limits<float>::infinity();
  };

  /** Where a point is nearest a lane: which, how far along it, how far. */
  struct Spot
  {
    /** The lane; -1 for none. */
    int lane = -1;
    /** Metres along it. */
    float along = 0.0f;
    /** Metres from the point. */
    float distance = 0.0f;
  };

  /**
   * Seconds the trip takes going there off the lanes, given the seconds it
   * takes by them: any answer that long or longer means the same, so only a
   * quicker way need be looked for. It's asked only when the way along the
   * lanes is no quicker than straight there at Options::offSpeed, the least a
   * way off them could take.
   */
  using FreeSeconds = FunctionRef<float(float byLanes)>;
  /**
   * Seconds a corner costs over driving on along the lanes, given the
   * radians it turns (more than Options::corner) and the m/s the rig drives
   * the lane it comes off and the lane it goes onto.
   */
  using TurnSeconds = FunctionRef<float(float turn, float in, float out)>;

  /**
   * Adds a lane: its line needs two points or more, and its nodes must be
   * the graph's.
   * @param lane the lane
   * @return its index; -1 when it can't be added
   */
  int addLane(Lane lane);

  /**
   * Adds a node.
   * @param at where it is
   * @return its index
   */
  int addNode(glm::vec2 at);

  /**
   * The lanes whose lines come within a distance of a point, from the lane
   * index, allocating nothing: each lane once, at its nearest point.
   * @param p the point
   * @param reach metres they may be from it at most
   * @param out filled with them, the nearest kept where there are more than
   *   it holds, in no order
   * @return how many it holds
   */
  std::size_t beside(glm::vec2 p, float reach, std::span<Beside> out) const;

  /** The lanes, by index. */
  inline const std::vector<Lane>& lanes() const { return m_lanes; }

  /**
   * The lane whose strip a point is in (Lane::width): the nearest whose line
   * is within half its width.
   * @param p the point
   * @return the lane; -1 off every lane
   */
  int laneUnder(glm::vec2 p) const;

  /**
   * The nearest lane to a point.
   * @param p the point
   * @param within metres it may be from the point at most
   * @return the spot on the lane; lane -1 for none within reach
   */
  Spot nearest(glm::vec2 p, float within) const;

  /** The nodes, by index. */
  inline const std::vector<glm::vec2>& nodes() const { return m_nodes; }

  /**
   * The quickest way along the lanes from one point to another (A* over the
   * lanes by travel time): getting on and off at Options::offSpeed, each lane
   * its length times its cost over the speed it's driven at, each corner
   * what `turnSeconds` prices it at, and never turning back the way it came
   * at a node.
   * @param from where the trip starts
   * @param to where it ends
   * @param options how it takes the lanes
   * @param freeSeconds the seconds the trip takes off the lanes: the lanes
   *   are taken only when quicker
   * @param turnSeconds the price of each corner
   * @return the stretches to drive; nothing when either end is further than
   *   Options::reach from every lane, there's no way through, or it isn't
   *   quicker than `freeSeconds`
   */
  std::optional<std::vector<Stretch>> route(glm::vec2 from,
                                            glm::vec2 to,
                                            const Options& options,
                                            FreeSeconds freeSeconds,
                                            TurnSeconds turnSeconds) const;

  /** Metres: the widest lane's width (Lane::width); 0 with no lanes. */
  inline float widest() const { return m_widest; }

private:
  /** A part of a lane a way drives: from `a0` metres along it to `a1`. */
  struct Piece
  {
    int lane = -1;
    float a0 = 0.0f;
    float a1 = 0.0f;
  };

  /** One segment of a lane's line, as the lane index holds it. */
  struct SegmentRef
  {
    int lane = 0;
    int segment = 0;
  };

  /**
   * The lanes' segments in the lane index's cells a square round a point
   * overlaps, each handed to `visit` with the line's nearest point.
   * @param p the point
   * @param reach metres from the point to the square's sides
   * @param visit given the lane, the segment and how far along it, 0 to 1,
   *   the nearest point is
   */
  template <typename Visit>
  void eachSegmentNear(glm::vec2 p, float reach, Visit&& visit) const;
  /**
   * Lays the lane index again over its bounds grown to hold some cells, with
   * room to grow, every lane in it.
   * @param lo the least cell it must hold, x and y
   * @param hi the most
   */
  void growIndex(glm::ivec2 lo, glm::ivec2 hi);
  /**
   * Adds a lane's segments to the lane index, growing it to hold them.
   * @param lane the lane's index
   */
  void index(int lane);
  /**
   * The line of a part of a lane: its points from `a0` to `a1`, the ends
   * where they fall.
   * @param piece the part
   * @return the line
   */
  std::vector<glm::vec2> lineOf(const Piece& piece) const;
  /**
   * The lanes near a point: every lane within `reach`, and within `slack`
   * of the nearest of them, nearest first; the same as a scan of every
   * segment of every lane.
   * @param p the point
   * @param reach metres they may be from it at most
   * @param slack metres further than the nearest they may be
   * @return the spot on each, by distance then lane
   */
  std::vector<Spot> near(glm::vec2 p, float reach, float slack) const;
  /**
   * The point a distance along a lane.
   * @param lane the lane
   * @param along metres along it
   * @return the point
   */
  glm::vec2 pointAt(int lane, float along) const;
  /**
   * The edge-based A* over the lanes: the quickest way from the lanes near
   * the start to those near the goal.
   * @param ons the spots it may get on at
   * @param offs the spots it may get off at
   * @param to where the trip ends
   * @param options how it takes the lanes
   * @param turnSeconds the price of each corner
   * @param seconds given the way's seconds
   * @return the lane pieces in order; empty for no way
   */
  std::vector<Piece> search(const std::vector<Spot>& ons,
                            const std::vector<Spot>& offs,
                            glm::vec2 to,
                            const Options& options,
                            TurnSeconds turnSeconds,
                            float& seconds) const;
  /**
   * Seconds a metre of a lane takes: its cost over the speed it's driven at.
   * @param lane the lane
   * @param options how it takes the lanes
   * @return seconds a metre
   */
  float secondsPerMetre(int lane, const Options& options) const;
  /**
   * The m/s a lane is driven at: its speed, held to Options::topSpeed.
   * @param lane the lane
   * @param options how it takes the lanes
   * @return m/s
   */
  float speedOf(int lane, const Options& options) const;
  /**
   * A way's pieces as stretches to drive: joined where lanes run on, broken
   * at corners and cut back either side of them, and at the trip's ends.
   * @param path the pieces in order
   * @param options how it takes the lanes
   * @return the stretches
   */
  std::vector<Stretch> stretchesOf(const std::vector<Piece>& path,
                                   const Options& options) const;
  /**
   * Radians a lane turns onto the next at their node.
   * @param from the lane it comes off
   * @param to the lane it goes onto
   * @return radians, 0 straight on, up to pi
   */
  float turnAt(int from, int to) const;

  /** Per lane: metres along its line at each point. */
  std::vector<std::vector<float>> m_along;
  /** The lane index: each cell's segments, row by row. */
  std::vector<std::vector<SegmentRef>> m_cells;
  /** The lane index's cells across, x and y. */
  glm::ivec2 m_cellsAcross{0};
  /** The lane index's first cell, x and y. */
  glm::ivec2 m_cellsLo{0};
  /** Per lane: radians it heads where it ends. */
  std::vector<float> m_endHeading;
  /** The lanes, by index. */
  std::vector<Lane> m_lanes;
  /** The nodes, by index. */
  std::vector<glm::vec2> m_nodes;
  /** Per node: the lanes leaving it. */
  std::vector<std::vector<int>> m_out;
  /** Metres the furthest any lane starts from its node. */
  float m_startGap = 0.0f;
  /** Per lane: radians it heads where it starts. */
  std::vector<float> m_startHeading;
  /** Metres: the widest lane's width. */
  float m_widest = 0.0f;
};

} // namespace sfs::nav
