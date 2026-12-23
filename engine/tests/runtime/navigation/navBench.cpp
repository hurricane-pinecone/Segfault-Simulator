#include "navBench.h"

#include "behaviourChecks.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace sfs;
using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace navBench
{
namespace
{

/** Metres each side of a rig in the gate suite's gaps. */
constexpr float GATE_SIDES[] = {0.02f, 0.05f, 0.10f};
/** A gate pen's wall, metres from its middle line to each face. */
constexpr float GATE_WALL_HALF = 0.1f;
/** Metres up to a gate pen's wall's top. */
constexpr float GATE_WALL_TOP = 3.0f;
/** Never: a factor no way pays. */
constexpr float INF = std::numeric_limits<float>::infinity();
/** The most draws a clear pose is looked for in. */
constexpr int MOST_DRAWS = 5000;

/** A world being laid out: its shapes, and the entity the next one is. */
struct Layout
{
  /**
   * Adds a shape as an entity of its own, or as the next part of the entity
   * added last.
   * @param shape the shape
   * @param partOfLast whether it's a part of the entity added last
   */
  void add(Shape shape, bool partOfLast = false)
  {
    if (partOfLast && !shapes.empty())
    {
      shape.entity = shapes.back().entity;
      shape.part = shapes.back().part + 1;
    }
    else
      shape.entity = next++;

    shapes.push_back(shape);
  }

  /** The entity the next shape added on its own is. */
  uint64_t next = 1;
  /** The shapes laid so far. */
  std::vector<Shape> shapes;
};

/**
 * An upright box on level ground, turned about +Z.
 * @param centre its middle on the ground
 * @param half its half length along its yaw and half width across it
 * @param yaw radians about +Z
 * @param bottom metres up to its underside
 * @param top metres up to its top
 * @return the shape
 */
Shape boxShape(glm::vec2 centre,
               glm::vec2 half,
               float yaw,
               float bottom,
               float top)
{
  return {.bottom = bottom,
          .centre = {centre, 0.5f * (bottom + top)},
          .half = {half, 0.5f * (top - bottom)},
          .kind = ShapeKind::Box,
          .rotation = math::yawRotation(yaw),
          .top = top};
}

/**
 * A post or a tree: an upright capsule sunk its radius into the ground, so
 * it stands its full width from the ground up.
 * @param at where it stands
 * @param radius its radius
 * @param top metres up to its top
 * @return the shape
 */
Shape postShape(glm::vec2 at, float radius, float top)
{
  const float half = 0.5f * (top - radius);
  return {.bottom = -radius,
          .centre = {at, half},
          .half = {radius, radius, half},
          .kind = ShapeKind::Capsule,
          .top = top};
}

/**
 * A wall from one point to another, standing on the ground.
 * @param a one end of its middle line
 * @param b the other end
 * @param halfThick metres from its middle line to each face
 * @param top metres up to its top
 * @return the shape
 */
Shape wallShape(glm::vec2 a, glm::vec2 b, float halfThick, float top)
{
  const glm::vec2 d = b - a;
  return boxShape(0.5f * (a + b),
                  {0.5f * glm::length(d), halfThick},
                  std::atan2(d.y, d.x),
                  0.0f,
                  top);
}

/**
 * A number drawn evenly between two others, the same on every platform.
 * @param rng the generator
 * @param lo the least
 * @param hi the most
 * @return the number
 */
float uniform(std::mt19937& rng, float lo, float hi)
{
  return lo + (hi - lo) * static_cast<float>(rng()) / 4294967296.0f;
}

/**
 * A pose drawn in an area, at any heading, where the rig stands clear.
 * @param rng the generator
 * @param shapes the world's shapes
 * @param vehicle the rig
 * @param area where its reference point may be
 * @param keep metres it stands clear of everything by
 * @return the pose; none when none was found
 */
std::optional<Pose2> clearPose(std::mt19937& rng,
                               const std::vector<Shape>& shapes,
                               const VehicleModel& vehicle,
                               Rect area,
                               float keep)
{
  for (int draw = 0; draw < MOST_DRAWS; ++draw)
  {
    const Pose2 pose{{uniform(rng, area.lo.x, area.hi.x),
                      uniform(rng, area.lo.y, area.hi.y)},
                     uniform(rng, -math::PI, math::PI)};

    if (!touchAt(shapes, vehicle, pose, 0.0f, keep))
      return pose;
  }

  return std::nullopt;
}

/**
 * Trips between poses drawn clear in an area, a set distance apart.
 * @param kind their class
 * @param label what their names start with
 * @param world the world's shapes
 * @param rigs the rigs, taken in turn
 * @param count how many
 * @param seed the generator's seed
 * @param area where poses are drawn
 * @param least the least metres apart a trip's ends are
 * @param most the most metres apart
 * @param keep metres the rig stands clear of everything by at either end
 * @return the scenarios
 */
std::vector<Scenario>
trips(Kind kind,
      const std::string& label,
      const std::shared_ptr<const std::vector<Shape>>& world,
      const std::vector<std::pair<std::string, VehicleModel>>& rigs,
      int count,
      uint32_t seed,
      Rect area,
      float least,
      float most,
      float keep)
{
  std::vector<Scenario> out;
  std::mt19937 rng(seed);

  for (int i = 0; i < count; ++i)
  {
    const auto& [rig, vehicle] =
        rigs[static_cast<std::size_t>(i) % rigs.size()];

    for (int draw = 0; draw < MOST_DRAWS; ++draw)
    {
      const std::optional<Pose2> from =
          clearPose(rng, *world, vehicle, area, keep);
      const std::optional<Pose2> to =
          clearPose(rng, *world, vehicle, area, keep);

      if (!from || !to)
        continue;

      const float apart = glm::distance(from->position, to->position);

      if (apart < least || apart > most)
        continue;

      out.push_back({.goals = {{.pose = *to}},
                     .kind = kind,
                     .name = label + " " + std::to_string(i) + " " + rig,
                     .shapes = world,
                     .start = *from,
                     .vehicle = vehicle});
      break;
    }
  }

  return out;
}

/**
 * Short trips over open ground: a few trees far off round an open area,
 * trips of 15 to 60 m inside it.
 * @return the scenarios
 */
std::vector<Scenario> openShort()
{
  Layout layout;

  for (const glm::vec2 corner : {glm::vec2{-120.0f, -120.0f},
                                 glm::vec2{120.0f, -120.0f},
                                 glm::vec2{-120.0f, 120.0f},
                                 glm::vec2{120.0f, 120.0f}})
    layout.add(postShape(corner, 0.5f, 8.0f));

  const auto world =
      std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
  return trips(Kind::OpenShort,
               "open short",
               world,
               {{"car", car()},
                {"truck", truck()},
                {"wide tool", wideTool()},
                {"towing", towing()}},
               24,
               101,
               {{-40.0f, -40.0f}, {40.0f, 40.0f}},
               15.0f,
               60.0f,
               0.5f);
}

/**
 * Long trips over open ground 700 by 300 m with sheds and trees scattered
 * over it, 100 to 600 m each.
 * @return the scenarios
 */
std::vector<Scenario> openLong()
{
  Layout layout;
  std::mt19937 rng(202);

  for (int i = 0; i < 10; ++i)
    layout.add(
        boxShape({uniform(rng, 20.0f, 680.0f), uniform(rng, 20.0f, 280.0f)},
                 {uniform(rng, 4.0f, 10.0f), uniform(rng, 3.0f, 6.0f)},
                 uniform(rng, -math::PI, math::PI),
                 0.0f,
                 5.0f));

  for (int i = 0; i < 80; ++i)
    layout.add(
        postShape({uniform(rng, 0.0f, 700.0f), uniform(rng, 0.0f, 300.0f)},
                  uniform(rng, 0.3f, 0.8f),
                  uniform(rng, 6.0f, 10.0f)));

  const auto world =
      std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
  return trips(Kind::OpenLong,
               "open long",
               world,
               {{"truck", truck()},
                {"wide tool", wideTool()},
                {"towing", towing()},
                {"articulated", articulated()}},
               12,
               203,
               {{10.0f, 10.0f}, {690.0f, 290.0f}},
               100.0f,
               600.0f,
               1.0f);
}

/**
 * The gate suite: each rig of the suite through gaps of its width and each
 * of GATE_SIDES.
 * @return the scenarios
 */
std::vector<Scenario> gateways()
{
  std::vector<Scenario> out;

  for (const auto& [rig, vehicle] :
       std::vector<std::pair<std::string, VehicleModel>>{
           {"car", car()}, {"wide tool", wideTool()}, {"towing", towing()}})
    for (const float side : GATE_SIDES)
      for (Scenario& s : gateScenarios(rig, vehicle, side))
        out.push_back(std::move(s));

  return out;
}

/**
 * A lane 4 m wide off open ground, too narrow for any rig to turn in, from
 * x = 0 east: with no bay, it runs 38 m to a shed at its end; with one, it
 * opens after 30 m into a walled bay 20 by 24 m, wide enough to turn in, a
 * shed as wide as the lane off its far wall.
 * @param bay whether it has the bay
 * @return its shapes
 */
std::shared_ptr<const std::vector<Shape>> laneway(bool bay)
{
  Layout layout;
  const float side = 2.15f;
  const float end = bay ? 58.0f : 38.0f;

  if (!bay)
    for (const float y : {-side, side})
      layout.add(wallShape({0.0f, y}, {end, y}, 0.15f, 3.0f));

  if (bay)
    for (const float y : {-side, side})
    {
      const float out = y < 0.0f ? -12.0f : 12.0f;
      layout.add(wallShape({0.0f, y}, {30.0f, y}, 0.15f, 3.0f));
      layout.add(wallShape({30.0f, y}, {30.0f, out}, 0.15f, 3.0f));
      layout.add(wallShape({30.0f, out}, {50.0f, out}, 0.15f, 3.0f));
      layout.add(wallShape({50.0f, out}, {50.0f, y}, 0.15f, 3.0f));
      layout.add(wallShape({50.0f, y}, {end, y}, 0.15f, 3.0f));
    }

  layout.add(wallShape({end, -side - 0.15f}, {end, side + 0.15f}, 0.15f, 3.0f));
  return std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
}

/**
 * Into a shed at the end of a lane, the goal facing out, as it's parked to
 * drive straight out again, from open ground facing along the lane: down a
 * lane too narrow to turn in, and down one with a bay to turn in at its far
 * end, for the car and the truck.
 * @return the scenarios
 */
std::vector<Scenario> laneways()
{
  std::vector<Scenario> out;

  for (const bool bay : {false, true})
  {
    const std::shared_ptr<const std::vector<Shape>> world = laneway(bay);
    const float goal = bay ? 56.0f : 36.0f;

    for (const auto& [rig, vehicle] :
         std::vector<std::pair<std::string, VehicleModel>>{
             {"car", car()}, {"truck", truck()}})
      out.push_back(
          {.goals = {{.pose = {{goal, 0.0f}, math::PI}}},
           .kind = Kind::YardUntowed,
           .name = std::string(bay ? "laneway bay " : "laneway ") + rig,
           .shapes = world,
           .start = {{-20.0f, -8.0f}, 0.0f},
           .vehicle = vehicle});
  }

  return out;
}

/**
 * The yard: sheds, a post-and-rail fence with a 7 m gate, a bay under a
 * roof on four posts, trees, parked machines and a dead-end lane 8.7 m wide.
 * @return its shapes
 */
std::shared_ptr<const std::vector<Shape>> yard()
{
  Layout layout;
  layout.add(boxShape({20.0f, 20.0f}, {8.0f, 5.0f}, 0.0f, 0.0f, 5.0f));
  layout.add(boxShape({-15.0f, 25.0f}, {6.0f, 9.0f}, 0.3f, 0.0f, 5.0f));
  layout.add(boxShape({30.0f, -20.0f}, {10.0f, 4.0f}, 0.0f, 0.0f, 5.0f));

  // A fence along y = 0 from x = -40 to 60 with a gate 7 m wide at x = 5: a
  // post every 2.5 m and two rails between each two, one entity each side.
  for (const auto& [from, to] :
       {std::pair{-40.0f, 1.5f}, std::pair{8.5f, 60.0f}})
  {
    bool first = true;

    for (float x = from; x <= to + 1e-3f; x += 2.5f)
    {
      layout.add(
          boxShape({x, 0.0f}, {0.075f, 0.075f}, 0.0f, 0.0f, 1.4f), !first);
      first = false;

      if (x + 2.5f > to + 1e-3f)
        continue;

      for (const float z : {0.45f, 1.05f})
        layout.add(
            boxShape(
                {x + 1.25f, 0.0f}, {1.175f, 0.03f}, 0.0f, z - 0.06f, z + 0.06f),
            true);
    }
  }

  // A bay 10 by 8 m under a roof 4.6 m up, over anything driven.
  for (const glm::vec2 corner : {glm::vec2{-10.0f, -29.0f},
                                 glm::vec2{0.0f, -29.0f},
                                 glm::vec2{-10.0f, -21.0f},
                                 glm::vec2{0.0f, -21.0f}})
    layout.add(boxShape(corner, {0.15f, 0.15f}, 0.0f, 0.0f, 4.8f));

  layout.add(boxShape({-5.0f, -25.0f}, {5.3f, 4.3f}, 0.0f, 4.6f, 4.8f));

  for (int t = 0; t < 6; ++t)
    layout.add(postShape(
        {-30.0f + 9.0f * t, -12.0f + 3.0f * static_cast<float>(t % 2)},
        0.5f,
        8.0f));

  layout.add(boxShape({5.0f, 12.0f}, {2.25f, 1.1f}, 0.2f, 0.0f, 2.5f));
  layout.add(boxShape({-25.0f, 8.0f}, {2.25f, 1.1f}, 1.4f, 0.0f, 2.5f));
  layout.add(boxShape({40.0f, 8.0f}, {3.0f, 1.25f}, 0.0f, 0.0f, 3.0f));
  layout.add(boxShape({15.0f, -10.0f}, {2.25f, 1.1f}, 2.6f, 0.0f, 2.5f));
  layout.add(boxShape({-20.0f, -30.0f}, {2.25f, 1.1f}, 0.0f, 0.0f, 2.5f));
  // The dead-end lane, open to the west.
  layout.add(wallShape({45.0f, 20.0f}, {70.0f, 20.0f}, 0.15f, 2.0f));
  layout.add(wallShape({45.0f, 29.0f}, {70.0f, 29.0f}, 0.15f, 2.0f));
  layout.add(wallShape({70.0f, 20.0f}, {70.0f, 29.0f}, 0.15f, 2.0f));
  return std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
}

/**
 * Trips about the yard untowed, and turns round in its dead-end lane, which
 * is too narrow to turn in without backing.
 * @param world the yard's shapes
 * @return the scenarios
 */
std::vector<Scenario>
yardUntowed(const std::shared_ptr<const std::vector<Shape>>& world)
{
  const std::vector<std::pair<std::string, VehicleModel>> rigs{
      {"car", car()}, {"truck", truck()}, {"wide tool", wideTool()}};
  std::vector<Scenario> out = trips(Kind::YardUntowed,
                                    "yard",
                                    world,
                                    rigs,
                                    16,
                                    303,
                                    {{-35.0f, -35.0f}, {55.0f, 40.0f}},
                                    15.0f,
                                    std::numeric_limits<float>::infinity(),
                                    0.5f);

  for (const auto& [rig, vehicle] : rigs)
    out.push_back({.goals = {{.pose = {{52.0f, 24.5f}, math::PI}}},
                   .kind = Kind::YardUntowed,
                   .name = "yard turn round " + rig,
                   .shapes = world,
                   .start = {{60.0f, 24.5f}, 0.0f},
                   .vehicle = vehicle});

  return out;
}

/**
 * Trips about the yard with a trailer pulled forward, and a turn round the
 * corner of an L-shaped lane 16 m wide past a post on the inside of the
 * turn, where the trailer cuts in.
 * @param world the yard's shapes
 * @return the scenarios
 */
std::vector<Scenario>
yardTowed(const std::shared_ptr<const std::vector<Shape>>& world)
{
  std::vector<Scenario> out = trips(Kind::YardTowed,
                                    "yard towing",
                                    world,
                                    {{"towing", towing()}},
                                    10,
                                    404,
                                    {{-35.0f, -35.0f}, {55.0f, 40.0f}},
                                    15.0f,
                                    std::numeric_limits<float>::infinity(),
                                    0.5f);
  Layout layout;

  // The lane east from x = -60 along y 0..16, then north along x 0..16 to
  // y = 70, closed at both ends.
  for (const auto& [a, b] :
       {std::pair{glm::vec2{-60.0f, 0.0f}, glm::vec2{16.0f, 0.0f}},
        std::pair{glm::vec2{16.0f, 0.0f}, glm::vec2{16.0f, 70.0f}},
        std::pair{glm::vec2{-60.0f, 16.0f}, glm::vec2{0.0f, 16.0f}},
        std::pair{glm::vec2{0.0f, 16.0f}, glm::vec2{0.0f, 70.0f}},
        std::pair{glm::vec2{-60.0f, 0.0f}, glm::vec2{-60.0f, 16.0f}},
        std::pair{glm::vec2{0.0f, 70.0f}, glm::vec2{16.0f, 70.0f}}})
    layout.add(wallShape(a, b, 0.15f, 2.0f));

  layout.add(postShape({1.2f, 14.8f}, 0.2f, 1.5f));
  const auto corner =
      std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));

  for (const auto& [rig, vehicle] :
       std::vector<std::pair<std::string, VehicleModel>>{
           {"towing", towing()}, {"articulated", articulated()}})
    out.push_back({.goals = {{.pose = {{8.0f, 55.0f}, 0.5f * math::PI}}},
                   .kind = Kind::YardTowed,
                   .name = "corner past a post " + rig,
                   .shapes = corner,
                   .start = {{-40.0f, 8.0f}, 0.0f},
                   .vehicle = vehicle});

  return out;
}

