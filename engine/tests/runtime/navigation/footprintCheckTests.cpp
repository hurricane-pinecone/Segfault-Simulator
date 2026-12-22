#include "../../testHarness.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/matrix_float3x3.hpp>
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
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <utility>
#include <vector>

// The leaf tests every navigation contact check shares (footprintCheck.h):
// box against box by the separating-axis test, box against sphere and
// capsule by exact distances, a footprint against a circle on the ground,
// and the boxes made of a vehicle's box at a pose and of a shape. The
// separating-axis test is also held to a brute-force look along the boxes'
// edges, so it never calls apart two boxes that meet. Then THE check over a
// costmap (its broad phase and exact test, held to the brute-force oracle on
// random worlds, level and tilted) and the rig's check of a way (RigCheck):
// exact beside a wall, the escape rule, the trailer and the inflation.

using namespace sfs;
using namespace sfs::nav;

namespace
{

/** A car-sized body: one box 4.4 by 1.8 m, 1.5 m tall. */
const std::array<Box3, 1> CAR{Box3{.back = -0.9f,
                                   .bottom = 0.2f,
                                   .front = 3.5f,
                                   .half = 0.9f,
                                   .shift = 0.0f,
                                   .top = 1.5f}};

/**
 * A box standing level, turned about +Z.
 * @param centre its middle
 * @param half its half sizes
 * @param yaw radians about +Z
 * @return the box
 */
Obb boxAt(glm::vec3 centre, glm::vec3 half, float yaw = 0.0f)
{
  return {.axes = glm::mat3_cast(math::yawRotation(yaw)),
          .centre = centre,
          .half = half};
}

/**
 * Whether a point is inside a box, its faces included.
 * @param box the box
 * @param point the point
 * @return true inside or on it
 */
bool inside(const Obb& box, glm::vec3 point)
{
  const glm::vec3 p = point - box.centre;

  for (int i = 0; i < 3; ++i)
    if (std::abs(glm::dot(p, box.axes[i])) > box.half[i])
      return false;

  return true;
}

/**
 * Whether any point along one box's edges, `steps` to an edge, is inside the
 * other box: the brute-force look the separating-axis test is held to.
 * @param a the box whose edges are walked
 * @param b the box looked in
 * @param steps points along each edge
 * @return true when one is inside
 */
bool edgeInside(const Obb& a, const Obb& b, int steps)
{
  for (int axis = 0; axis < 3; ++axis)
    for (const float u : {-1.0f, 1.0f})
      for (const float v : {-1.0f, 1.0f})
      {
        const int i = (axis + 1) % 3;
        const int j = (axis + 2) % 3;
        const glm::vec3 side = a.centre + a.axes[i] * (u * a.half[i]) +
                               a.axes[j] * (v * a.half[j]);

        for (int k = 0; k <= steps; ++k)
        {
          const float t = -1.0f + 2.0f * static_cast<float>(k) / steps;

          if (inside(b, side + a.axes[axis] * (t * a.half[axis])))
            return true;
        }
      }

  return false;
}

/**
 * A number drawn evenly between two others.
 * @param rng the generator
 * @param lo the least
 * @param hi the most
 * @return the number
 */
float uniform(std::mt19937& rng, float lo, float hi)
{
  return std::uniform_real_distribution<float>(lo, hi)(rng);
}

/**
 * A rotation drawn at random.
 * @param rng the generator
 * @return the rotation
 */
glm::quat randomTurn(std::mt19937& rng)
{
  const glm::vec3 axis = glm::normalize(glm::vec3(uniform(rng, -1.0f, 1.0f),
                                                  uniform(rng, -1.0f, 1.0f),
                                                  uniform(rng, -1.0f, 1.0f)) +
                                        glm::vec3(1.0e-3f));
  return glm::angleAxis(uniform(rng, -3.14f, 3.14f), axis);
}

/**
 * A uniform draw, the same on every platform (unlike std's distributions).
 * @param rng the generator
 * @param lo the least
 * @param hi the most
 * @return a value in lo..hi
 */
float draw(std::mt19937& rng, float lo, float hi)
{
  return lo + (hi - lo) * static_cast<float>(rng() - std::mt19937::min()) /
                  static_cast<float>(std::mt19937::max() - std::mt19937::min());
}

/**
 * A world of random shapes of every kind, some upright, some turned about
 * every axis, over 40 by 40 m, some low and some overhead.
 * @param rng the generator
 * @param count how many
 * @param ground the ground they stand on; null for level ground at 0
 * @return the shapes, an entity each
 */
std::vector<Shape>
randomShapes(std::mt19937& rng, int count, const Ground* ground = nullptr)
{
  std::vector<Shape> shapes;

  for (int i = 0; i < count; ++i)
  {
    Shape s;
    s.entity = static_cast<uint64_t>(100 + i);
    s.kind = static_cast<ShapeKind>(i % 3);
    s.half = {
        draw(rng, 0.1f, 1.5f), draw(rng, 0.1f, 1.5f), draw(rng, 0.2f, 1.5f)};
    s.centre = {draw(rng, -20.0f, 20.0f),
                draw(rng, -20.0f, 20.0f),
                draw(rng, 0.0f, 2.5f)};
    s.rotation = math::yawRotation(draw(rng, -math::PI, math::PI));

    if (i % 4 == 0)
      s.rotation = s.rotation * glm::angleAxis(draw(rng, -0.8f, 0.8f),
                                               glm::vec3(1.0f, 0.0f, 0.0f));

    const float reach = heightReach(s);
    s.bottom = s.centre.z - reach;
    s.top = s.centre.z + reach;

    if (ground)
      s.centre.z += ground->heightAt(glm::vec2(s.centre));

    shapes.push_back(s);
  }

  return shapes;
}

/**
 * A plan's request for a vehicle over shapes: what a RigCheck is made from.
 * @param shapes the shapes
 * @param boxes the vehicle's boxes
 * @param trailer what it tows, if anything
 * @return the request
 */
vehicle::PlanRequest requestOver(std::vector<Shape> shapes,
                                 std::span<const Box3> boxes,
                                 std::optional<Towed> trailer = std::nullopt)
{
  vehicle::PlanRequest q;
  q.map = Costmap::build(std::move(shapes));
  q.vehicle.boxes.assign(boxes.begin(), boxes.end());
  q.vehicle.minRadius = 5.0f;
  q.vehicle.trailer = trailer;
  q.tunables.room = 1.0f;
  return q;
}

/**
 * An upright box shape standing on the ground.
 * @param entity its entity
 * @param centre its middle on the ground
 * @param half its half sizes along and across
 * @param yaw radians about +Z
 * @return the shape, 2 m tall
 */
Shape uprightBox(uint64_t entity,
                 glm::vec2 centre,
                 glm::vec2 half,
                 float yaw = 0.0f)
{
  return {.bottom = 0.0f,
          .centre = {centre, 1.0f},
          .entity = entity,
          .half = {half, 1.0f},
          .kind = ShapeKind::Box,
          .rotation = math::yawRotation(yaw),
          .top = 2.0f};
}

} // namespace

