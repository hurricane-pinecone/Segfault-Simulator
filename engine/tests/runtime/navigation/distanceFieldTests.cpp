#include "../../testHarness.h"
#include "engine/runtime/navigation/distanceField.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

using namespace sfs::nav;

namespace
{
// A grid of solid cells, row by row, `w` x `h`.
struct Grid
{
  std::vector<uint8_t> solid;
  int w = 0;
  int h = 0;
};

// A grid `w` x `h` with each cell solid by chance `share`.
Grid randomGrid(std::mt19937& random, int w, int h, double share)
{
  std::uniform_real_distribution<double> chance(0.0, 1.0);
  Grid grid{.solid = std::vector<uint8_t>(static_cast<std::size_t>(w) * h),
            .w = w,
            .h = h};

  for (uint8_t& cell : grid.solid)
    cell = chance(random) < share ? 1 : 0;

  return grid;
}

// The squared distance, in cells, from cell `i` to the nearest solid cell
// by looking at every one; -1 when none is solid.
int64_t nearestSquared(const Grid& grid, std::size_t i)
{
  const int x = static_cast<int>(i % grid.w), y = static_cast<int>(i / grid.w);
  int64_t best = -1;

  for (std::size_t j = 0; j < grid.solid.size(); ++j)
  {
    if (!grid.solid[j])
      continue;

    const int64_t dx = static_cast<int>(j % grid.w) - x;
    const int64_t dy = static_cast<int>(j / grid.w) - y;
    const int64_t d = dx * dx + dy * dy;

    if (best < 0 || d < best)
      best = d;
  }

  return best;
}

} // namespace

int main()
{
  TEST("distances should be the exact distance to the nearest solid cell")
  {
    std::mt19937 random(7);
    const float cell = 0.25f;
    bool exact = true;
    std::vector<float> field;

    for (int round = 0; exact && round < 300; ++round)
    {
      const int w = 1 + static_cast<int>(random() % 40);
      const int h = 1 + static_cast<int>(random() % 40);
      const double shares[] = {0.002, 0.02, 0.2, 0.6};
      const Grid grid = randomGrid(random, w, h, shares[round % 4]);
      // One buffer for every round: a field written over a larger one left
      // from the last round must be exact too.
      distanceField(grid.solid, w, h, cell, field);

      for (std::size_t i = 0; exact && i < field.size(); ++i)
      {
        const int64_t d = nearestSquared(grid, i);
        const float want =
            d < 0 ? 1.0e6f : std::sqrt(static_cast<float>(d)) * cell;
        exact = field[i] == want;
      }
    }

    CHECK(exact);
  }

  TEST("each cell's nearest should be a solid cell at its distance")
  {
    std::mt19937 random(11);
    bool right = true;

    for (int round = 0; right && round < 200; ++round)
    {
      const int w = 1 + static_cast<int>(random() % 30);
      const int h = 1 + static_cast<int>(random() % 30);
      const Grid grid = randomGrid(random, w, h, round % 2 ? 0.05 : 0.3);
      std::vector<float> field;
      std::vector<int32_t> nearest;
      distanceField(grid.solid, w, h, 1.0f, field, &nearest);

      for (std::size_t i = 0; right && i < nearest.size(); ++i)
      {
        const int64_t d = nearestSquared(grid, i);

        if (d < 0)
        {
          right = nearest[i] == -1;
          continue;
        }

        const auto j = static_cast<std::size_t>(nearest[i]);
        const int64_t dx = static_cast<int>(j % w) - static_cast<int>(i % w);
        const int64_t dy = static_cast<int>(j / w) - static_cast<int>(i / w);
        right = nearest[i] >= 0 && grid.solid[j] && dx * dx + dy * dy == d;
      }
    }

    CHECK(right);
  }

  TEST("a grid with no solid cell should be far everywhere")
  {
    const std::vector<uint8_t> open(12 * 7, 0);
    std::vector<int32_t> nearest;
    std::vector<float> field;
    distanceField(open, 12, 7, 0.5f, field, &nearest);
    CHECK(std::all_of(
        field.begin(), field.end(), [](float d) { return d == 1.0e6f; }));
    CHECK(std::all_of(
        nearest.begin(), nearest.end(), [](int32_t j) { return j == -1; }));
  }

  TEST("a solid column should give each cell its distance across")
  {
    const int w = 9, h = 5;
    std::vector<uint8_t> solid(static_cast<std::size_t>(w) * h, 0);

    for (int y = 0; y < h; ++y)
      solid[static_cast<std::size_t>(y) * w + 3] = 1;

    std::vector<float> field;
    distanceField(solid, w, h, 2.0f, field);
    CHECK(field[3] == 0.0f);
    CHECK(field[0] == 6.0f);
    CHECK(field[static_cast<std::size_t>(4) * w + 8] == 10.0f);
  }

  return testing::report("distanceFieldTests");
}