/**
 * Turns at the ends of rows in a fenced area 90 by 60 m: rows along x 3 to
 * 6 m apart, a turning margin 8 to 14 m deep at each end, the rows not yet
 * covered barred, each turn kept to its margin and the rows beside it, no room
 * kept off the fence, searched at weight 1 and priced for its turn by the
 * radius's length alone (nonStraight 0.3 at power 1), as a game authors its
 * field turns: the quickest turn that fits, not the first found nor the
 * gentlest.
 * @return the scenarios
 */
std::vector<Scenario> rowEnds()
{
  const Rect area{{0.0f, 0.0f}, {90.0f, 60.0f}};
  Layout layout;
  const glm::vec2 lo = area.lo - 1.0f;
  const glm::vec2 hi = area.hi + 1.0f;
  layout.add(wallShape(lo, {hi.x, lo.y}, 0.15f, 1.4f));
  layout.add(wallShape({hi.x, lo.y}, hi, 0.15f, 1.4f));
  layout.add(wallShape(hi, {lo.x, hi.y}, 0.15f, 1.4f));
  layout.add(wallShape({lo.x, hi.y}, lo, 0.15f, 1.4f));
  layout.add(postShape({45.0f, 30.0f}, 0.4f, 3.0f));
  const auto world =
      std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
  const std::vector<std::pair<std::string, VehicleModel>> rigs{
      {"wide tool", wideTool()}, {"truck", truck()}, {"compact", compact()}};
  std::vector<Scenario> out;
  float y = 2.5f;

  for (int lane = 0; lane < 12; ++lane)
  {
    const float spacing = 3.0f + static_cast<float>(lane % 4);
    const float margin = 8.0f + 3.0f * static_cast<float>(lane % 3);
    // Working east, it turns at the east end.
    const bool east = lane % 2 == 0;
    const float end = east ? area.hi.x - margin : margin;
    const float fence = east ? hi.x : lo.x;
    const float into = east ? end - 10.0f : end + 10.0f;
    const auto& [rig, vehicle] =
        rigs[static_cast<std::size_t>(lane) % rigs.size()];
    out.push_back(
        {.barred = {{{margin, y + spacing + 2.0f},
                     {area.hi.x - margin, area.hi.y}}},
         .epsilon = 1.0f,
         .goals = {{.pose = {{end, y + spacing}, east ? math::PI : 0.0f}}},
         .keepIn = KeepIn{.hi = {std::max(fence, into), y + spacing + 8.0f},
                          .lo = {std::min(fence, into), y - 8.0f}},
         .kind = Kind::RowEnd,
         .name = "row end " + std::to_string(lane) + " " + rig,
         .nonStraight = 0.3f,
         .room = 0.0f,
         .shapes = world,
         .start = {{end, y}, east ? 0.0f : math::PI},
         .turnPower = 1.0f,
         .vehicle = vehicle});
    y += spacing;
  }

  return out;
}

} // namespace

