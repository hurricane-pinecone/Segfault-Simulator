#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

/**
 * The window search's 2D heuristic (hybridAStar.cpp): the ground rastered for
 * a rig, the seconds round what's solid to the goals laid over it, and what
 * plans share of them. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

class Motions;

/**
 * The ground a search's heuristic is laid over, rastered once for an area: the
 * cells the rig's reference point can't be on, with something solid within
 * its inscribed half width; every cell's distance to the nearest of those, by
 * the engine's exact distance transform; and the cost layer's least factor in
 * each. It depends on the area and the rig alone, so the searches over one
 * area share it (HeuristicCache).
 */
class HeuristicGround
{
public:
  /**
   * Rasters the ground of an area for a rig, over frame()'s cells.
   * @param rig the vehicle and its space and costs
   * @param area the area searched
   */
  void build(const Motions& rig, Rect area);

  /**
   * Metres from each cell's middle to the nearest solid cell's middle, row by
   * row (distanceField()); empty before it's rastered.
   * @return the distances
   */
  inline const std::vector<float>& clear() const { return m_clear; }

  /**
   * The cost layer's least factor in each cell, row by row.
   * @return the factors
   */
  inline const std::vector<float>& factor() const { return m_factor; }

  /**
   * Lays its cells over an area, Tunables::heuristicCell across, with nothing
   * rastered: a goal region's ground, which has no heuristic laid.
   * @param rig the vehicle, for its tunables
   * @param area the area searched
   */
  void frame(const Motions& rig, Rect area);

  /**
   * Its cells.
   * @return the grid
   */
  inline const Grid2& grid() const { return m_grid; }

  /**
   * 1 for each cell the reference point can't be on, row by row; empty before
   * it's rastered.
   * @return the cells
   */
  inline const std::vector<uint8_t>& solid() const { return m_solid; }

private:
  /** Metres from each cell's middle to the nearest solid cell's middle. */
  std::vector<float> m_clear;
  /** The cost layer's least factor in each cell, row by row. */
  std::vector<float> m_factor;
  /** Its cells. */
  Grid2 m_grid;
  /** 1 for each cell the reference point can't be on, row by row. */
  std::vector<uint8_t> m_solid;
};

/**
 * The obstacle heuristic (Nav2 Smac's, after Dolgov et al.'s 2D map): seconds
 * to the nearest goal round what's solid, the walls pushed out by the
 * vehicle's inscribed half width, at top speed over the cost layer's
 * factors, so never more than the real time but where room is priced:
 * keeping room, the cells near solids are priced with the room's factor too,
 * as Nav2 Smac prices its cells with their cost, which can be more than the
 * real time down the middle of a narrow gap, as a weighted search's guide may
 * be. The metres of each cell's way are kept beside its seconds, so the time
 * lost getting up to speed is reckoned over the way round what's solid, not
 * the straight line through it.
 *
 * A Dijkstra wavefront from the goals over the whole window, made once for
 * an area and goals: every search over the same shares it (HeuristicCache),
 * on any thread, read without a lock.
 */
class ObstacleHeuristic
{
public:
  /**
   * Builds it over a ground for goals: the wavefront, done.
   * @param rig the vehicle
   * @param over the ground it's laid over
   * @param goals the goals' poses; none for a goal region, which has no
   * heuristic
   */
  void build(const Motions& rig,
             std::shared_ptr<const HeuristicGround> over,
             const std::vector<Pose2>& goals);

  /**
   * The ground's factor by cell, the room's on top, row by row.
   * @return the factors
   */
  inline const std::vector<float>& factor() const { return m_factor; }

  /**
   * The ground it's laid over.
   * @return the ground
   */
  inline const HeuristicGround& ground() const { return *m_ground; }

  /**
   * Metres from a cell to the nearest goal along the way its seconds are
   * reckoned over.
   * @param i the cell's row-major index
   * @return metres; UNKNOWN where no way gets
   */
  inline float metresAt(std::size_t i) const { return m_metres[i]; }

  /**
   * Whether it's a goal region's, with no heuristic.
   * @return true for a goal region
   */
  inline bool none() const { return m_none; }

