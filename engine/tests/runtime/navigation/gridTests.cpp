#include "../../testHarness.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <vector>

using namespace sfs;
using namespace sfs::nav;

int main()
{
  const Grid2 grid{.cell = 0.5f, .h = 4, .origin = {-1.0f, 2.0f}, .w = 6};

  TEST("Grid2 should place points in cells and cells' middles on the ground")
  {
    CHECK(grid.cells() == 24);
    CHECK(grid.cellOf({-1.0f, 2.0f}) == glm::ivec2(0, 0));
    CHECK(grid.cellOf({0.3f, 3.9f}) == glm::ivec2(2, 3));
    CHECK(grid.cellOf({-1.1f, 2.0f}) == glm::ivec2(-1, 0));
    CHECK(testing::approx(grid.centreOf(2, 3).x, 0.25f));
    CHECK(testing::approx(grid.centreOf(2, 3).y, 3.75f));
    CHECK(grid.index(2, 3) == 20);
    CHECK(grid.indexOf({0.3f, 3.9f}) == 20);
    CHECK(grid.indexOf({-1.1f, 2.0f}) == -1);
    CHECK(grid.indexOf({2.0f, 2.0f}) == -1);
    CHECK(grid.contains({5, 3}));
    CHECK(!grid.contains({6, 3}));
  }

  TEST("Grid2's rangeOf should cut a box to the grid")
  {
    const CellRange in = grid.rangeOf({-0.4f, 2.6f}, {0.4f, 3.1f});
    CHECK(in.lo == glm::ivec2(1, 1));
    CHECK(in.hi == glm::ivec2(2, 2));

    const CellRange cut = grid.rangeOf({-5.0f, 0.0f}, {9.0f, 9.0f});
    CHECK(cut.lo == glm::ivec2(0, 0));
    CHECK(cut.hi == glm::ivec2(5, 3));

    const CellRange off = grid.rangeOf({4.0f, 2.0f}, {5.0f, 3.0f});
    CHECK(off.hi.x < off.lo.x);
  }

  TEST("headingBin should split the circle from +x, or by the arcs' middles")
  {
    CHECK(headingBin(0.0f, 8, false) == 0);
    CHECK(headingBin(-0.01f, 8, false) == 7);
    CHECK(headingBin(0.0f, 8, true) == 7);
    CHECK(headingBin(0.4f, 8, true) == 0);
    CHECK(headingBin(1.2f, 8, true) == 1);
    CHECK(headingBin(1.2f, 8, false) == 1);
    CHECK(headingBin(0.7f, 8, false) == 0);
    CHECK(headingBin(PI + 0.01f, 16, false) == 8);
  }

  TEST("chamfer should spread distances 8 ways from what it measures from")
  {
    const int w = 5, h = 5;
    std::vector<float> d(w * h, 1.0e9f);
    d[2 * w + 2] = 0.0f;
    chamfer(d, w, h, 1.0f, SQRT2);
    CHECK(testing::approx(d[2 * w + 4], 2.0f));
    CHECK(testing::approx(d[0], 2.0f * SQRT2));
    CHECK(testing::approx(d[0 * w + 3], 1.0f + SQRT2));
  }

  return testing::report("gridTests");
}
