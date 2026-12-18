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
 * 2012). Its cost is a few passes over the grid. It writes into the
 * caller's buffers and works in a row of scratch, and with `nearest` a cell's
 * worth of rows, kept by the thread: once they've grown, a field allocates
 * nothing, and scratch grown past MAX_KEPT_SCRATCH_BYTES is freed after it.
 * @param solid whether each cell is solid, row by row
 * @param w cells across
 * @param h cells down
 * @param cell metres across a cell
 * @param out given the distances, row by row; 1e6 where no cell is solid
 * @param nearest if given, each cell's nearest solid cell (its index, -1
 *   where there's none): the feature transform
 */
void distanceField(const std::vector<uint8_t>& solid,
                   int w,
                   int h,
                   float cell,
                   std::vector<float>& out,
                   std::vector<int32_t>* nearest = nullptr);

} // namespace sfs::nav