  /**
   * Whether goals are sealed off from a start round what's solid and the
   * barred ground, the relaxation of every rig's way: the goals' cells,
   * spread over every cell the reference point may be on (no solid within
   * the rig's inscribed half width, its ground not barred), never meet the
   * area's edge, nor come next to the start's cell. Then
   * no way at all gets there, whatever the rig's turns: Dolgov's 2D map
   * coming back infinite, known before anything is grown. Every solid cell
   * that seals it off is checked exactly first, as the 2D raster may mark
   * one the rig fits over or under.
   * @param rig the plan's vehicle
   * @param goals the goals' poses
   * @param start where the way starts
   * @param walls given the solids that seal the goals off nearest the start,
   * a few, each once, when they're sealed off
   * @return true when they're sealed off
   */
  bool sealedFrom(const Motions& rig,
                  std::span<const Pose2> goals,
                  glm::vec2 start,
                  std::vector<Space::Hit>& walls) const;

  /**
   * Seconds from a cell to the nearest goal.
   * @param i the cell's row-major index
   * @return seconds; UNKNOWN where no way gets
   */
  inline float secsAt(std::size_t i) const { return m_secs[i]; }

private:
  /**
   * Prices every free cell within the inscribed half width and the room of
   * something solid with Motions::roomAround()'s factor, on top of the
   * ground's; the rest have room enough.
   * @param rig the vehicle
   */
  void priceRoom(const Motions& rig);

  /**
   * The wavefront from the goals' cells over every cell that isn't solid:
   * each step a cell's length times the lesser factor of the two cells, over
   * `speed`, each cell's seconds and its way's metres set.
   * @param goals the goals' poses
   * @param speed m/s the cells are crossed at
   */
  void spread(const std::vector<Pose2>& goals, float speed);

  /**
   * The box sealedFrom() checks a solid cell with exactly: a square round
   * the cell's middle, in the height band of the rig's box round its
   * reference point, that meets a solid only where the rig standing anywhere
   * in the cell would.
   * @param rig the vehicle
   * @param cell the raster's cell size
   * @return the box; none when the rig is too slim for any
   */
  static std::optional<Box3> wallProbe(const Motions& rig, float cell);

  /** The ground's factor by cell, the room's on top. */
  std::vector<float> m_factor;
  /** The ground it's laid over, shared. */
  std::shared_ptr<const HeuristicGround> m_ground;
  /** Each cell's way's metres to the nearest goal; UNKNOWN unreached. */
  std::vector<float> m_metres;
  /** True for a goal region: no heuristic. */
  bool m_none = false;
  /** Each cell's seconds to the nearest goal; UNKNOWN unreached. */
  std::vector<float> m_secs;
};

/**
 * The heuristic's parts a plan's window searches have built, for its other
 * windows and, with a planning state, every later plan over the same Space
 * and CostLayer for the same vehicle, mode, tunables and speed cap
 * (PlanMemory::heuristicsFor()) to share where what they're built from is the
 * same, as a heuristic is a function of those and of the area and goals it's
 * matched by.
 */
struct HeuristicCache
{
  /** An obstacle heuristic and what it was built from. */
  struct Obstacle
  {
    /** The area searched. */
    Rect area;
    /** The goals' poses. */
    std::vector<Pose2> goals;
    /** The heuristic. */
    std::shared_ptr<const ObstacleHeuristic> map;
  };

  /** A ground and the area it was rastered over. */
  struct Ground
  {
    /** The area searched. */
    Rect area;
    /** The ground. */
    std::shared_ptr<const HeuristicGround> ground;
  };

  /** The most of each kept; past it the oldest is let go. */
  static constexpr std::size_t MOST = 8;

  /** The grounds rastered. */
  std::vector<Ground> grounds;
  /** The obstacle heuristics built. */
  std::vector<Obstacle> obstacles;
  /** Guards both, as plans on several threads may share one. */
  std::mutex mutex;
};

/**
 * The obstacle heuristic for goals over an area: the cache's if one was built
 * from the same, else built, on the cache's ground for the area if it has
 * one, and kept there.
 * @param rig the vehicle
 * @param area the area searched
 * @param goals the goals' poses
 * @param cache the cache; null to build it afresh
 * @return the heuristic
 */
std::shared_ptr<const ObstacleHeuristic>
obstacleFor(const Motions& rig,
            Rect area,
            const std::vector<Pose2>& goals,
            HeuristicCache* cache);

} // namespace sfs::nav::vehicle