Barred::Barred(std::vector<Rect> zones) : m_zones(std::move(zones)) {}

float Barred::factor(Pose2 pose, int) const
{
  for (const Rect& zone : m_zones)
    if (zone.contains(pose.position))
      return INF;

  return 1.0f;
}

void Barred::raster(glm::vec2 origin,
                    float cell,
                    int width,
                    int height,
                    int,
                    std::vector<float>& out) const
{
  out.assign(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 1.0f);

  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
    {
      const glm::vec2 lo = origin + glm::vec2(x, y) * cell;

      for (const Rect& zone : m_zones)
        if (zone.contains(lo) && zone.contains(lo + cell))
          out[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
              static_cast<std::size_t>(x)] = INF;
    }
}

VehicleModel articulated()
{
  VehicleModel v;
  v.accel = 0.8f;
  v.boxes = {{.back = -1.2f, .front = 4.6f, .half = 1.25f, .top = 3.8f}};
  v.mayReverse = false;
  v.minRadius = 10.0f;
  v.steerRate = 0.9f;
  v.topSpeed = 14.0f;
  v.wheelbase = 3.8f;
  Towed t;
  t.boxes = {{.back = -2.6f,
              .bottom = 0.4f,
              .front = 9.8f,
              .half = 1.25f,
              .top = 4.0f}};
  t.drawbar = 9.0f;
  t.hitchBehind = 0.3f;
  v.trailer = t;
  return v;
}

