#include "../../testHarness.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <span>
#include <vector>

// The costmap (costmap.h): its stored distances a lower bound on the true
// ones once the slack is taken off, an update the same as a build from
// scratch tile for tile, the overhead layer passed under or met by height,
// tiles an update doesn't reach shared, changedSince() and shapesIn(), the
// overlay's exact distances with and without buckets, and the same snapshot
// from the same shapes in any order.

using namespace sfs::nav;

namespace
{

/**
 * An upright box shape standing on level ground.
 * @param entity its entity
 * @param part its part
 * @param at its middle on the ground
 * @param half its half sizes
 * @param yaw radians about +Z
 * @param bottom metres above the ground to its underside
 * @return the shape
 */
Shape box(uint64_t entity,
          uint32_t part,
          glm::vec2 at,
          glm::vec3 half,
          float yaw = 0.0f,
          float bottom = 0.0f)
{
  Shape s;
  s.kind = ShapeKind::Box;
  s.entity = entity;
  s.part = part;
  s.half = half;
  s.rotation = glm::angleAxis(yaw, glm::vec3(0.0f, 0.0f, 1.0f));
  s.centre = glm::vec3(at, bottom + half.z);
  s.bottom = bottom;
  s.top = bottom + 2.0f * half.z;
  return s;
}

/**
 * A sphere shape resting on level ground.
 * @param entity its entity
 * @param at its middle on the ground
 * @param radius its radius
 * @return the shape
 */
Shape ball(uint64_t entity, glm::vec2 at, float radius)
{
  Shape s;
  s.kind = ShapeKind::Sphere;
  s.entity = entity;
  s.part = 1;
  s.half = glm::vec3(radius, 0.0f, 0.0f);
  s.centre = glm::vec3(at, radius);
  s.bottom = 0.0f;
  s.top = 2.0f * radius;
  return s;
}

/**
 * About 3000 shapes laid out as a large site is, the scale the costmap's
 * load-time bar is set for: 500 by 300 m of fenced plots, 100 m square, their
 * fences posts every 3 m; a yard of 120 buildings; and four woods of 400
 * trees each. Most of the site is open ground, far from every shape.
 * @param seed the random draw's seed
 * @return the shapes, one entity each
 */
std::vector<Shape> siteShapes(uint32_t seed)
{
  std::mt19937 random(seed);
  std::uniform_real_distribution<float> unit(0.0f, 1.0f);
  std::vector<Shape> out;
  uint64_t entity = 1;

  for (float y = 0.0f; y <= 300.0f; y += 100.0f)
    for (float x = 0.0f; x < 500.0f; x += 3.0f)
      out.push_back(box(entity++, 0, {x, y}, {0.08f, 0.08f, 0.6f}));

  for (float x = 0.0f; x <= 500.0f; x += 100.0f)
    for (float y = 0.0f; y < 300.0f; y += 3.0f)
      out.push_back(box(entity++, 0, {x, y}, {0.08f, 0.08f, 0.6f}));

  for (int i = 0; i < 120; ++i)
    out.push_back(
        box(entity++,
            0,
            {210.0f + 80.0f * unit(random), 110.0f + 80.0f * unit(random)},
            {2.0f + 4.0f * unit(random), 2.0f + 4.0f * unit(random), 3.0f},
            3.1f * unit(random)));

  const std::array<glm::vec2, 4> woods{glm::vec2(50.0f, 50.0f),
                                       glm::vec2(450.0f, 50.0f),
                                       glm::vec2(50.0f, 250.0f),
                                       glm::vec2(450.0f, 250.0f)};

  for (const glm::vec2 wood : woods)
    for (int i = 0; i < 400; ++i)
      out.push_back(box(entity++,
                        0,
                        wood + glm::vec2(60.0f * unit(random) - 30.0f,
                                         60.0f * unit(random) - 30.0f),
                        {0.3f, 0.3f, 4.0f}));

  return out;
}

/**
 * Shapes of every kind at random over an area: upright and tipped boxes,
 * spheres, and capsules lying and standing, a few entities with two parts.
 * @param count how many entities
 * @param size metres across the square area, from the origin
 * @param seed the random seed
 * @return the shapes
 */
std::vector<Shape> randomShapes(int count, float size, uint32_t seed)
{
  std::mt19937 random(seed);
  std::uniform_real_distribution<float> place(0.0f, size);
  std::uniform_real_distribution<float> extent(0.05f, 2.0f);
  std::uniform_real_distribution<float> angle(-3.1f, 3.1f);
  std::vector<Shape> out;

  for (int i = 0; i < count; ++i)
  {
    const uint64_t entity = static_cast<uint64_t>(i) + 1;
    const glm::vec2 at(place(random), place(random));

    switch (i % 4)
    {
    case 0:
      out.push_back(
          box(entity,
              0,
              at,
              glm::vec3(extent(random), extent(random), extent(random)),
              angle(random)));
      break;
    case 1:
    {
      Shape s = box(entity,
                    0,
                    at,
                    glm::vec3(extent(random), extent(random), extent(random)));
      s.rotation = glm::normalize(
          glm::angleAxis(angle(random), glm::vec3(0.0f, 0.0f, 1.0f)) *
          glm::angleAxis(0.5f * angle(random), glm::vec3(1.0f, 0.0f, 0.0f)));
      s.bottom = 0.0f;
      s.top = 2.0f;
      out.push_back(s);
      break;
    }
    case 2:
      out.push_back(ball(entity, at, extent(random)));
      out.push_back(box(
          entity, 0, at + glm::vec2(1.0f, 0.0f), glm::vec3(0.3f, 0.3f, 0.5f)));
      break;
    default:
    {
      Shape s;
      s.kind = ShapeKind::Capsule;
      s.entity = entity;
      s.part = 2;
      s.half = glm::vec3(extent(random) * 0.5f, 0.0f, extent(random));
      s.rotation = glm::angleAxis(
          angle(random), glm::normalize(glm::vec3(1.0f, 0.3f, 0.0f)));
      s.centre = glm::vec3(at, 1.0f);
      s.bottom = 0.0f;
      s.top = 2.0f;
      out.push_back(s);
      break;
    }
    }
  }

  return out;
}

/**
 * Whether two snapshots answer every query the same at every cell's middle
 * over an area: distances, clearance under overhead shapes at a few heights,
 * and the shapes near each point.
 * @param a one
 * @param b the other
 * @param area the area
 * @return true when they do
 */
bool sameEverywhere(const CostmapSnapshot& a,
                    const CostmapSnapshot& b,
                    const Rect& area)
{
  const float cell = a.settings().cell;

  if (a.shapeCount() != b.shapeCount())
    return false;

  for (float y = area.lo.y + 0.5f * cell; y < area.hi.y; y += cell)
  {
    for (float x = area.lo.x + 0.5f * cell; x < area.hi.x; x += cell)
    {
      const glm::vec2 p(x, y);

      if (a.distance(p) != b.distance(p))
      {
        std::printf("  distance differs at (%.2f, %.2f): %.3f against %.3f\n",
                    p.x,
                    p.y,
                    a.distance(p),
                    b.distance(p));
        return false;
      }

      for (const float top : {1.0f, 3.0f, 6.0f})
      {
        if (a.overheadClearance(p, top) != b.overheadClearance(p, top))
        {
          std::printf("  overhead clearance for a top of %.1f differs at "
                      "(%.2f, %.2f): %.3f against %.3f\n",
                      top,
                      p.x,
                      p.y,
                      a.overheadClearance(p, top),
                      b.overheadClearance(p, top));
          return false;
        }
      }
    }
  }

  for (uint32_t i = 0; i < a.shapeCount(); ++i)
  {
    const Shape& s = a.shape(i);
    const Shape& t = b.shape(i);

    if (s.entity != t.entity || s.part != t.part || s.centre != t.centre ||
        s.half != t.half)
    {
      std::printf("  shape %u differs: entity %llu part %u against entity "
                  "%llu part %u\n",
                  i,
                  static_cast<unsigned long long>(s.entity),
                  s.part,
                  static_cast<unsigned long long>(t.entity),
                  t.part);
      return false;
    }
  }

  return true;
}

/**
 * The changes that replace every shape of the given entities with theirs in
 * a set of shapes.
 * @param shapes the shapes now
 * @param entities the entities that changed
 * @return one change per entity
 */
std::vector<ObstacleChange> changesOf(const std::vector<Shape>& shapes,
                                      std::span<const uint64_t> entities)
{
  std::vector<ObstacleChange> out;

  for (const uint64_t e : entities)
  {
    ObstacleChange change{.entity = e};

    for (const Shape& s : shapes)
      if (s.entity == e)
        change.shapes.push_back(s);

    out.push_back(std::move(change));
  }

  return out;
}

} // namespace

