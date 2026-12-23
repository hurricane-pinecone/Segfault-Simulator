#include "../../testHarness.h"
#include "engine/core/ground/groundMark.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/groundSurface.h"
#include "engine/core/rendering/markPresser.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/core/rendering/underside.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

using namespace sfs;

namespace
{

// A flat ground 200 m square at the origin.
std::shared_ptr<const GroundSurface> flatGround()
{
  const MeshData plane = meshes::plane({200.0f, 200.0f});
  std::vector<glm::vec3> positions;
  std::vector<glm::vec2> uvs;

  for (const auto& vertex : plane.vertices)
  {
    positions.push_back(vertex.position);
    uvs.push_back(vertex.uv);
  }

  return std::make_shared<const GroundSurface>(
      positions, plane.indices, uvs, glm::mat4(1.0f));
}

// Marks, and how to give them work round the origin.
struct Marked
{
  GroundMarks marks;
  std::shared_ptr<const GroundSurface> surface = flatGround();

  GroundMarks::Shown work(std::vector<MarkStep> steps,
                          glm::vec2 centre = {},
                          std::size_t mostImprints = 8)
  {
    return marks.work({.mostImprints = mostImprints,
                       .steps = std::move(steps),
                       .surface = surface,
                       .windows = GroundMarks::windowsRound(centre)});
  }
};

GroundImprint footprint(glm::vec2 centre, float depth = 0.05f)
{
  return {
      .centre = centre, .depth = depth, .ridge = 0.0f, .size = {0.4f, 0.4f}};
}

// How many of what was sent is of a window.
int blocksOf(const GroundMarks::Shown& shown, int level)
{
  int count = 0;

  for (const GroundMarks::Block& block : shown.blocks)
    count += block.level == level ? 1 : 0;

  return count;
}

bool near(float a, float b, float tolerance = 1e-4f)
{
  return std::abs(a - b) <= tolerance;
}

} // namespace