VehicleModel car()
{
  VehicleModel v;
  v.accel = 2.5f;
  v.boxes = {{.back = -0.95f, .front = 3.75f, .half = 0.92f, .top = 1.5f}};
  v.brake = 4.0f;
  v.minRadius = 5.2f;
  v.reverseSpeed = 3.0f;
  v.steerRate = 1.0f;
  v.topSpeed = 12.0f;
  v.wheelbase = 2.7f;
  return v;
}

VehicleModel compact()
{
  VehicleModel v;
  v.accel = 1.0f;
  v.boxes = {{.back = -0.4f, .front = 1.6f, .half = 0.6f, .top = 1.3f}};
  v.minRadius = 1.5f;
  v.reverseSpeed = 1.5f;
  v.steerRate = 1.5f;
  v.topSpeed = 4.0f;
  v.wheelbase = 1.2f;
  return v;
}

std::shared_ptr<const CostLayer> costOf(const Scenario& scenario)
{
  std::shared_ptr<const CostLayer> barred;

  if (!scenario.barred.empty())
    barred = std::make_shared<Barred>(scenario.barred);

  if (!scenario.keepIn)
    return barred;

  return std::make_shared<WindowCost>(std::move(barred),
                                      scenario.keepIn->frame,
                                      scenario.keepIn->lo,
                                      scenario.keepIn->hi);
}

