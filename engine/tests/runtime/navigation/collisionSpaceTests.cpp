#include "../../testHarness.h"
#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>
#include <glm/glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <vector>

using namespace sfs;
using namespace sfs::nav;

namespace
{
CollisionWorld3D::Body
box(uint64_t id, glm::vec3 at, glm::vec3 size, float yaw, uint32_t layer = 0)
{
  CollisionWorld3D::Body b;
  b.id = id;
  b.layer = layer;
  b.position = at;
  b.rotation = yawRotation(yaw);
  b.shapes.push_back({CollisionShape3D::Kind::Box, size, {0.0f, 0.0f, 0.0f}});
  return b;
}

// A tree's trunk: an upright capsule `radius` round, `height` tall, standing on
// the ground at `at`.
CollisionWorld3D::Body
trunk(uint64_t id, glm::vec2 at, float radius, float height)
{
  CollisionWorld3D::Body b;
  b.id = id;
  b.position = {at, 0.0f};
  b.shapes.push_back({CollisionShape3D::Kind::Capsule,
                      {radius, height, 0.0f},
                      {0.0f, 0.0f, 0.5f * height}});
  return b;
}

const SolidOutline* find(const std::vector<SolidOutline>& all, uint64_t id)
{
  for (const SolidOutline& s : all)
    if (s.id == id)
      return &s;

  return nullptr;
}
} // namespace

