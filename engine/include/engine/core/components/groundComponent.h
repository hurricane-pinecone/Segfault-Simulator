#pragma once

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundMark.h"
#include "engine/core/ground/groundMaterial.h"

#include <cstdint>
#include <vector>

namespace sfs
{

/**
 * Makes a terrain's surface ground that gives: wheels and feet sink into it,
 * rut it and pack it, by what it's made of and how wet and dense it is. Its
 * state is a grid of cells that a game reads and writes in place through the
 * `ground()` facility: wetness from its weather, material and density where
 * the ground is worked. A terrain without one is hard.
 */
struct [[sfs::component]] GroundComponent
{
  /**
   * A cell's side (metres). Smaller cells follow narrow ruts more closely and
   * cost more memory.
   */
  [[sfs::range(0.05, 4)]] float cellSize = 0.32f;
  /**
   * Its cells' state: made to cover the terrain's mesh once that has loaded,
   * unless a game has made it already.
   */
  [[sfs::hide]] GroundGrid grid;
  /**
   * What's been asked of its marks since they were last drawn (the `ground()`
   * facility's); always empty where nothing's shown.
   */
  [[sfs::hide]] std::vector<GroundMark> marks;
  /** What it's made of: a cell names one by its place here. */
  AssetRefList<GroundMaterial> materials;
  /**
   * The most imprints (footprints) kept in it: past that the oldest are
   * smoothed back out.
   */
  uint32_t mostImprints = 512;
};

} // namespace sfs