std::vector<Scenario>
gateScenarios(const std::string& rig, const VehicleModel& vehicle, float side)
{
  float nose = 0.0f;
  float tail = 0.0f;

  for (const Box3& b : vehicle.boxes)
  {
    nose = std::max(nose, b.front);
    tail = std::max(tail, -b.back);
  }

  if (vehicle.trailer)
    tail = std::max(tail,
                    vehicle.trailer->hitchBehind + vehicle.trailer->drawbar -
                        std::min(boundsOf(vehicle.trailer->boxes).back, 0.0f));

  const float length = nose + tail;
  const float gap = 2.0f * (vehicle.halfWidth() + side);
  const float pen = std::max(30.0f, 3.0f * length + 10.0f);
  // Room before the wall to come round onto the gap's line with the whole
  // rig straight: a turn and the rig's length, and some.
  const float runUp = 2.0f * vehicle.minRadius + length + 5.0f;
  std::vector<Scenario> out;

  for (int degrees = 0; degrees <= 90; degrees += 5)
  {
    const float a = static_cast<float>(degrees) * math::PI / 180.0f;
    const Pose2 frame{{0.0f, 0.0f}, a};
    const auto at = [&](glm::vec2 local) { return toWorld(frame, local); };
    const float half = 0.5f * pen;
    // The pen: its wall in front at x = 0 with the gap in the middle, its
    // back wall at x = pen.
    Layout layout;

    for (const auto& [from, to] :
         {std::pair{glm::vec2{0.0f, -half}, glm::vec2{0.0f, -0.5f * gap}},
          std::pair{glm::vec2{0.0f, 0.5f * gap}, glm::vec2{0.0f, half}},
          std::pair{glm::vec2{0.0f, half}, glm::vec2{pen, half}},
          std::pair{glm::vec2{pen, half}, glm::vec2{pen, -half}},
          std::pair{glm::vec2{pen, -half}, glm::vec2{0.0f, -half}}})
      layout.add(wallShape(at(from), at(to), GATE_WALL_HALF, GATE_WALL_TOP));

    const auto world =
        std::make_shared<const std::vector<Shape>>(std::move(layout.shapes));
    const Pose2 goal{at({std::max(half, tail + nose + 3.0f), 0.0f}), a};

    for (const bool ahead : {true, false})
    {
      char name[128];
      std::snprintf(name,
                    sizeof(name),
                    "%s gap %.2f m at %d deg, from %s",
                    rig.c_str(),
                    gap,
                    degrees,
                    ahead ? "ahead" : "the side");
      out.push_back(
          {.gateSide = side,
           .goals = {{.pose = goal}},
           .kind = Kind::Gateway,
           .name = name,
           .shapes = world,
           .start = ahead ? Pose2{at({-runUp, 0.0f}), a}
                          : Pose2{at({-runUp, runUp}), a - 0.5f * math::PI},
           .vehicle = vehicle});
    }
  }

  return out;
}