int main()
{
  TEST("clearance should be a lower bound on the true distance, and near it")
  {
    const std::vector<Shape> shapes = randomShapes(60, 40.0f, 7);
    const auto map = Costmap::build(shapes);
    const Overlay exact(shapes);
    std::mt19937 random(11);
    std::uniform_real_distribution<float> place(-8.0f, 48.0f);
    bool below = true;
    bool near = true;

    for (int i = 0; i < 20000; ++i)
    {
      const glm::vec2 p(place(random), place(random));
      const float truth = exact.distance(p, DISTANCE_MOST + 1.0f);
      const float bound = map->clearance(p);
      below = below && bound <= truth + 1e-4f;

      if (truth < DISTANCE_MOST - 2.0f * map->slack())
        near = near &&
               bound >= truth - 2.0f * map->slack() - DISTANCE_STEP - 1e-4f;
    }

    CHECK(below);
    CHECK(near);
    CHECK(map->slack() == std::sqrt(2.0f) * map->settings().cell);
  }

  TEST("a point far from everything should read DISTANCE_MOST, an empty "
       "costmap everywhere")
  {
    const auto map =
        Costmap::build({box(1, 0, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f})});
    CHECK(map->distance({30.0f, 0.0f}) == DISTANCE_MOST);
    CHECK(map->distance({-500.0f, 200.0f}) == DISTANCE_MOST);
    CHECK(map->distance({0.0f, 0.0f}) == 0.0f);
    const auto none = Costmap::build({});
    CHECK(none->shapeCount() == 0);
    CHECK(none->distance({0.0f, 0.0f}) == DISTANCE_MOST);
    CHECK(none->bounds().lo.x > none->bounds().hi.x);
  }

  TEST("an update should be the same as a build from scratch, tile for tile")
  {
    std::vector<Shape> shapes = randomShapes(80, 50.0f, 3);
    const auto first = Costmap::build(shapes);
    std::vector<uint64_t> changed{5, 6, 40, 200};

    // Entity 5 moves, 6 is gone, 40 turns and 200 is new.
    for (Shape& s : shapes)
    {
      if (s.entity == 5)
        s.centre += glm::vec3(3.0f, -2.0f, 0.0f);

      if (s.entity == 40)
        s.rotation = glm::normalize(
            glm::angleAxis(0.7f, glm::vec3(0.0f, 0.0f, 1.0f)) * s.rotation);
    }

    std::erase_if(shapes, [](const Shape& s) { return s.entity == 6; });
    shapes.push_back(box(200, 0, {25.0f, 25.0f}, {2.0f, 0.5f, 1.0f}, 0.3f));
    shapes.push_back(
        box(200, 1, {25.0f, 25.0f}, {1.0f, 1.0f, 0.5f}, 0.0f, 3.0f));
    const std::vector<ObstacleChange> changes = changesOf(shapes, changed);
    const auto updated = Costmap::update(first, changes, nullptr);
    const auto rebuilt = Costmap::build(shapes);
    CHECK(updated->revision() == first->revision() + 1);
    CHECK(sameEverywhere(*updated, *rebuilt, {{-8.0f, -8.0f}, {58.0f, 58.0f}}));

    // And again from that one, everything removed.
    std::vector<ObstacleChange> gone;

    for (const Shape& s : shapes)
      if (gone.empty() || gone.back().entity != s.entity)
        gone.push_back({.entity = s.entity});

    const auto cleared = Costmap::update(updated, gone, nullptr);
    CHECK(cleared->shapeCount() == 0);
    CHECK(cleared->distance({25.0f, 25.0f}) == DISTANCE_MOST);
  }

  TEST("a rig should pass under a roof but meet a beam, by height")
  {
    const Shape roof = box(1, 0, {0.0f, 0.0f}, {5.0f, 5.0f, 0.25f}, 0.0f, 3.5f);
    const Shape beam = box(2, 0, {20.0f, 0.0f}, {0.2f, 4.0f, 0.2f}, 0.0f, 1.2f);
    const auto map = Costmap::build({roof, beam});

    // The roof isn't in the ground layer: nothing to stand clear of there.
    CHECK(map->clearance({0.0f, 0.0f}) == DISTANCE_MOST - map->slack());
    CHECK(map->overheadClearance({0.0f, 0.0f}, 3.0f) ==
          DISTANCE_MOST - map->slack());
    CHECK(map->overheadClearance({0.0f, 0.0f}, 4.0f) < 0.0f);
    CHECK(map->overheadClearance({8.0f, 0.0f}, 4.0f) > 2.0f);
    CHECK(map->overheadClearance({8.0f, 0.0f}, 4.0f) <= 3.0f);

    // The beam is low enough to be a ground shape, met by every rig.
    CHECK(map->clearance({20.0f, 0.0f}) < 0.0f);
    CHECK(map->overheadClearance({20.0f, 0.0f}, 6.0f) ==
          DISTANCE_MOST - map->slack());
  }

  TEST("an update should share every tile it doesn't reach")
  {
    std::vector<Shape> shapes{box(1, 0, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}),
                              box(2, 0, {100.0f, 0.0f}, {1.0f, 1.0f, 1.0f})};
    const auto first = Costmap::build(shapes);
    shapes[0].centre.x += 1.0f;
    const std::vector<uint64_t> changed{1};
    const auto next =
        Costmap::update(first, changesOf(shapes, changed), nullptr);
    CHECK(next->sharesTile(*first, {100.0f, 0.0f}));
    CHECK(!next->sharesTile(*first, {0.5f, 0.0f}));
    CHECK(next->distance({100.0f, 0.0f}) == 0.0f);
  }

  TEST("changedSince() should name the areas changes met since a revision")
  {
    std::vector<Shape> shapes{box(1, 0, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}),
                              box(2, 0, {100.0f, 0.0f}, {1.0f, 1.0f, 1.0f})};
    const auto first = Costmap::build(shapes);
    shapes[0].centre.x += 2.0f;
    const std::vector<uint64_t> changed{1};
    const auto next =
        Costmap::update(first, changesOf(shapes, changed), nullptr);
    const auto same = Costmap::update(next, {}, nullptr);
    CHECK(next->changedSince(first->revision(), {{1.0f, -1.0f}, {4.0f, 1.0f}}));
    CHECK(
        next->changedSince(first->revision(), {{-2.0f, -2.0f}, {-0.5f, 2.0f}}));
    CHECK(!next->changedSince(
        first->revision(), {{90.0f, -5.0f}, {110.0f, 5.0f}}));
    CHECK(
        !next->changedSince(next->revision(), {{-5.0f, -5.0f}, {5.0f, 5.0f}}));
    CHECK(same->changedSince(first->revision(), {{1.0f, -1.0f}, {4.0f, 1.0f}}));
    CHECK(!same->changedSince(next->revision(), {{1.0f, -1.0f}, {4.0f, 1.0f}}));

    // A revision older than every change it keeps can't be told apart.
    auto map = same;
    const std::vector<uint64_t> far{2};

    for (int i = 0; i < 300; ++i)
      map = Costmap::update(map, changesOf(shapes, far), nullptr);

    CHECK(map->changedSince(
        first->revision(), {{-500.0f, -500.0f}, {-400.0f, -400.0f}}));
  }

  TEST("shapesIn() should give the shapes there ordered by entity and part")
  {
    std::vector<Shape> shapes{box(9, 0, {1.0f, 0.0f}, {0.5f, 0.5f, 0.5f}),
                              ball(3, {0.0f, 1.0f}, 0.4f),
                              box(3, 0, {0.0f, -1.0f}, {0.5f, 0.5f, 0.5f}),
                              box(5, 0, {50.0f, 50.0f}, {0.5f, 0.5f, 0.5f}),
                              box(7, 0, {13.0f, 0.0f}, {0.5f, 0.5f, 0.5f})};
    std::shuffle(shapes.begin(), shapes.end(), std::mt19937(5));
    const auto map = Costmap::build(shapes);
    std::vector<Shape> found;
    map->shapesIn({{-2.0f, -2.0f}, {14.0f, 2.0f}}, found);
    CHECK(found.size() == 4);
    CHECK((found.size() == 4 && found[0].entity == 3 && found[0].part == 0));
    CHECK((found.size() == 4 && found[1].entity == 3 && found[1].part == 1));
    CHECK((found.size() == 4 && found[2].entity == 7));
    CHECK((found.size() == 4 && found[3].entity == 9));

    int calls = 0;
    map->forShapesIn({{-30.0f, -30.0f}, {60.0f, 60.0f}},
                     [&](uint32_t, const Shape&) { ++calls; });
    CHECK(calls == 5);
  }

  TEST("an overlay should give exact distances, with buckets as without")
  {
    const Overlay one({box(1, 0, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f})});
    CHECK(std::abs(one.distance({3.0f, 0.0f}, 10.0f) - 2.0f) < 1e-5f);
    CHECK(std::abs(one.distance({4.0f, 5.0f}, 10.0f) - 5.0f) < 1e-5f);
    CHECK(one.distance({0.5f, 0.5f}, 10.0f) == 0.0f);
    CHECK(one.distance({30.0f, 0.0f}, 10.0f) == 10.0f);
    CHECK(Overlay().empty());

    const std::vector<Shape> shapes = randomShapes(48, 30.0f, 9);
    const Overlay many(shapes);
    std::vector<Overlay> each;

    for (const Shape& s : shapes)
      each.emplace_back(std::vector<Shape>{s});

    std::mt19937 random(13);
    std::uniform_real_distribution<float> place(-5.0f, 35.0f);
    bool same = true;

    for (int i = 0; i < 3000; ++i)
    {
      const glm::vec2 p(place(random), place(random));
      float best = 6.0f;

      for (const Overlay& o : each)
        best = std::min(best, o.distance(p, 6.0f));

      same = same && std::abs(many.distance(p, 6.0f) - best) < 1e-5f;
    }

    CHECK(same);
  }

  TEST("the same shapes and changes in any order should give the same snapshot")
  {
    std::vector<Shape> shapes = randomShapes(70, 45.0f, 21);
    std::vector<Shape> shuffled = shapes;
    std::shuffle(shuffled.begin(), shuffled.end(), std::mt19937(2));
    const auto a = Costmap::build(shapes);
    const auto b = Costmap::build(shuffled);
    CHECK(sameEverywhere(*a, *b, {{-8.0f, -8.0f}, {53.0f, 53.0f}}));

    for (Shape& s : shapes)
      if (s.entity % 7 == 0)
        s.centre += glm::vec3(1.5f, 0.5f, 0.0f);

    std::vector<uint64_t> moved;

    for (uint64_t e = 7; e <= 70; e += 7)
      moved.push_back(e);

    std::vector<ObstacleChange> changes = changesOf(shapes, moved);
    const auto x = Costmap::update(a, changes, nullptr);
    std::reverse(changes.begin(), changes.end());
    const auto y = Costmap::update(b, changes, nullptr);
    CHECK(sameEverywhere(*x, *y, {{-8.0f, -8.0f}, {53.0f, 53.0f}}));
  }

  TEST("one entity moving on a large site should rebuild only the tiles near "
       "it, however many updates it takes")
  {
    std::vector<Shape> shapes = siteShapes(17);
    const auto map = Costmap::build(shapes);
    glm::vec2 at(0.0f);

    for (Shape& s : shapes)
      if (s.entity == 1500)
      {
        at = glm::vec2(s.centre);
        s.centre += glm::vec3(0.5f, 0.2f, 0.0f);
      }

    const std::vector<uint64_t> moved{1500};
    const std::vector<ObstacleChange> changes = changesOf(shapes, moved);
    auto next = map;

    for (int i = 0; i < 10; ++i)
      next = Costmap::update(next, changes, nullptr);

    CHECK(next->shapeCount() == map->shapeCount());
    // A tile is 12.8 m across and reads 6.4 m past its sides.
    int far = 0;
    int rebuilt = 0;

    for (const Shape& s : shapes)
    {
      const glm::vec2 p(s.centre);

      if (glm::distance(p, at) < 40.0f)
        continue;

      ++far;
      rebuilt += !next->sharesTile(*map, p);
    }

    CHECK(far > 0);
    CHECK(rebuilt == 0);
  }

  return testing::report("costmapTests");
}