int main()
{
  TEST("the windows should be round the point, each coarser and wider")
  {
    const glm::vec2 centre(12.0f, -7.0f);
    const GroundMarks::Windows windows = GroundMarks::windowsRound(centre);

    for (int level = 0; level < GroundMarks::LEVELS; ++level)
    {
      const float texel = GroundMarks::texelOf(level);
      const glm::vec2 middle =
          (glm::vec2(windows[level]) + 0.5f * GroundMarks::WINDOW) * texel;
      const float block = texel * GroundMarks::BLOCK;
      CHECK(std::abs(middle.x - centre.x) <= 0.5f * block + 1e-3f);
      CHECK(std::abs(middle.y - centre.y) <= 0.5f * block + 1e-3f);
      CHECK(windows[level] % GroundMarks::BLOCK == glm::ivec2(0));
    }

    for (int level = 1; level < GroundMarks::LEVELS; ++level)
      CHECK(GroundMarks::texelOf(level) > GroundMarks::texelOf(level - 1));
  }

  TEST("an imprint should mark the ground, and be sent once in every window")
  {
    Marked w;
    const GroundMarks::Shown none = w.work({});
    CHECK(none.bare);
    CHECK(!none.marked);
    CHECK(none.blocks.empty());

    const GroundMarks::Shown shown = w.work({footprint({1.0f, 1.0f})});
    CHECK(shown.changed);
    CHECK(shown.marked);
    CHECK(shown.near);
    CHECK(shown.deepest < -0.04f);
    CHECK(w.marks.map().sample({1.0f, 1.0f}) < -0.04f);

    for (int level = 0; level < GroundMarks::LEVELS; ++level)
      CHECK(blocksOf(shown, level) >= 1);

    CHECK(shown.halves.size() == shown.blocks.size() *
                                     std::size_t(GroundMarks::BLOCK) *
                                     GroundMarks::BLOCK);
    CHECK(w.work({}).blocks.empty());
  }

  TEST("a mark past the finest window should show in the wider ones only")
  {
    Marked w;
    const GroundMarks::Shown shown = w.work({footprint({40.0f, 0.0f})});
    CHECK(shown.marked);
    CHECK(!shown.near);
    CHECK(blocksOf(shown, 0) == 0);
    CHECK(blocksOf(shown, 1) == 0);
    CHECK(blocksOf(shown, 2) >= 1);
    CHECK(blocksOf(shown, 3) >= 1);

    // Gone to: sent then.
    const GroundMarks::Shown there = w.work({}, {40.0f, 0.0f});
    CHECK(there.near);
    CHECK(blocksOf(there, 0) >= 1);
  }

  TEST("a coarser window should hold the average of the finer one's texels")
  {
    Marked w;
    const GroundMarks::Shown shown = w.work({footprint({0.5f, 0.5f})});
    const glm::ivec2 texel(8, 8);
    constexpr int STEP = GroundMarks::SCALES[1];
    float sum = 0.0f;

    for (int y = 0; y < STEP; ++y)
      for (int x = 0; x < STEP; ++x)
        sum += w.marks.map().at(texel * STEP + glm::ivec2(x, y));

    const uint16_t average = toHalf(sum / (STEP * STEP));
    bool found = false;

    for (std::size_t i = 0; i < shown.blocks.size(); ++i)
      if (shown.blocks[i].level == 1 && shown.blocks[i].from == glm::ivec2(0))
      {
        found = true;
        const std::size_t at =
            i * std::size_t(GroundMarks::BLOCK) * GroundMarks::BLOCK +
            std::size_t(texel.y) * GroundMarks::BLOCK + texel.x;
        CHECK(std::abs(int(shown.halves[at]) - int(average)) <= 1);
      }

    CHECK(sum < 0.0f);
    CHECK(found);
  }

  TEST("a pressed mesh should mark the ground along the way it went")
  {
    Marked w;
    const MeshData box = meshes::box({0.3f, 0.3f, 0.3f});
    std::vector<glm::vec3> positions;

    for (const auto& vertex : box.vertices)
      positions.push_back(vertex.position);

    MarkPress press;
    press.below = 0.12f;
    press.farthest = 2.0f;
    press.mesh = std::make_shared<const UndersideMesh>(positions, box.indices);
    press.model =
        glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, -0.05f));
    press.motion = {1.0f, 0.0f};
    press.stride = 0.06f;
    w.work({press});
    CHECK(w.marks.map().sample({1.0f, 0.0f}) < -0.03f);
    CHECK(w.marks.map().sample({0.5f, 0.0f}) < -0.03f);
    CHECK(w.marks.map().sample({-0.5f, 0.0f}) == 0.0f);
  }

  TEST("levelling should bring the ground up by its depth, inside its area")
  {
    Marked w;
    w.work({footprint({0.0f, 0.0f}), footprint({5.0f, 0.0f})});
    const float before = w.marks.map().sample({0.0f, 0.0f});
    w.work({GroundLevelling{
        .area = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}},
        .depth = 0.02f}});
    CHECK(near(w.marks.map().sample({0.0f, 0.0f}), before + 0.02f, 1e-3f));
    CHECK(w.marks.map().sample({5.0f, 0.0f}) < -0.04f);
  }

  TEST("the oldest imprint should be smoothed out past the most kept")
  {
    Marked w;
    w.work({footprint({0.0f, 0.0f}),
            footprint({3.0f, 0.0f}),
            footprint({6.0f, 0.0f})},
           {},
           2);
    CHECK(near(w.marks.map().sample({0.0f, 0.0f}), 0.0f, 1e-3f));
    CHECK(w.marks.map().sample({3.0f, 0.0f}) < -0.04f);
    CHECK(w.marks.map().sample({6.0f, 0.0f}) < -0.04f);
  }

  TEST("weather should ease the marks where there's any, a few tiles a job")
  {
    Marked w;
    std::vector<MarkStep> prints;

    // More tiles than one job weathers.
    for (int row = 0; row < 3; ++row)
      for (int i = 0; i < 60; ++i)
        prints.emplace_back(
            footprint({-60.0f + 2.0f * float(i), 10.0f + 6.0f * float(row)}));

    w.work(std::move(prints), {}, 200);
    const float before = w.marks.map().sample({58.0f, 10.0f});

    // None in the lower x half.
    GroundMarks::Shown shown =
        w.work({GroundWeathering{.amount = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
                                 .origin = {-100.0f, -100.0f},
                                 .size = {3, 2},
                                 .spacing = 100.0f}});
    int jobs = 1;

    while (shown.more && jobs < 100)
    {
      shown = w.work({});
      ++jobs;
    }

    CHECK(jobs > 1);
    CHECK(!shown.more);
    CHECK(w.marks.map().sample({58.0f, 10.0f}) > before);
    CHECK(near(w.marks.map().sample({-60.0f, 10.0f}), before, 5e-3f));
  }

  return testing::report("groundMarksTests");
}