const char* nameOf(Kind kind)
{
  switch (kind)
  {
  case Kind::OpenShort:
    return "open-short";
  case Kind::OpenLong:
    return "open-long";
  case Kind::Gateway:
    return "gateway";
  case Kind::YardUntowed:
    return "yard-untowed";
  case Kind::YardTowed:
    return "yard-towed";
  case Kind::RowEnd:
    return "row-end";
  }

  return "unknown";
}

std::vector<Scenario> scenarios()
{
  const std::shared_ptr<const std::vector<Shape>> theYard = yard();
  std::vector<Scenario> out;
  const auto append = [&](std::vector<Scenario> more)
  {
    out.insert(out.end(),
               std::make_move_iterator(more.begin()),
               std::make_move_iterator(more.end()));
  };
  append(openShort());
  append(openLong());
  append(gateways());
  append(yardUntowed(theYard));
  append(laneways());
  append(yardTowed(theYard));
  append(rowEnds());
  return out;
}

Target targetOf(Kind kind)
{
  switch (kind)
  {
  case Kind::OpenShort:
    return {.p50 = 1.0, .p95 = 3.0};
  case Kind::OpenLong:
    return {.p50 = 25.0, .p95 = 100.0};
  case Kind::Gateway:
    return {.p50 = 10.0, .p95 = 40.0};
  case Kind::YardUntowed:
    return {.p50 = 20.0, .p95 = 100.0};
  case Kind::YardTowed:
    return {.p50 = 40.0, .p95 = 150.0};
  case Kind::RowEnd:
    return {.p50 = 1.0, .p95 = 5.0};
  }

  return {};
}

VehicleModel towing()
{
  VehicleModel v = truck();
  Towed t;
  t.boxes = {{.back = -2.2f,
              .bottom = 0.3f,
              .front = 3.4f,
              .half = 1.24f,
              .top = 2.1f}};
  t.drawbar = 4.26f;
  t.hitchBehind = 1.0f;
  v.mayReverse = false;
  v.minRadius = 6.5f;
  v.trailer = t;
  return v;
}

VehicleModel truck()
{
  VehicleModel v;
  v.boxes = {{.back = -1.11f, .front = 3.87f, .half = 1.31f, .top = 3.0f}};
  v.minRadius = 4.61f;
  v.steerRate = 1.22f;
  v.topSpeed = 8.0f;
  v.wheelbase = 2.62f;
  return v;
}

VehicleModel wideTool()
{
  VehicleModel v = truck();
  v.boxes.push_back({.back = -4.5f,
                     .bottom = 0.2f,
                     .front = -1.0f,
                     .half = 1.9f,
                     .top = 1.5f});
  v.minRadius = 6.0f;
  return v;
}

} // namespace navBench
