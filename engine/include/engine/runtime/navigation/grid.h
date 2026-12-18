#pragma once

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sfs::nav
{

/** A cell's diagonal over its side: the octile step to a diagonal neighbour. */
inline constexpr float SQRT2 = 1.41421356f;
/** What an octile distance adds per cell of its shorter side. */
inline constexpr float SQRT2_LESS_ONE = 0.41421356f;
/**
 * The most an 8-connected way, an octile or chamfer distance, overstates the
 * straight line it stands for: 1 / cos(pi / 8). Divided by it, a distance is
 * kept on the low side.
 */
inline constexpr float OCTILE_OVER = 1.0824f;
/**
 * Cells a grid way's length may overstate by at its two ends, a cell's width
 * either end: taken off it, a distance is kept on the low side.
 */
inline constexpr float OCTILE_END_CELLS = 2.0f;
/**
 * A cell's half diagonal over its side, rounded up: a point in a cell lies
 * within this many cells of the cell's middle.
 */
inline constexpr float HALF_DIAGONAL = 0.71f;
/** The 8 neighbours' x offsets: the 4 across first, then the 4 diagonal. */
inline constexpr int NEIGHBOUR_X[8] = {1, -1, 0, 0, 1, 1, -1, -1};
/** The 8 neighbours' y offsets, in NEIGHBOUR_X's order. */
inline constexpr int NEIGHBOUR_Y[8] = {0, 0, 1, -1, 1, -1, 1, -1};
/** The 8 directions' x steps, anticlockwise from +x. */
inline constexpr int DIRECTION_X[8] = {1, 1, 0, -1, -1, -1, 0, 1};
/** The 8 directions' y steps, in DIRECTION_X's order. */
inline constexpr int DIRECTION_Y[8] = {0, 1, 1, 1, 0, -1, -1, -1};

/** A block of a grid's cells, both corners in it. */
struct CellRange
{
  /** The low corner's cell. */
  glm::ivec2 lo{0};
  /** The high corner's cell; below `lo` on either axis for none. */
  glm::ivec2 hi{-1};
};

/**
 * A grid of square cells over the ground, row by row from its low corner:
 * where a point falls, where a cell's middle is, and a cell's index. THE grid
 * maths of navigation's rasters (the coarse graph, the clearance fields, the
 * search's heuristics), so each turns a point into a cell the same way.
 */
struct Grid2
{
  /**
   * The cell a point falls in, on the grid or off it.
   * @param p the point
   * @return its column and row, either below 0 or past the last off the grid
   */
  inline glm::ivec2 cellOf(glm::vec2 p) const
  {
    return glm::ivec2(glm::floor((p - origin) / cell));
  }

  /**
   * How many cells it has.
   * @return w * h
   */
  inline std::size_t cells() const
  {
    return static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  }

  /**
   * The middle of a cell.
   * @param x the cell's column
   * @param y the cell's row
   * @return the point
   */
  inline glm::vec2 centreOf(int x, int y) const
  {
    return origin + (glm::vec2(x, y) + 0.5f) * cell;
  }

  /**
   * Whether a cell is on the grid.
   * @param c the cell's column and row
   * @return true when it is
   */
  inline bool contains(glm::ivec2 c) const
  {
    return c.x >= 0 && c.y >= 0 && c.x < w && c.y < h;
  }

  /**
   * A cell's index, row by row.
   * @param x its column
   * @param y its row
   * @return the index
   */
  inline std::size_t index(int x, int y) const
  {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
           static_cast<std::size_t>(x);
  }

  /**
   * The index of the cell a point falls in. Most of a raster search's time
   * goes here, so it truncates: a point off the low side is off the grid
   * anyway.
   * @param p the point
   * @return the index; -1 off the grid
   */
  inline int64_t indexOf(glm::vec2 p) const
  {
    const float fx = (p.x - origin.x) / cell;
    const float fy = (p.y - origin.y) / cell;

    if (!(fx >= 0.0f && fy >= 0.0f))
      return -1;

    const int x = static_cast<int>(fx);
    const int y = static_cast<int>(fy);
    return x >= w || y >= h ? -1 : static_cast<int64_t>(y) * w + x;
  }

  /**
   * The cells a box of ground falls in, cut to the grid.
   * @param lo the box's low corner
   * @param hi its high corner
   * @return the cells; none when it's off the grid
   */
  inline CellRange rangeOf(glm::vec2 lo, glm::vec2 hi) const
  {
    const glm::ivec2 a = cellOf(lo);
    const glm::ivec2 b = cellOf(hi);
    return {.lo = {std::max(a.x, 0), std::max(a.y, 0)},
            .hi = {std::min(b.x, w - 1), std::min(b.y, h - 1)}};
  }

  /** Metres across a cell. */
  float cell = 1.0f;
  /** Cells down. */
  int h = 0;
  /** The low corner of its first cell. */
  glm::vec2 origin{0.0f};
  /** Cells across. */
  int w = 0;
};

/**
 * An 8-way chamfer distance over a raster, in place: each cell becomes the
 * least of its own value and its neighbours' plus the step to them, over two
 * passes, forward and back. It overstates the true distance by up to 8.24%.
 * @param d the raster, row by row: 0 at what it measures from, large elsewhere
 * @param w cells across
 * @param h cells down
 * @param straight the step to a neighbour across or down
 * @param diagonal the step to a diagonal neighbour
 */
void chamfer(std::vector<float>& d,
             int w,
             int h,
             float straight,
             float diagonal);

/**
 * Which of a number of equal arcs round the circle a heading is in, the first
 * starting at +x. Centred, the arcs are taken by their middles instead: the
 * arc whose middle is the last at or before the heading, so the heading lies
 * between its middle and the next arc's, as a map that keeps a value at each
 * arc's middle reads the two either side.
 * @param heading radians
 * @param bins how many arcs
 * @param centred whether the arcs are taken by their middles
 * @return the arc, 0 to bins - 1
 */
inline int headingBin(float heading, int bins, bool centred)
{
  const float u =
      math::wrapAnglePositive(heading) / (TWO_PI / static_cast<float>(bins)) -
      (centred ? 0.5f : 0.0f);
  return (static_cast<int>(std::floor(u)) + bins) % bins;
}

} // namespace sfs::nav
