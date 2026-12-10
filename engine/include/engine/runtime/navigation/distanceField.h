#pragma once

#include <cstdint>
#include <vector>

namespace sfs::nav
{

/**
 * Metres from each cell's middle to the nearest solid cell's middle: an exact
 * Euclidean distance transform of a grid. THE one: the coarse graph's
 * clearance (CoarseGraph) and the clearance fields (ClearanceField) are built
 * by it.
 *
 * Down the columns it sweeps each way, row by row, so the grid is read in
 * memory order; along the rows it takes the lower envelope of parabolas
 * (Felzenszwalb and Huttenlocher, "Distance Transforms of Sampled Functions",
 * 2012). It allocates the result, a row of scratch, and with `nearest` a
 * cell's worth of rows; its cost is a few passes over the grid.
 * @param solid whether each cell is solid, row by row
 * @param w cells across
 * @param h cells down
 * @param cell metres across a cell
 * @param nearest if given, each cell's nearest solid cell (its index, -1
 *   where there's none): the feature transform
 * @return the distances, row by row; 1e6 where no cell is solid
 */
std::vector<float> distanceField(const std::vector<uint8_t>& solid,
                                 int w,
                                 int h,
                                 float cell,
                                 std::vector<int32_t>* nearest = nullptr);

} // namespace sfs::nav
