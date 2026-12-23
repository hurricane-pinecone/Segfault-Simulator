#include "../../testHarness.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMaterial.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

using namespace sfs;

namespace
{
const GroundMaterial SOIL;
const std::array<const GroundMaterial*, 1> MATERIALS{&SOIL};

float sinkOf(float pressure, float wetness, float density = 0.35f)
{
  return ground::sink(SOIL,
                      {.density = density, .wetness = wetness},
                      ground::softestSink(SOIL, pressure));
}

GroundGrid wetGround(float wetness = 0.8f)
{
  GroundGrid grid;
  grid.make({0.0f, 0.0f}, 0.32f, {100, 20});

  for (std::size_t i = 0; i < grid.wetnesses().size(); ++i)
    grid.setWetness(i, wetness);

  return grid;
}

GroundPatch tyreAt(float x) { return {{x, 3.0f}, {1.0f, 0.0f}, 0.5f, 0.45f}; }

// Rolls a tyre from x = 2 to x = 25 in steps this long.
void pass(GroundGrid& grid, float step, float pressure = 100.0f)
{
  GroundTrack track;

  for (float x = 2.0f; x <= 25.0f; x += step)
    grid.roll(MATERIALS, track, tyreAt(x), pressure);
}

std::size_t midTrack(const GroundGrid& grid)
{
  return grid.indexOf(*grid.cellAt({12.0f, 3.0f}));
}
} // namespace

int main()
{
  TEST("more pressure, wetter ground and looser ground should sink further")
  {
    CHECK(sinkOf(160.0f, 0.6f) > sinkOf(80.0f, 0.6f));
    CHECK(sinkOf(80.0f, 0.8f) > sinkOf(80.0f, 0.4f));
    CHECK(sinkOf(80.0f, 1.0f) > sinkOf(80.0f, 0.85f));
    CHECK(sinkOf(80.0f, 0.6f, 0.0f) > sinkOf(80.0f, 0.6f));
    CHECK(sinkOf(80.0f, 0.6f, 1.0f) < sinkOf(80.0f, 0.6f));
    CHECK(sinkOf(1.0e6f, 1.0f) <= SOIL.maxSink);
    CHECK(sinkOf(0.0f, 1.0f) == 0.0f);
  }

  TEST("a wheel should rest in the rut it presses, and never find its own")
  {
    GroundGrid grid = wetGround();
    GroundTrack track;
    const float fresh = grid.under(MATERIALS, tyreAt(2.0f), 100.0f).rest;
    CHECK(fresh > 0.0f);

    for (float x = 2.0f; x <= 20.0f; x += 0.1f)
    {
      const GroundContact found = grid.under(MATERIALS, tyreAt(x), 100.0f);
      CHECK(found.rut == 0.0f);
      CHECK(std::abs(found.rest - fresh) < 1.0e-5f);
      grid.roll(MATERIALS, track, tyreAt(x), 100.0f);
    }

    CHECK(std::abs(grid.ruts()[midTrack(grid)] - fresh) < 1.0e-5f);
    CHECK(grid.under(MATERIALS, tyreAt(12.0f), 100.0f).rut > 0.5f * fresh);
  }

  TEST("a pass should leave the same ground however long its steps are")
  {
    GroundGrid slow = wetGround();
    GroundGrid fast = wetGround();
    pass(slow, 0.02f);
    pass(fast, 0.35f);

    for (float x = 4.0f; x < 22.0f; x += 0.32f)
    {
      const std::size_t cell = slow.indexOf(*slow.cellAt({x, 3.0f}));
      CHECK(slow.ruts()[cell] == fast.ruts()[cell]);
      CHECK(slow.densities()[cell] == fast.densities()[cell]);
    }
  }

  TEST("each pass should deepen a wet rut less, and leave a dry one alone")
  {
    GroundGrid wet = wetGround();
    std::vector<float> depths;

    for (int i = 0; i < 4; ++i)
    {
      pass(wet, 0.1f);
      depths.push_back(wet.ruts()[midTrack(wet)]);
    }

    CHECK(depths[1] >= depths[0] && depths[3] >= depths[2]);
    CHECK(depths[1] - depths[0] < depths[0]);
    CHECK(wet.densities()[midTrack(wet)] > 0.35f);

    GroundGrid dry = wetGround(0.3f);
    pass(dry, 0.1f);
    const float first = dry.ruts()[midTrack(dry)];
    pass(dry, 0.1f);
    CHECK(dry.ruts()[midTrack(dry)] == first);
  }

  TEST("a changed cell should change its tile's revision, and only then")
  {
    GroundGrid grid = wetGround();
    const uint32_t before = grid.revision({0, 0});
    const uint32_t beside = grid.revision({1, 0});
    grid.setWetness(grid.indexOf({3, 3}), 0.8f);
    CHECK(grid.revision({0, 0}) == before);
    grid.setWetness(grid.indexOf({3, 3}), 0.9f);
    CHECK(grid.revision({0, 0}) != before);
    CHECK(grid.revision({1, 0}) == beside);
  }

  TEST("a press smaller than a cell should count by the share it covers")
  {
    const auto pressed = [](float side)
    {
      GroundGrid grid;
      grid.make({0.0f, 0.0f}, 1.0f, {4, 4});
      grid.setWetness(0, 0.6f);
      grid.press(MATERIALS,
                 {.centre = {0.5f, 0.5f}, .length = side, .width = side},
                 100.0f);
      return grid.stateAt(0);
    };
    const GroundState whole = pressed(1.0f);
    const GroundState quarter = pressed(0.5f);
    CHECK(whole.rut > 0.0f);
    CHECK(std::abs(quarter.rut - 0.25f * whole.rut) < 1.0e-5f);
    CHECK(quarter.density > GroundState().density &&
          quarter.density < whole.density);
  }

  TEST("ground off the grid should press nothing")
  {
    GroundGrid grid = wetGround();
    GroundPatch away = tyreAt(-40.0f);
    CHECK(grid.under(MATERIALS, away, 100.0f).rest == 0.0f);
    grid.press(MATERIALS, away, 100.0f);
    GroundTrack track;
    CHECK(!grid.roll(MATERIALS, track, away, 100.0f));
    CHECK(GroundGrid().under(MATERIALS, tyreAt(2.0f), 100.0f).rest == 0.0f);
  }

  TEST("a jump should press nothing between")
  {
    GroundGrid grid = wetGround();
    GroundTrack track;
    grid.roll(MATERIALS, track, tyreAt(2.0f), 100.0f);
    grid.roll(MATERIALS, track, tyreAt(25.0f), 100.0f);
    CHECK(grid.ruts()[midTrack(grid)] == 0.0f);
  }

  return testing::report("groundTests");
}