int main()
{
  TEST("footprints should be each collider's exact outline: a box yawed, a "
       "trunk's circle, heights over the "
       "ground, by layer")
  {
    const std::vector<CollisionWorld3D::Body> bodies{
        box(1, {4.0f, 2.0f, 0.3f}, {2.0f, 1.0f, 0.6f}, 0.5f),
        trunk(2, {-3.0f, 1.0f}, 0.7f, 4.0f),
        box(3, {0.0f, 9.0f, 1.0f}, {1.0f, 1.0f, 2.0f}, 0.0f, 3)};
    const CollisionWorld3D world(bodies);
    // The ground is 0.1 m up everywhere, and heights are over it.
    const LevelGround raised(0.1f);
    const auto all = footprints(world, ~0u, {}, &raised);
    CHECK(all.size() == 3u);
    const SolidOutline* rock = find(all, 1);
    CHECK(rock != nullptr);

    if (rock)
    {
      CHECK(!rock->circle);
      CHECK(testing::approx(rock->centre.x, 4.0f) &&
            testing::approx(rock->centre.y, 2.0f));
      CHECK(testing::approx(rock->half.x, 1.0f, 1e-3f) &&
            testing::approx(rock->half.y, 0.5f, 1e-3f));
      CHECK(testing::approx(std::remainder(rock->yaw - 0.5f, PI), 0.0f, 1e-3f));
      CHECK(testing::approx(rock->bottom, -0.1f, 1e-3f) &&
            testing::approx(rock->top, 0.5f, 1e-3f));
    }

    const SolidOutline* tree = find(all, 2);
    CHECK(tree != nullptr);

    if (tree)
    {
      CHECK(tree->circle);
      CHECK(testing::approx(tree->half.x, 0.7f));
      CHECK(testing::approx(tree->bottom, -0.1f, 1e-3f) &&
            testing::approx(tree->top, 3.9f, 1e-3f));
    }

    // Layer 3 counted only when asked for; ignored ids left out.
    CHECK(footprints(world, ~(1u << 3)).size() == 2u);
    const uint64_t skip[] = {2};
    CHECK(footprints(world, ~0u, skip).size() == 2u);
  }

  TEST("a CollisionSpace's footprints and raster should be its colliders' "
       "outlines, and its fits() the same "
       "edges: a box 2 cm off a trunk fits, 2 cm into it doesn't")
  {
    const std::vector<CollisionWorld3D::Body> bodies{
        trunk(7, {0.0f, 0.0f}, 0.5f, 4.0f)};
    auto world = std::make_shared<const CollisionWorld3D>(bodies);
    CollisionSpace::Options options;
    const CollisionSpace space({world}, options);
    const auto all = space.footprints();
    CHECK(all.size() == 1u && all.front().circle &&
          testing::approx(all.front().half.x, 0.5f));
    // A 1 x 1 m box standing 0..1 m: its side 2 cm off the trunk's, then 2 cm
    // into it.
    const Box3 probe{.back = -0.5f, .front = 0.5f, .half = 0.5f, .top = 1.0f};
    const auto prepared = space.prepare(std::span(&probe, 1), 0.0f, 0.0f, 0.0f);
    CHECK(space.fits(prepared.get(), {{1.02f, 0.0f}, 0.0f}));
    CHECK(!space.fits(prepared.get(), {{0.98f, 0.0f}, 0.0f}));
    // The raster, 10 cm cells round it: the cell at its middle solid, one
    // 0.6 m out clear.
    std::vector<uint8_t> cells;
    space.raster({-1.0f, -1.0f}, 0.1f, 20, 20, 0.0f, cells);
    CHECK(cells[10 * 20 + 10] == 1);
    CHECK(cells[10 * 20 + 16] == 0);
  }

  TEST("a capsule lying over should have a footprint round all of it")
  {
    // A log 4 m long, 0.3 m round, lying along x at (2, 1).
    CollisionWorld3D::Body log;
    log.id = 9;
    log.position = {2.0f, 1.0f, 0.3f};
    log.rotation = glm::angleAxis(0.5f * PI, glm::vec3(0.0f, 1.0f, 0.0f));
    log.shapes.push_back(
        {CollisionShape3D::Kind::Capsule, {0.3f, 4.0f, 0.0f}, {}});
    const CollisionWorld3D world(std::span(&log, 1));
    const auto all = footprints(world);
    CHECK(all.size() == 1u);

    if (!all.empty())
    {
      CHECK(all[0].circle);
      CHECK(testing::approx(all[0].half.x, 2.0f, 1e-3f));
      CHECK(testing::approx(all[0].top - all[0].bottom, 0.6f, 1e-3f));
    }
  }

  TEST("the broad phase should answer every query as the exact check does "
       "(fits and what it touches, random poses, probes, tilts, layers), "
       "settling the clear ones without it")
  {
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const auto in = [&](float a, float b) { return a + (b - a) * u(rng); };
    // A yard's worth, enough for the grid: boxes yawed and some tipped,
    // trunks, spheres, a log lying over, on several layers.
    std::vector<CollisionWorld3D::Body> bodies;

    for (uint64_t id = 1; id <= 160; ++id)
    {
      const glm::vec2 at{in(-120.0f, 120.0f), in(-80.0f, 80.0f)};
      const int kind = static_cast<int>(id % 5);

      if (kind <= 1)
      {
        auto b = box(id,
                     {at, in(0.0f, 2.0f)},
                     {in(0.1f, 6.0f), in(0.1f, 3.0f), in(0.2f, 3.0f)},
                     in(-3.0f, 3.0f),
                     static_cast<uint32_t>(id % 3));

        if (kind == 1)
          b.rotation = b.rotation * glm::angleAxis(in(-0.6f, 0.6f),
                                                   glm::vec3(1.0f, 0.0f, 0.0f));

        bodies.push_back(b);
      }
      else if (kind == 2)
        bodies.push_back(trunk(id, at, in(0.1f, 0.8f), in(2.0f, 8.0f)));
      else
      {
        CollisionWorld3D::Body b;
        b.id = id;
        b.position = {at, in(0.0f, 1.5f)};

        if (kind == 3)
          b.shapes.push_back({CollisionShape3D::Kind::Sphere,
                              {in(0.1f, 1.0f), 0.0f, 0.0f},
                              {}});
        else
        {
          b.rotation = glm::angleAxis(
              in(0.3f, 1.5f),
              glm::normalize(glm::vec3(in(-1.0f, 1.0f), 1.0f, 0.0f)));
          b.shapes.push_back({CollisionShape3D::Kind::Capsule,
                              {in(0.1f, 0.5f), in(1.0f, 5.0f), 0.0f},
                              {}});
        }

        bodies.push_back(b);
      }
    }

    // And a few parked in a second world, checked exactly as a world of a
    // few.
    std::vector<CollisionWorld3D::Body> parked;

    for (uint64_t id = 500; id < 506; ++id)
      parked.push_back(box(id,
                           {in(-40.0f, 40.0f), in(-30.0f, 30.0f), 1.5f},
                           {6.0f, 2.5f, 3.0f},
                           in(-3.0f, 3.0f)));

    auto world = std::make_shared<const CollisionWorld3D>(bodies);
    auto other = std::make_shared<const CollisionWorld3D>(parked);
    CollisionSpace::Options options;
    options.layers = ~(1u << 2);
    options.ignore = {7, 8, 501};
    // Rolling ground: the boxes tilt as they stand.
    // Its steepest is where both rise at once: |(0.08, 0.6 * 0.15)|.
    options.ground = std::make_shared<FunctionGround>(
        [](glm::vec2 p) { return 0.08f * p.x + 0.6f * std::sin(0.15f * p.y); },
        0.1205f);
    const CollisionSpace broad({world, other}, options);
    CollisionSpace::Options plain = options;
    plain.broadPhase = false;
    const CollisionSpace exact({world, other}, plain);
    int same = 0;
    int settled = 0;
    int touched = 0;
    int cases = 0;
    const CheckStats before = checkStats();

    for (int probe = 0; probe < 40; ++probe)
    {
      // The draws share one sequence, so their order fixes the probes.
      const float back = in(-4.0f, -0.5f);
      const float front = in(0.5f, 4.0f);
      const float half = in(0.5f, 1.8f);
      const float shift = in(-0.3f, 0.3f);
      const float bottom = in(0.0f, 0.5f);
      const float top = in(1.0f, 4.0f);
      std::vector<Box3> boxes{{.back = back,
                               .bottom = bottom,
                               .front = front,
                               .half = half,
                               .shift = shift,
                               .top = top}};

      if (probe % 2)
      {
        const float towBack = in(2.0f, 3.0f);
        const float towFront = in(3.0f, 5.0f);
        const float towHalf = in(1.0f, 3.5f);
        const float towBottom = in(0.0f, 1.0f);
        const float towTop = in(1.2f, 2.0f);
        boxes.push_back({.back = towBack,
                         .bottom = towBottom,
                         .front = towFront,
                         .half = towHalf,
                         .top = towTop});
      }

      const float grow = in(0.0f, 0.1f);
      const float extend = in(0.0f, 1.2f);
      const float widen = in(0.0f, 0.3f);
      const auto pb = broad.prepare(boxes, grow, extend, widen);
      const auto pe = exact.prepare(boxes, grow, extend, widen);

      for (int k = 0; k < 250; ++k)
      {
        const Pose2 pose{
            {in(-130.0f, 130.0f), in(-90.0f, 90.0f)}, in(-3.2f, 3.2f)};
        const bool fb = broad.fits(pb.get(), pose);
        const bool fe = exact.fits(pe.get(), pose);
        const auto hb = broad.hit(pb.get(), pose);
        const auto he = exact.hit(pe.get(), pose);
        ++cases;
        same += fb == fe && hb.has_value() == he.has_value() &&
                (!hb || hb->id == he->id);
        touched += !fe;
      }
    }

    const CheckStats& after = checkStats();
    settled = static_cast<int>(after.broad - before.broad);
    CHECK(same == cases);
    // Both kinds of answer met, and most of the clear ones settled.
    CHECK(touched > cases / 50);
    CHECK(settled > (cases - touched));
    std::printf("  broad phase: %d of %d poses the same, %d touching, %d "
                "queries settled without Jolt\n",
                same,
                cases,
                touched,
                settled);
  }

  TEST("clearance should count only the colliders in the asking boxes' "
       "height band: a roof over them and a kerb under them aren't walls, in "
       "a world of a few, on the grid, and in a BoxSpace")
  {
    // A wall 5 m east, 0 to 2 m up; a kerb 2 m west, 0 to 0.1 m up; a roof
    // over the middle, 4 to 4.2 m up; boxes 0.2 to 3 m up. Far off, posts
    // enough for the grid.
    std::vector<CollisionWorld3D::Body> bodies{
        box(1, {5.1f, 0.0f, 1.0f}, {0.2f, 10.0f, 2.0f}, 0.0f),
        box(2, {-2.1f, 0.0f, 0.05f}, {0.2f, 10.0f, 0.1f}, 0.0f),
        box(3, {0.0f, 0.0f, 4.1f}, {6.0f, 6.0f, 0.2f}, 0.0f)};
    const Box3 rig{.back = -1.0f,
                   .bottom = 0.2f,
                   .front = 1.0f,
                   .half = 1.0f,
                   .top = 3.0f};
    const Box3 everyHeight{.bottom = -1.0e9f, .top = 1.0e9f};
    const glm::vec2 at{0.0f, 0.0f};
    const auto read = [&](const Space& space, const Box3& b)
    {
      const auto band = space.prepareClearance(std::span<const Box3>(&b, 1));
      return space.clearance(band.get(), at).solid;
    };
    const auto few = std::make_shared<const CollisionWorld3D>(bodies);

    for (uint64_t id = 10; id < 70; ++id)
      bodies.push_back(box(id,
                           {300.0f + 2.0f * static_cast<float>(id), 0.0f, 1.0f},
                           {0.3f, 0.3f, 2.0f},
                           0.0f));

    const auto many = std::make_shared<const CollisionWorld3D>(bodies);
    const CollisionSpace fewSpace({few}, {});
    const CollisionSpace gridSpace({many}, {});
    const BoxSpace boxSpace(footprints(*few));
    const float inBand[] = {
        read(fewSpace, rig), read(gridSpace, rig), read(boxSpace, rig)};
    const float anyHeight[] = {read(fewSpace, everyHeight),
                               read(gridSpace, everyHeight),
                               read(boxSpace, everyHeight)};
    std::printf("  in the band: %.3f | %.3f | %.3f m; any height: %.3f | %.3f "
                "| %.3f m\n",
                inBand[0],
                inBand[1],
                inBand[2],
                anyHeight[0],
                anyHeight[1],
                anyHeight[2]);

    // Measured to the footprint its cell finds nearest: exact here.
    for (int k = 0; k < 3; ++k)
    {
      CHECK(std::abs(inBand[k] - 5.0f) < 0.01f);
      CHECK(anyHeight[k] < 0.01f);
    }
  }

  TEST("the room's clearance should be the exact distance to the nearest "
       "collider almost everywhere, and never far off it")
  {
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const auto in = [&](float a, float b) { return a + (b - a) * u(rng); };
    std::vector<CollisionWorld3D::Body> bodies;

    for (uint64_t id = 1; id <= 80; ++id)
      bodies.push_back(box(id,
                           {in(-40.0f, 40.0f), in(-40.0f, 40.0f), 1.0f},
                           {in(0.2f, 4.0f), in(0.2f, 4.0f), 2.0f},
                           in(-3.0f, 3.0f)));

    const auto world = std::make_shared<const CollisionWorld3D>(bodies);
    const CollisionSpace grid({world}, {});
    const std::vector<SolidOutline> foot = footprints(*world);
    const Box3 rig{.back = -1.0f, .front = 1.0f, .half = 1.0f, .top = 2.0f};
    const auto band = grid.prepareClearance(std::span<const Box3>(&rig, 1));
    float worst = 0.0f;
    float sum = 0.0f;
    int reads = 0;
    int exact = 0;

    while (reads < 4000)
    {
      const glm::vec2 p{in(-45.0f, 45.0f), in(-45.0f, 45.0f)};
      float truth = std::numeric_limits<float>::infinity();

      for (const SolidOutline& f : foot)
        truth =
            std::min(truth, distanceTo(f, sfs::math::directionOf(f.yaw), p));

      if (truth <= 0.0f || truth > 10.0f)
        continue;

      const float off = std::abs(grid.clearance(band.get(), p).solid - truth);
      worst = std::max(worst, off);
      sum += off;
      exact += off < 1e-4f;
      ++reads;
    }

    std::printf("  off the exact distance: %.4f m on average, %.3f m at "
                "worst, exact at %d of %d\n",
                sum / static_cast<float>(reads),
                worst,
                exact,
                reads);
    CHECK(sum / static_cast<float>(reads) < 0.01f);
    CHECK(exact > reads * 9 / 10);
    CHECK(worst < 0.3f);
  }

  TEST("the room's Voronoi edge should run down the middle of an opening in a "
       "closed fence of touching boards, and nowhere along the fence")
  {
    // A pen 30 x 20 m of boards 1 m long, touching, with an opening 4 m wide
    // in the middle of its south side, from x = -2 to 2.
    std::vector<SolidOutline> boards;
    uint64_t id = 1;
    const auto board = [&](glm::vec2 at, float yaw)
    {
      boards.push_back({.centre = at,
                        .half = {0.5f, 0.05f},
                        .id = id++,
                        .top = 1.2f,
                        .yaw = yaw});
    };

    for (float x = -14.5f; x <= 14.5f; x += 1.0f)
    {
      board({x, 10.0f}, 0.0f);

      if (std::abs(x) > 2.0f)
        board({x, -10.0f}, 0.0f);
    }

    for (float y = -9.5f; y <= 9.5f; y += 1.0f)
    {
      board({-15.0f, y}, 0.5f * PI);
      board({15.0f, y}, 0.5f * PI);
    }

    const BoxSpace pen(boards);
    const Box3 rig{.back = -1.0f, .front = 1.0f, .half = 1.0f, .top = 2.0f};
    const auto band = pen.prepareClearance(std::span<const Box3>(&rig, 1));
    const auto read = [&](glm::vec2 p) { return pen.clearance(band.get(), p); };
    const Clearance middle = read({0.0f, -10.0f});
    const Clearance off = read({0.5f, -10.0f});
    const Clearance outside = read({8.0f, -11.5f});
    const Clearance alongNorth = read({6.3f, 11.0f});
    std::printf("  the opening's middle: %.2f m off solid, %.3f m off the "
                "edge; 0.5 m off it: %.3f m; 1.5 m outside the fence: %.2f "
                "m; 1 m outside the far side: %.2f m\n",
                middle.solid,
                middle.voronoi,
                off.voronoi,
                outside.voronoi,
                alongNorth.voronoi);
    CHECK(std::abs(middle.solid - 2.0f) < 0.01f);
    CHECK(middle.voronoi < 0.02f);
    CHECK(std::abs(off.voronoi - 0.5f) < 0.05f);
    CHECK(outside.voronoi > 3.0f);
    CHECK(alongNorth.voronoi > 3.0f);
  }

  TEST("overlaps() should list each shape of a body on its own, with how "
       "deep, in a CollisionSpace and a BoxSpace alike")
  {
    // A fence of one body: a rail along x, its face at y = 1, and a rail
    // across it at x = 5, joined at the corner.
    CollisionWorld3D::Body fence;
    fence.id = 4;
    fence.shapes.push_back(
        {CollisionShape3D::Kind::Box, {10.0f, 0.2f, 1.2f}, {0.0f, 1.1f, 0.6f}});
    fence.shapes.push_back(
        {CollisionShape3D::Kind::Box, {0.2f, 4.0f, 1.2f}, {5.1f, -0.8f, 0.6f}});
    const std::vector<CollisionWorld3D::Body> bodies{fence};
    const CollisionSpace jolt(
        {std::make_shared<const CollisionWorld3D>(bodies)}, {});
    const BoxSpace boxes(
        {{.centre = {0.0f, 1.1f}, .half = {5.0f, 0.1f}, .id = 4, .top = 1.2f},
         {.centre = {5.1f, -0.8f},
          .half = {0.1f, 2.0f},
          .id = 4,
          .top = 1.2f}});
    // A 2 x 2 m box 3 cm into the first rail; then 3 cm into the second too,
    // 5 cm deep there.
    const Box3 probe{.back = -1.0f, .front = 1.0f, .half = 1.0f, .top = 1.0f};
    const uint64_t none[] = {9};
    const uint64_t it[] = {4};

    for (const Space* space :
         {static_cast<const Space*>(&jolt), static_cast<const Space*>(&boxes)})
    {
      const auto prepared =
          space->prepare(std::span(&probe, 1), 0.0f, 0.0f, 0.0f);
      std::vector<Space::Overlap> found;
      space->overlaps(prepared.get(), {{0.0f, 0.03f}, 0.0f}, none, found);
      CHECK(found.size() == 1u);

      if (found.size() == 1u)
      {
        CHECK(found[0].id == 4u && found[0].part == 0u);
        CHECK(testing::approx(found[0].depth, 0.03f, 2e-3f));
      }

      found.clear();
      space->overlaps(prepared.get(), {{4.05f, 0.03f}, 0.0f}, none, found);
      CHECK(found.size() == 2u);
      const auto second =
          std::find_if(found.begin(),
                       found.end(),
                       [](const Space::Overlap& o) { return o.part == 1u; });
      CHECK(second != found.end());

      if (second != found.end())
        CHECK(testing::approx(second->depth, 0.05f, 2e-3f));

      // Its body left out, nothing.
      found.clear();
      space->overlaps(prepared.get(), {{4.05f, 0.03f}, 0.0f}, it, found);
      CHECK(found.empty());
    }
  }

  TEST("overlaps() should measure a graze over a shape's top on the ground, "
       "the same in a CollisionSpace and a BoxSpace")
  {
    // A rail along x whose underside is 1 cm below the top of a box standing
    // over it: they meet by 1 cm in height, and on the ground the box would
    // have to move half a metre across to part from it.
    CollisionWorld3D::Body rail;
    rail.id = 2;
    rail.shapes.push_back({CollisionShape3D::Kind::Box,
                           {10.0f, 0.2f, 0.2f},
                           {0.0f, 0.6f, 1.09f}});
    const std::vector<CollisionWorld3D::Body> bodies{rail};
    const CollisionSpace jolt(
        {std::make_shared<const CollisionWorld3D>(bodies)}, {});
    const BoxSpace boxes({{.bottom = 0.99f,
                           .centre = {0.0f, 0.6f},
                           .half = {5.0f, 0.1f},
                           .id = 2,
                           .top = 1.19f}});
    const Box3 probe{.back = -1.0f, .front = 1.0f, .half = 1.0f, .top = 1.0f};
    std::vector<float> depths;

    for (const Space* space :
         {static_cast<const Space*>(&jolt), static_cast<const Space*>(&boxes)})
    {
      const auto prepared =
          space->prepare(std::span(&probe, 1), 0.0f, 0.0f, 0.0f);

      // Sliding along the rail, the depth stays what it is; it's the depth
      // across the rail on the ground, not the centimetre of height.
      for (const float x : {0.0f, 1.0f, 2.0f})
      {
        std::vector<Space::Overlap> found;
        space->overlaps(prepared.get(), {{x, 0.0f}, 0.0f}, {}, found);
        CHECK(found.size() == 1u);

        if (found.size() == 1u)
        {
          CHECK(testing::approx(found[0].depth, 0.5f, 1e-4f));
          depths.push_back(found[0].depth);
        }
      }
    }

    CHECK(depths.size() == 6u);

    for (std::size_t i = 3; i < depths.size(); ++i)
      CHECK(testing::approx(depths[i], depths[i - 3], 1e-5f));
  }

  TEST("a room field should be made again for a new ground, and shared for "
       "the same one")
  {
    // A rail whose underside is 0.5 m up: over level ground, boxes up to
    // 0.4 m pass under it and have no solid in their band. With the ground
    // 0.6 m higher where it stands, it reaches down into their band.
    CollisionWorld3D::Body rail;
    rail.id = 3;
    rail.shapes.push_back(
        {CollisionShape3D::Kind::Box, {10.0f, 0.2f, 0.2f}, {0.0f, 2.0f, 0.6f}});
    const auto world = std::make_shared<const CollisionWorld3D>(
        std::vector<CollisionWorld3D::Body>{rail});
    const auto spaceOn = [&](float lift, uint64_t key)
    {
      CollisionSpace::Options options;
      options.ground = std::make_shared<FunctionGround>(
          [lift](glm::vec2 p) { return p.y > 1.0f ? lift : 0.0f; });
      options.groundKey = key;
      return CollisionSpace({world}, options);
    };
    const CollisionSpace level({world}, {});
    const CollisionSpace raised = spaceOn(0.6f, 1);
    const CollisionSpace raisedAgain = spaceOn(0.6f, 1);
    const Box3 low{.back = -1.0f, .front = 1.0f, .half = 1.0f, .top = 0.4f};
    const auto read = [&](const CollisionSpace& space)
    {
      const auto band = space.prepareClearance(std::span(&low, 1));
      return space.clearance(band.get(), {0.0f, 0.0f}).solid;
    };
    const float under = read(level);
    const float meets = read(raised);
    CHECK(under > 5.0f);
    CHECK(testing::approx(meets, 1.9f, 0.3f));
    CHECK(testing::approx(read(raisedAgain), meets, 1e-6f));
  }

  TEST("a frozen world should list each body shape a probe overlaps once, by "
       "its index in the body's shapes")
  {
    // A body of four shapes in a row along x, built in an order the compound
    // keeps its own way, and a probe of two boxes that both reach the third.
    CollisionWorld3D::Body row;
    row.id = 7;

    for (const float x : {9.0f, 0.0f, 6.0f, 3.0f})
      row.shapes.push_back(
          {CollisionShape3D::Kind::Box, {1.0f, 1.0f, 1.0f}, {x, 0.0f, 0.5f}});

    const CollisionWorld3D world(std::span(&row, 1));
    const std::vector<CollisionShape3D> twin{
        {CollisionShape3D::Kind::Box, {0.6f, 0.4f, 1.0f}, {-0.1f, 0.3f, 0.5f}},
        {CollisionShape3D::Kind::Box, {0.6f, 0.4f, 1.0f}, {0.1f, -0.3f, 0.5f}}};
    const CollisionWorld3D::Probe probe(twin);
    const glm::quat upright{1.0f, 0.0f, 0.0f, 0.0f};
    std::vector<CollisionWorld3D::Hit> all;
    world.overlapAll(probe, {6.6f, 0.0f, 0.0f}, upright, ~0u, {}, all);
    CHECK(all.size() == 1u);

    if (all.size() == 1u)
      CHECK(all[0].id == 7u && all[0].part == 2u);

    const std::optional<CollisionWorld3D::Hit> one =
        world.overlap(probe, {2.7f, 0.0f, 0.0f}, upright);
    CHECK(one.has_value());

    if (one)
      CHECK(one->part == 3u);

    world.overlapAll(probe, {20.0f, 0.0f, 0.0f}, upright, ~0u, {}, all);
    CHECK(all.empty());
  }

  TEST("the ground's relief should bound the tilt a stance takes on it")
  {
    const LevelGround level(2.0f);
    const GroundRelief flat = level.reliefIn({{-5.0f, -5.0f}, {5.0f, 5.0f}});
    CHECK(flat.high == 2.0f && flat.low == 2.0f && flat.slope == 0.0f);
    const BoxBounds span{.back = -3.0f, .front = 1.0f, .half = 1.0f};
    const Tilt none = tiltIn(flat, span);
    CHECK(none.pitch == 0.0f && none.roll == 0.0f);
    CHECK(stanceReach(span) == 3.0f);

    // A plane rising 0.25 m a metre along (1, 1) / sqrt(2), and a range
    // that binds first.
    const FunctionGround plane(
        [](glm::vec2 p) { return 0.25f * (p.x + p.y) / std::sqrt(2.0f); },
        0.25f);
    const Tilt steep = tiltIn(plane.reliefIn({}), span);
    CHECK(testing::approx(steep.pitch, std::atan(0.25f), 1e-5f));
    CHECK(testing::approx(steep.roll, std::atan(0.25f), 1e-5f));
    const Tilt ranged =
        tiltIn({.high = 0.2f, .low = 0.0f, .slope = 1.0f}, span);
    CHECK(testing::approx(ranged.pitch, std::atan2(0.2f, 4.0f), 1e-5f));
    CHECK(testing::approx(ranged.roll, std::atan2(0.2f, 2.0f), 1e-5f));

    // Every stance on the plane is tilted no further than the bound.
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> unit01(0.0f, 1.0f);
    bool within = true;

    for (int i = 0; i < 200; ++i)
    {
      const Pose2 pose{
          {20.0f * unit01(rng) - 10.0f, 20.0f * unit01(rng) - 10.0f},
          6.2832f * unit01(rng)};
      const Stance at = stanceOf(pose, span, &plane);
      // The tilt alone: the yaw taken back off.
      const glm::quat tilt =
          glm::inverse(yawRotation(pose.heading)) * at.rotation;
      const glm::vec3 up = tilt * glm::vec3(0.0f, 0.0f, 1.0f);
      const float pitch = std::abs(std::asin(std::clamp(up.x, -1.0f, 1.0f)));
      within = within && pitch <= steep.pitch + 1e-4f;
    }

    CHECK(within);
  }

  TEST("the broad phase should never clear a tall box the ground leans into "
       "a wall, which stands clear of it upright, and should clear one its "
       "stance keeps upright")
  {
    // A wall 0.25 m beside a box 4 m tall. On ground falling to the box's
    // right, its left side is the higher, so its top leans away; on ground
    // falling to its left, its top leans into the wall.
    const auto world = std::make_shared<const CollisionWorld3D>(
        std::vector<CollisionWorld3D::Body>{
            box(1, {0.0f, 1.35f, 2.5f}, {10.0f, 0.2f, 5.0f}, 0.0f)});
    const Box3 tall{.back = -2.0f, .front = 2.0f, .half = 1.0f, .top = 4.0f};
    const auto spaceOn = [&](float fall, bool broad)
    {
      CollisionSpace::Options options;
      options.broadPhase = broad;
      options.ground = std::make_shared<FunctionGround>(
          [fall](glm::vec2 p) { return -fall * p.y; }, std::abs(fall));
      return std::make_shared<CollisionSpace>(
          std::vector<std::shared_ptr<const CollisionWorld3D>>{world}, options);
    };
    const Pose2 at{{0.0f, 0.0f}, 0.0f};
    bool same = true;

    for (const float fall : {0.0f, 0.3f, -0.3f})
    {
      const auto broad = spaceOn(fall, true);
      const auto exact = spaceOn(fall, false);
      const auto pb = broad->prepare(std::span(&tall, 1), 0.0f, 0.0f, 0.0f);
      const auto pe = exact->prepare(std::span(&tall, 1), 0.0f, 0.0f, 0.0f);
      same = same && broad->fits(pb.get(), at) == exact->fits(pe.get(), at);

      if (fall > 0.0f)
        CHECK(!broad->fits(pb.get(), at));

      if (fall <= 0.0f)
        CHECK(broad->fits(pb.get(), at));
    }

    CHECK(same);

    // On level ground the broad phase settles it with no exact query.
    const auto level = spaceOn(0.0f, true);
    const auto p = level->prepare(std::span(&tall, 1), 0.0f, 0.0f, 0.0f);
    const CheckStats before = checkStats();
    CHECK(level->fits(p.get(), {{0.0f, -1.0f}, 0.0f}));
    CHECK(checkStats().since(before).broad == 1);

    // A metre further from the wall, a rise just past its front end
    // steepens the ground near it, so the most the ground could lean it
    // reaches the wall; it stands all but level, and the broad phase settles
    // it by the lean its stance has.
    CollisionSpace::Options rising;
    rising.ground = std::make_shared<FunctionGround>(
        [](glm::vec2 q) { return std::max(0.0f, q.x - 2.05f); }, 1.0f);
    const CollisionSpace nearRise({world}, rising);
    const auto pr = nearRise.prepare(std::span(&tall, 1), 0.0f, 0.0f, 0.0f);
    rising.broadPhase = false;
    const CollisionSpace nearRiseExact({world}, rising);
    const auto pre =
        nearRiseExact.prepare(std::span(&tall, 1), 0.0f, 0.0f, 0.0f);
    const CheckStats beforeRise = checkStats();
    const Pose2 away{{0.0f, -1.0f}, 0.0f};
    CHECK(nearRise.fits(pr.get(), away));
    CHECK(checkStats().since(beforeRise).broad == 1);
    CHECK(nearRiseExact.fits(pre.get(), away));
  }

  return testing::report("collisionSpaceTests");
}
