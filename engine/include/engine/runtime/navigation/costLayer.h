#pragma once

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <memory>
#include <span>
#include <vector>

namespace sfs::nav
{

/**
 * Where a cost layer's cells lie, and what an agent's footprint pays over
 * them: Nav2's costmap. The cells are squares of a lattice over the world,
 * each holding a factor on time the agent's reference point pays standing in
 * it, and infinity where no part of its footprint may ever be, such as a
 * lawn a car's wheels keep off. The planner reads the factor where the
 * reference point is and looks for barred cells under the footprint's
 * ground samples (groundSamples()), O(1) a sample.
 */
struct CostCells
{
  /**
   * Whether any cell may be barred; false when none is, so only the cell
   * under the reference point is read.
   */
  bool barring = true;
  /**
   * Metres of a cell's side; 0 for a layer with no cells, whose factor() is
   * all it has.
   */
  float cell = 0.0f;
  /**
   * What each second costs besides while a footprint that starts over barred
   * cells gets off them: within the planner's escape reach of where its way
   * starts, never over more of them than it started over. 0 bars them even
   * then.
   */
  float escape = 0.0f;
  /** The least factor any cell holds, for the heuristic. */
  float least = 1.0f;
  /** The lattice's origin: the lowest corner of its cell (0, 0). */
  glm::vec2 origin{0.0f};
  /**
   * What each second costs besides while any of the agent's overhanging
   * boxes, those its plan lets reach over barred cells (such as a raised
   * part clearing a low hedge), is over them.
   */
  float overhang = 0.0f;
};

/**
 * What ground costs to drive over, as a factor on time: 1 for ordinary
 * ground, 0.85 for a paved path, more for rough ground, and infinity for
 * never, in that configuration (a car's body over a lawn). A layer prices a
 * pose by factor(), which may turn on its heading (a lane driven the wrong
 * way), and, where it has cells (costCells()), by the cells it fills in
 * (fillCells()) under the agent's footprint: the planner multiplies the two.
 * Thread-safe and fixed for a plan, as Space is. `mode` is the configuration
 * the agent is driven in (VehicleModel's modes, such as a load carried or a
 * part lowered); a layer that doesn't care ignores it.
 */
class CostLayer
{
public:
  virtual ~CostLayer() = default;

  /**
   * Where the layer's cells lie and what a footprint pays over them.
   * @return its cells; `cell` 0, the default, for none
   */
  virtual CostCells costCells() const { return {}; }

  /**
   * The factor on time a pose pays besides the layer's cells.
   * @param pose where the agent's reference point is and which way it faces
   * @param mode the configuration it's driven in
   * @return the factor: 1 ordinary, the default; infinity where it may never
   * be
   */
  virtual float factor([[maybe_unused]] Pose2 pose,
                       [[maybe_unused]] int mode) const
  {
    return 1.0f;
  }

  /**
   * Fills a block of the layer's cells, its lattice's costCells(): each the
   * factor its reference point pays there, infinity where no part of a
   * footprint may be. A layer with no cells leaves `out` as it is.
   * @param first the block's first cell, x and y in the lattice
   * @param width cells across
   * @param height cells up
   * @param mode the configuration it's driven in
   * @param out the factors, row by row, `width` times `height` of them
   */
  virtual void fillCells([[maybe_unused]] glm::ivec2 first,
                         [[maybe_unused]] int width,
                         [[maybe_unused]] int height,
                         [[maybe_unused]] int mode,
                         [[maybe_unused]] std::span<float> out) const
  {
  }

  /**
   * The lowest factor() gives anywhere, so the heuristic stays admissible;
   * the cells' own is CostCells::least.
   * @return the factor; 1 by default
   */
  virtual float floor() const { return 1.0f; }

  /**
   * Whether nothing may stop and wait at a point, such as in a gateway or a
   * pedestrian crossing.
   * @param point the point
   * @return true where nothing may wait; false by default
   */
  virtual bool noWait([[maybe_unused]] glm::vec2 point) const { return false; }

  /**
   * Lower bounds of factor() over a raster's cells, for the 2D heuristic: a
   * cell's is never more than the factor anywhere in it, at any heading, so
   * infinity only where the whole cell is barred. The layer's own cells are
   * bounded by the planner.
   * @param origin the raster's lowest corner
   * @param cell a cell's size in metres
   * @param width cells across
   * @param height cells up
   * @param mode the configuration it's driven in
   * @param out the bounds, row-major, resized to fit; floor() everywhere by
   * default
   */
  virtual void raster(glm::vec2 origin,
                      float cell,
                      int width,
                      int height,
                      int mode,
                      std::vector<float>& out) const;
};

/**
 * Several layers as one (NavigationSystem's: each a game's, by name): the
 * factors multiply (a paved path over rough ground), nothing may wait where
 * any says so. The first layer with cells lays the lattice and says what a
 * footprint pays over barred cells; any other layer's cells are read at the
 * middle of each of its cells and multiplied in.
 */
class CombinedCost : public CostLayer
{
public:
  /**
   * Combines layers.
   * @param layers the layers, each non-null
   */
  explicit CombinedCost(std::vector<std::shared_ptr<const CostLayer>> layers);

  CostCells costCells() const override;

  float factor(Pose2 pose, int mode) const override;

  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int mode,
                 std::span<float> out) const override;

  float floor() const override;

  bool noWait(glm::vec2 point) const override;

  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override;

private:
  /** The first layer with cells, which lays the lattice; -1 for none. */
  int m_cellsOf = -1;
  /** The layers. */
  std::vector<std::shared_ptr<const CostLayer>> m_layers;
};

/**
 * A layer that keeps a plan within a window: an oriented rectangle the
 * agent's reference point never leaves, its base layer's ground inside and
 * barred outside, as a keep-in zone (Nav2's keepout filter turned round). A
 * search kept to a window that grows every pose it can reach within it
 * proves there's no way within it.
 */
class WindowCost : public CostLayer
{
public:
  /**
   * Keeps a layer to a window.
   * @param base the ground inside; null for ordinary ground
   * @param frame the window's frame: its origin, and its heading the
   * window's x axis
   * @param lo the window's lowest corner in the frame
   * @param hi its highest corner in the frame
   */
  WindowCost(std::shared_ptr<const CostLayer> base,
             Pose2 frame,
             glm::vec2 lo,
             glm::vec2 hi);

  /**
   * Whether a point is within the window.
   * @param point the point
   * @return true inside it, edges included
   */
  bool contains(glm::vec2 point) const;

  /** The base layer's cells. */
  CostCells costCells() const override;

  float factor(Pose2 pose, int mode) const override;

  /** The base layer's cells, the window aside: it bars the reference point. */
  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int mode,
                 std::span<float> out) const override;

  float floor() const override;

  bool noWait(glm::vec2 point) const override;

  /**
   * The base layer's bounds, infinity for the cells wholly outside the
   * window.
   */
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override;

private:
  /**
   * A point in the window's frame.
   * @param point the point
   * @return the point along the frame's x axis and to its left
   */
  glm::vec2 local(glm::vec2 point) const;

  /** The ground inside; null for ordinary ground. */
  std::shared_ptr<const CostLayer> m_base;
  /** The window's frame. */
  Pose2 m_frame;
  /** The window's highest corner in its frame. */
  glm::vec2 m_hi;
  /** The window's lowest corner in its frame. */
  glm::vec2 m_lo;
};

} // namespace sfs::nav