int main()
{
  const Obb unit = boxAt({0.0f, 0.0f, 0.0f}, glm::vec3(1.0f));

  TEST("two boxes should overlap by the depth along their faces, and be apart "
       "once they only meet or are further")
  {
    const std::optional<float> near =
        overlapDepth(unit, boxAt({1.9f, 0.0f, 0.0f}, glm::vec3(1.0f)));
    CHECK(near.has_value());
    CHECK(testing::approx(near.value_or(0.0f), 0.1f, 1e-5f));
    CHECK(!overlapDepth(unit, boxAt({2.0f, 0.0f, 0.0f}, glm::vec3(1.0f))));
    CHECK(!overlapDepth(unit, boxAt({2.1f, 0.5f, 0.0f}, glm::vec3(1.0f))));
    // A box over the other's top, as a roof over a vehicle.
    CHECK(!overlapDepth(unit, boxAt({0.0f, 0.0f, 2.05f}, glm::vec3(1.0f))));
    CHECK(overlapDepth(unit, boxAt({0.0f, 0.0f, 1.95f}, glm::vec3(1.0f)))
              .has_value());
  }

  TEST("a box turned 45 degrees should meet another by its corner exactly")
  {
    // Its corner reaches sqrt(2) along x from its middle.
    const float reach = std::sqrt(2.0f);
    CHECK(!overlapDepth(
        unit,
        boxAt({1.0f + reach + 0.01f, 0.0f, 0.0f}, glm::vec3(1.0f), 0.785398f)));
    const std::optional<float> in = overlapDepth(
        unit,
        boxAt({1.0f + reach - 0.01f, 0.0f, 0.0f}, glm::vec3(1.0f), 0.785398f));
    CHECK(in.has_value());
    CHECK(testing::approx(in.value_or(0.0f), 0.01f, 1e-4f));
  }

  TEST("two boxes whose edges cross apart should be parted by the cross "
       "product of their edges, the faces alone not parting them")
  {
    // The unit box's edge along x at y = z = 1 faces n = (0, 1, 1)/sqrt(2).
    // The other box has an edge along (0, 1, -1)/sqrt(2), `gap` off that edge
    // along n, its faces turned 45 degrees to n, so no face separates them.
    const glm::vec3 n = glm::normalize(glm::vec3(0.0f, 1.0f, 1.0f));
    const glm::vec3 u1 = glm::normalize(glm::vec3(0.0f, 1.0f, -1.0f));
    const glm::vec3 u2 = glm::normalize(glm::vec3(1.0f, 0.0f, 0.0f) + n);
    const glm::vec3 u3 = glm::normalize(glm::vec3(1.0f, 0.0f, 0.0f) - n);

    for (const float gap : {0.01f, -0.01f})
    {
      const Obb other{
          .axes = glm::mat3(u2, u3, u1),
          .centre = glm::vec3(0.0f, 1.0f, 1.0f) + (gap + std::sqrt(2.0f)) * n,
          .half = glm::vec3(1.0f)};
      const std::optional<float> depth = overlapDepth(unit, other);

      if (gap > 0.0f)
        CHECK(!depth);
      else
      {
        CHECK(depth.has_value());
        CHECK(testing::approx(depth.value_or(0.0f), 0.01f, 1e-4f));
      }

      CHECK(overlapDepth(other, unit).has_value() == depth.has_value());
    }
  }

  TEST("random boxes should never be called apart when a point along one's "
       "edges is inside the other, and deep overlaps should be seen by that "
       "look too")
  {
    std::mt19937 rng(17);
    int overlapping = 0;
    int missed = 0;
    int unseen = 0;

    for (int trial = 0; trial < 3000; ++trial)
    {
      const Obb a{.axes = glm::mat3_cast(randomTurn(rng)),
                  .centre = {0.0f, 0.0f, 0.0f},
                  .half = {uniform(rng, 0.1f, 2.0f),
                           uniform(rng, 0.1f, 2.0f),
                           uniform(rng, 0.1f, 2.0f)}};
      const Obb b{.axes = glm::mat3_cast(randomTurn(rng)),
                  .centre = {uniform(rng, -3.0f, 3.0f),
                             uniform(rng, -3.0f, 3.0f),
                             uniform(rng, -3.0f, 3.0f)},
                  .half = {uniform(rng, 0.1f, 2.0f),
                           uniform(rng, 0.1f, 2.0f),
                           uniform(rng, 0.1f, 2.0f)}};
      const std::optional<float> depth = overlapDepth(a, b);
      const bool seen = edgeInside(a, b, 400) || edgeInside(b, a, 400) ||
                        inside(b, a.centre) || inside(a, b.centre);
      overlapping += depth.has_value();
      missed += seen && !depth;
      unseen += depth && *depth > 0.05f && !seen;
      CHECK(overlapDepth(b, a).has_value() == depth.has_value());
    }

    CHECK(overlapping > 300);
    CHECK(missed == 0);
    CHECK(unseen == 0);
  }

  TEST("a sphere should overlap a box by its radius less its centre's "
       "distance, at a face and at a corner")
  {
    CHECK(!overlapDepth(unit, glm::vec3(2.5f, 0.0f, 0.0f), 1.5f));
    CHECK(testing::approx(
        overlapDepth(unit, glm::vec3(2.5f, 0.0f, 0.0f), 2.0f).value_or(0.0f),
        0.5f,
        1e-5f));
    const float corner = std::sqrt(3.0f);
    CHECK(!overlapDepth(unit, glm::vec3(2.0f), corner - 0.01f));
    CHECK(testing::approx(
        overlapDepth(unit, glm::vec3(2.0f), corner + 0.01f).value_or(0.0f),
        0.01f,
        1e-4f));
    CHECK(testing::approx(distanceTo(unit, glm::vec3(0.5f)), 0.0f));
  }

  TEST("a capsule should overlap a box by its radius less its middle line's "
       "distance, along a face and past an edge")
  {
    const glm::vec3 a{-5.0f, 2.0f, 0.0f};
    const glm::vec3 b{5.0f, 2.0f, 0.0f};
    CHECK(testing::approx(distanceTo(unit, a, b), 1.0f, 1e-5f));
    CHECK(!overlapDepth(unit, a, b, 0.9f));
    CHECK(testing::approx(
        overlapDepth(unit, a, b, 1.1f).value_or(0.0f), 0.1f, 1e-5f));
    // Across the box's corner region at z = 1.5: nearest at x = y = 1.5.
    const glm::vec3 c{3.0f, 0.0f, 1.5f};
    const glm::vec3 d{0.0f, 3.0f, 1.5f};
    CHECK(testing::approx(distanceTo(unit, c, d), std::sqrt(0.75f), 1e-5f));
    CHECK(!overlapDepth(unit, c, d, 0.85f));
    CHECK(overlapDepth(unit, c, d, 0.88f).has_value());
    // A middle line through the box meets it.
    CHECK(testing::approx(
        distanceTo(unit, {-3.0f, 0.2f, 0.1f}, {3.0f, -0.1f, 0.3f}), 0.0f));
    // A capsule of no length is a sphere.
    CHECK(testing::approx(distanceTo(unit, glm::vec3(2.0f), glm::vec3(2.0f)),
                          distanceTo(unit, glm::vec3(2.0f))));
  }

  TEST("a segment's exact distance to a box should be the least of its "
       "points' distances, sampled finely")
  {
    std::mt19937 rng(23);
    int wrong = 0;

    for (int trial = 0; trial < 500; ++trial)
    {
      const Obb box{.axes = glm::mat3_cast(randomTurn(rng)),
                    .centre = {uniform(rng, -1.0f, 1.0f),
                               uniform(rng, -1.0f, 1.0f),
                               uniform(rng, -1.0f, 1.0f)},
                    .half = {uniform(rng, 0.1f, 2.0f),
                             uniform(rng, 0.1f, 2.0f),
                             uniform(rng, 0.1f, 2.0f)}};
      const glm::vec3 a{uniform(rng, -4.0f, 4.0f),
                        uniform(rng, -4.0f, 4.0f),
                        uniform(rng, -4.0f, 4.0f)};
      const glm::vec3 b{uniform(rng, -4.0f, 4.0f),
                        uniform(rng, -4.0f, 4.0f),
                        uniform(rng, -4.0f, 4.0f)};
      const float exact = distanceTo(box, a, b);
      float sampled = distanceTo(box, a);
      constexpr int STEPS = 20000;

      for (int k = 1; k <= STEPS; ++k)
        sampled = std::min(
            sampled,
            distanceTo(box, a + (b - a) * (static_cast<float>(k) / STEPS)));

      const float spacing = glm::length(b - a) / STEPS;
      wrong += exact > sampled + 1e-4f || sampled > exact + spacing + 1e-4f;
    }

    CHECK(wrong == 0);
  }

  TEST("a vehicle's box at a pose should stand where its frame puts it, grown "
       "along the ground only")
  {
    const Box3 box{.back = -1.0f,
                   .bottom = 0.2f,
                   .front = 3.0f,
                   .half = 1.0f,
                   .shift = 0.5f,
                   .top = 2.0f};
    const Obb at = obbOf(box, {{10.0f, 5.0f}, 0.5f * math::PI}, 0.1f);
    CHECK(testing::approx(at.centre.x, 9.5f, 1e-5f));
    CHECK(testing::approx(at.centre.y, 6.0f, 1e-5f));
    CHECK(testing::approx(at.centre.z, 1.1f, 1e-5f));
    CHECK(testing::approx(at.half.x, 2.1f, 1e-5f));
    CHECK(testing::approx(at.half.y, 1.1f, 1e-5f));
    CHECK(testing::approx(at.half.z, 0.9f, 1e-5f));
    CHECK(testing::approx(at.axes[0].y, 1.0f, 1e-5f));
  }

  TEST("shapes of every kind should be tested as their kind is, and reach up "
       "as they're turned")
  {
    const Shape wall{.centre = {3.0f, 0.0f, 1.0f},
                     .half = {0.1f, 2.0f, 1.0f},
                     .kind = ShapeKind::Box,
                     .rotation = math::yawRotation(0.3f)};
    CHECK(overlapDepth(unit, wall).has_value() ==
          overlapDepth(unit, obbOf(wall)).has_value());
    const Shape ball{.centre = {2.5f, 0.0f, 0.0f},
                     .half = {1.6f, 0.0f, 0.0f},
                     .kind = ShapeKind::Sphere};
    CHECK(
        testing::approx(overlapDepth(unit, ball).value_or(0.0f), 0.1f, 1e-5f));
    // An upright capsule 0.5 m round, its middle line 2 m long.
    const Shape post{.centre = {1.4f, 0.0f, 0.0f},
                     .half = {0.5f, 0.0f, 1.0f},
                     .kind = ShapeKind::Capsule};
    CHECK(
        testing::approx(overlapDepth(unit, post).value_or(0.0f), 0.1f, 1e-5f));
    CHECK(testing::approx(heightReach(post), 1.5f, 1e-5f));
    // The same capsule lying along x reaches up only its radius.
    Shape lying = post;
    lying.rotation =
        glm::angleAxis(0.5f * math::PI, glm::vec3(0.0f, 1.0f, 0.0f));
    CHECK(testing::approx(heightReach(lying), 0.5f, 1e-5f));
    // A box tipped onto its side reaches up its longest half.
    const Shape tipped{.half = {1.0f, 2.0f, 0.5f},
                       .rotation = glm::angleAxis(
                           0.5f * math::PI, glm::vec3(1.0f, 0.0f, 0.0f))};
    CHECK(testing::approx(heightReach(tipped), 2.0f, 1e-5f));
    CHECK(testing::approx(obbOf(post).half.z, 1.5f, 1e-5f));
  }

  TEST("a footprint should overlap a circle by its radius less its centre's "
       "distance, as the footprint is turned")
  {
    const Footprint along{.centre = {0.0f, 0.0f}, .half = {2.0f, 1.0f}};
    CHECK(testing::approx(
        overlapDepth(along, glm::vec2(0.0f, 1.5f), 0.6f).value_or(0.0f),
        0.1f,
        1e-5f));
    CHECK(!overlapDepth(along, glm::vec2(0.0f, 1.5f), 0.4f));
    CHECK(!overlapDepth(along, glm::vec2(0.0f, 1.5f), 0.5f));
    const Footprint across{.centre = {0.0f, 0.0f},
                           .half = {2.0f, 1.0f},
                           .heading = 0.5f * math::PI};
    CHECK(testing::approx(
        overlapDepth(across, glm::vec2(1.5f, 0.0f), 0.6f).value_or(0.0f),
        0.1f,
        1e-5f));
    CHECK(!overlapDepth(across, glm::vec2(2.5f, 0.0f), 0.6f));
  }

  TEST("a body's cover discs should hold every point of its grown boxes' "
       "footprints and sag no more than the cover's sag inside their sides")
  {
    const std::array<Box3, 2> boxes{
        Box3{.back = -1.0f, .front = 3.0f, .half = 1.2f, .shift = 0.0f},
        Box3{.back = 3.0f, .front = 3.4f, .half = 0.05f, .shift = 0.7f}};
    const CheckBody body = checkBodyOf(boxes, 0.02f);
    std::mt19937 rng(7);
    int outside = 0;

    for (int i = 0; i < 4000; ++i)
    {
      const Box3& b = body.boxes[static_cast<std::size_t>(i % 2)];
      const glm::vec2 p{
          draw(rng, b.back, b.front), b.shift + draw(rng, -b.half, b.half)};
      const bool held = std::any_of(
          body.discs.begin(),
          body.discs.end(),
          [&](const CoverDisc& d)
          { return glm::length(p - d.centre) <= d.radius + 1e-4f; });
      outside += held ? 0 : 1;
    }

    CHECK(outside == 0);

    for (const CoverDisc& d : body.discs)
    {
      CHECK(d.radius - body.boxes[d.box].half <= COVER_SAG + 1e-4f);
      CHECK(glm::length(d.centre - body.coverCentre) + d.radius <=
            body.coverRadius + 1e-4f);
    }

    CHECK(testing::approx(body.boxes[0].half, 1.22f, 1e-5f));
    CHECK(testing::approx(body.boxes[0].front, 3.02f, 1e-5f));
  }

  TEST("THE check over a costmap should agree with the brute-force oracle "
       "everywhere, its broad phase never calling a touch clear")
  {
    std::mt19937 rng(11);
    const std::vector<Shape> shapes = randomShapes(rng, 120);
    const std::shared_ptr<const CostmapSnapshot> map = Costmap::build(shapes);
    const CheckBody body = checkBodyOf(CAR, 0.02f);
    const Obstacles obstacles{.ignore = {}, .map = map.get()};
    int touching = 0;
    int wrong = 0;

    for (int i = 0; i < 3000; ++i)
    {
      const Pose2 pose{{draw(rng, -22.0f, 22.0f), draw(rng, -22.0f, 22.0f)},
                       draw(rng, -math::PI, math::PI)};
      const bool oracle =
          oracleHit(CAR, 0.02f, pose, nullptr, shapes).has_value();
      const bool checked =
          hitAt(body, pose, nullptr, glm::vec2(0.0f), obstacles).has_value();
      touching += oracle ? 1 : 0;
      wrong += oracle != checked ? 1 : 0;
    }

    CHECK(touching > 300);
    CHECK(wrong == 0);
  }

  TEST("THE check should stand a body at the ground's tilt, as the oracle "
       "does, and meet a beam it only reaches tilted")
  {
    std::mt19937 rng(13);
    const std::shared_ptr<const Ground> slope =
        std::make_shared<FunctionGround>(
            [](glm::vec2 p) { return 0.15f * p.x + 0.05f * std::sin(p.y); },
            0.2f);
    const std::vector<Shape> shapes = randomShapes(rng, 80, slope.get());
    const std::shared_ptr<const CostmapSnapshot> map =
        Costmap::build(shapes, slope);
    const CheckBody body = checkBodyOf(CAR, 0.02f);
    const Obstacles obstacles{.ignore = {}, .map = map.get()};
    int wrong = 0;

    for (int i = 0; i < 2000; ++i)
    {
      const Pose2 pose{{draw(rng, -22.0f, 22.0f), draw(rng, -22.0f, 22.0f)},
                       draw(rng, -math::PI, math::PI)};
      const bool oracle =
          oracleHit(CAR, 0.02f, pose, slope.get(), shapes).has_value();
      wrong +=
          oracle != hitAt(body, pose, slope.get(), glm::vec2(0.0f), obstacles)
                        .has_value()
              ? 1
              : 0;
    }

    CHECK(wrong == 0);
    const Stance stood =
        stanceOf({{10.0f, 0.0f}, 0.0f}, body.span, slope.get());
    const Obb box = obbOf(body.boxes[0], stood, glm::vec2(0.0f));
    CHECK(box.centre.z > 1.5f);
    CHECK(box.axes[0].z > 0.1f);
    CHECK(leanOf(body, stood) > 0.1f);
  }

  TEST("standing agents in the overlay should be checked as the costmap's "
       "shapes are, and let off by their entity")
  {
    const std::vector<Shape> parked{uprightBox(9, {4.0f, 0.0f}, {1.0f, 1.0f})};
    const Overlay overlay(parked);
    const CheckBody body = checkBodyOf(CAR, 0.02f);
    const std::array<uint64_t, 1> nine{9};
    const Obstacles plain{.ignore = {}, .overlay = &overlay};
    const Obstacles letOff{.ignore = nine, .overlay = &overlay};
    CHECK(hitAt(body, {{0.0f, 0.0f}, 0.0f}, nullptr, glm::vec2(0.0f), plain)
              .has_value());
    CHECK(hitAt(body, {{0.0f, 0.0f}, 0.0f}, nullptr, glm::vec2(0.0f), plain)
              .value_or(Hit{})
              .id == 9);
    CHECK(!hitAt(body, {{0.0f, 0.0f}, 0.0f}, nullptr, glm::vec2(0.0f), letOff)
               .has_value());
    CHECK(!hitAt(body, {{0.0f, 3.0f}, 0.0f}, nullptr, glm::vec2(0.0f), plain)
               .has_value());
    CHECK(broadClearance(body, {{-10.0f, 0.0f}, 0.0f}, 0.0f, 0.0f, plain) >
          5.0f);
  }

  TEST("a rig's check should be exact: running 2 mm off a wall is clear, 1 mm "
       "into it is a touch")
  {
    // A wall along +x whose near face is at y = 2; the car's side is 0.9 m
    // from its middle line, so at y = 2 - 0.9 it runs flush with it.
    const std::vector<Shape> wall{uprightBox(1, {20.0f, 2.1f}, {30.0f, 0.1f})};
    const vehicle::PlanRequest q = requestOver(wall, CAR);
    const vehicle::RigCheck rig(q);
    const std::array<vehicle::Segment, 1> straight{
        vehicle::Segment{.gear = 1, .length = 20.0f}};
    const auto runs = [&](float y)
    {
      vehicle::RigCheck::Walk w = rig.startWalk({{0.0f, y}, 0.0f}, 0.0f);
      return rig.walk({{0.0f, y}, 0.0f}, straight, true, w);
    };
    CHECK(runs(2.0f - 0.9f - 0.002f));
    CHECK(!runs(2.0f - 0.9f + 0.001f));
    CHECK(!rig.touches({{5.0f, 1.0f}, 0.0f}, std::nullopt).has_value());
    CHECK(rig.touches({{5.0f, 1.2f}, 0.0f}, std::nullopt).value_or(Hit{}).id ==
          1);
    CHECK(rig.clearBetween(
        {{0.0f, 0.0f}, 0.0f}, {{10.0f, 0.0f}, 0.0f}, 0.0f, 0.0f, 0.0f));
    CHECK(!rig.clearBetween(
        {{0.0f, 0.0f}, 0.0f}, {{10.0f, 1.5f}, 0.0f}, 0.0f, 0.0f, 0.0f));
  }

  TEST("a rig's walk should find a post its motion passes between two "
       "poses, and name it when asked")
  {
    const std::vector<Shape> post{uprightBox(4, {10.0f, 0.0f}, {0.05f, 0.05f})};
    const vehicle::PlanRequest q = requestOver(post, CAR);
    const vehicle::RigCheck rig(q);
    CHECK(!rig.clearBetween(
        {{4.0f, 0.0f}, 0.0f}, {{9.0f, 0.0f}, 0.0f}, 0.0f, 0.0f, 0.0f));
    const std::array<vehicle::Segment, 1> straight{
        vehicle::Segment{.gear = 1, .length = 30.0f}};
    vehicle::RigCheck::Walk w = rig.startWalk({{0.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(!rig.walk({{0.0f, 0.0f}, 0.0f}, straight, true, w, true));
    CHECK(w.hit.has_value());
    CHECK(w.hit.value_or(Hit{}).id == 4);
    CHECK(w.end.position.x < 10.0f);
  }

  TEST("a rig that starts touching should get out by the escape rule: away "
       "from what it touches, never deeper into it")
  {
    // The car's nose stands 5 cm into a wall ahead.
    const std::vector<Shape> wall{uprightBox(
        2, {3.5f + CONTACT_TOLERANCE + 0.5f - 0.05f, 0.0f}, {0.5f, 5.0f})};
    const vehicle::PlanRequest q = requestOver(wall, CAR);
    const vehicle::RigCheck rig(q);
    const Pose2 from{{0.0f, 0.0f}, 0.0f};
    CHECK(rig.touches(from, std::nullopt).has_value());
    std::vector<Overlap> in;
    rig.letOffAt(from, 0.0f, {}, in);
    CHECK(in.size() == 1);
    CHECK(testing::approx(in.empty() ? 0.0f : in.front().depth, 0.05f, 2e-3f));
    const std::array<vehicle::Segment, 1> back{
        vehicle::Segment{.gear = -1, .length = 4.0f}};
    const std::array<vehicle::Segment, 1> ahead{
        vehicle::Segment{.gear = 1, .length = 1.0f}};
    vehicle::RigCheck::Walk out = rig.startWalk(from, 0.0f);
    CHECK(out.escape > 0.0f);
    CHECK(rig.walk(from, back, true, out));
    CHECK(out.escape <= 0.0f);
    vehicle::RigCheck::Walk deeper = rig.startWalk(from, 0.0f);
    CHECK(!rig.walk(from, ahead, true, deeper));
  }

  TEST("a towing rig's trailer should be checked where THE hitch model swings "
       "it, off-tracking past a post on the inside of a turn")
  {
    Towed trailer;
    trailer.box = Box3{.back = -1.0f,
                       .bottom = 0.3f,
                       .front = 3.5f,
                       .half = 1.0f,
                       .shift = 0.0f,
                       .top = 2.5f};
    trailer.drawbar = 4.0f;
    trailer.hitchBehind = 1.0f;
    // A post the tractor passes clear of on a left turn, but that the trailer,
    // cutting the corner, would meet.
    const vehicle::PlanRequest none = requestOver({}, CAR, trailer);
    const vehicle::RigCheck free(none);
    const std::array<vehicle::Segment, 1> turn{
        vehicle::Segment{.gear = 1, .length = 12.0f, .k0 = 0.12f, .k1 = 0.12f}};
    vehicle::RigCheck::Walk w = free.startWalk({{0.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(free.walk({{0.0f, 0.0f}, 0.0f}, turn, true, w));
    // A post just inside the trailer's axle at the end, off the tractor's own
    // track towards the turn's middle, which the tractor alone passes clear of.
    const Pose2 axle = vehicle::trailerPose(trailer, w.end, w.hitch);
    CHECK(std::abs(w.hitch) > 0.2f);
    const glm::vec2 middle{0.0f, 1.0f / 0.12f};
    const glm::vec2 inside =
        axle.position + 0.8f * glm::normalize(middle - axle.position);
    const std::vector<Shape> post{uprightBox(5, inside, {0.1f, 0.1f})};
    const vehicle::PlanRequest alone = requestOver(post, CAR);
    const vehicle::RigCheck tractor(alone);
    vehicle::RigCheck::Walk solo =
        tractor.startWalk({{0.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(tractor.walk({{0.0f, 0.0f}, 0.0f}, turn, true, solo));
    const vehicle::PlanRequest q = requestOver(post, CAR, trailer);
    const vehicle::RigCheck rig(q);
    vehicle::RigCheck::Walk again = rig.startWalk({{0.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(!rig.walk({{0.0f, 0.0f}, 0.0f}, turn, true, again, true));
    CHECK(again.hit.value_or(Hit{}).id == 5);
    CHECK(!rig.touches(w.end, std::nullopt).has_value());
    CHECK(rig.touches(w.end, w.hitch).has_value());
  }

  TEST("a rig's inflation should be 1 at contact, fall off with clearance and "
       "be 0 past the room kept, and price a way's steps")
  {
    const std::vector<Shape> wall{uprightBox(1, {0.0f, 10.0f}, {50.0f, 0.1f})};
    const vehicle::PlanRequest q = requestOver(wall, CAR);
    const vehicle::RigCheck rig(q);
    const float far = rig.inflationAt({{0.0f, 0.0f}, 0.0f}, 0.0f);
    const float near =
        rig.inflationAt({{0.0f, 10.0f - 0.1f - 0.92f - 0.3f}, 0.0f}, 0.0f);
    const float nearer =
        rig.inflationAt({{0.0f, 10.0f - 0.1f - 0.92f - 0.1f}, 0.0f}, 0.0f);
    CHECK(far == 0.0f);
    CHECK(near > 0.0f);
    CHECK(nearer > near);
    CHECK(nearer <= 1.0f);
    // Off the wall's inflation a straight costs its length; near it, more.
    const std::array<vehicle::Segment, 1> straight{
        vehicle::Segment{.gear = 1, .length = 10.0f}};
    vehicle::RigCheck::Walk open = rig.startWalk({{-5.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(rig.walk({{-5.0f, 0.0f}, 0.0f}, straight, true, open));
    CHECK(testing::approx(open.cost, 10.0f, 1e-3f));
    vehicle::RigCheck::Walk tight = rig.startWalk({{-5.0f, 8.7f}, 0.0f}, 0.0f);
    CHECK(rig.walk({{-5.0f, 8.7f}, 0.0f}, straight, true, tight));
    CHECK(tight.cost > 10.5f);
    // Backing costs its reverse factor; a change of gear its cusp metres.
    const std::array<vehicle::Segment, 2> shunt{
        vehicle::Segment{.gear = 1, .length = 2.0f},
        vehicle::Segment{.gear = -1, .length = 2.0f}};
    vehicle::RigCheck::Walk shunted =
        rig.startWalk({{-5.0f, 0.0f}, 0.0f}, 0.0f);
    CHECK(rig.walk({{-5.0f, 0.0f}, 0.0f}, shunt, true, shunted));
    CHECK(testing::approx(
        shunted.cost,
        2.0f + 2.0f * rig.costs.reverseFactor + rig.costs.cuspMetres,
        1e-3f));
  }

  return testing::report("footprintCheckTests");
}
