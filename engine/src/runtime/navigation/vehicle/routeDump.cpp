#include "engine/runtime/navigation/vehicle/routeDump.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

using nlohmann::json;

/** The dumps a run writes at most, when SFS_ROUTE_DUMP_MOST doesn't say. */
constexpr int DEFAULT_DUMP_MOST = 500;
/** Turning radii round a plan's start and goals its cost layer is dumped over.
 */
constexpr float DUMP_ROOM_RADII = 4.0f;
/** The least metres round a plan's start and goals its cost layer is dumped
 * over. */
constexpr float DUMP_ROOM_LEAST = 20.0f;

/** The route dump's folder. */
struct DumpFolder
{
  /** The dumps a run writes at most: SFS_ROUTE_DUMP_MOST's. */
  int most = DEFAULT_DUMP_MOST;
  /** Its name as SFS_ROUTE_DUMP gives it, for warnings. */
  std::string name;
  /** The folder. */
  std::filesystem::path path;
};

/**
 * A goal region replayed from its captured answers: a pose it was asked
 * about answered as it was, any other refused.
 */
class CapturedGoals
{
public:
  /**
   * Sets the answers up.
   * @param answers each pose asked about, by its bits, and the answer
   */
  explicit CapturedGoals(
      std::map<std::tuple<float, float, float>, bool> answers)
      : m_answers(std::move(answers))
  {
  }

  /**
   * The answer for a pose.
   * @param pose the pose
   * @return its captured answer; false for one never asked about
   */
  bool operator()(Pose2 pose) const
  {
    const auto it =
        m_answers.find({pose.position.x, pose.position.y, pose.heading});
    return it != m_answers.end() && it->second;
  }

private:
  std::map<std::tuple<float, float, float>, bool> m_answers;
};

/**
 * A cost layer that answers as another does, recording the area it's read
 * over to a RouteReads.
 */
class RecordedCost : public CostLayer
{
public:
  /**
   * Wraps a layer.
   * @param inner the layer
   * @param reads where its reads are recorded
   */
  RecordedCost(std::shared_ptr<const CostLayer> inner,
               std::shared_ptr<RouteReads> reads)
      : m_inner(std::move(inner)), m_reads(std::move(reads))
  {
  }

  CostCells costCells() const override { return m_inner->costCells(); }

  float factor(Pose2 pose, int mode) const override
  {
    m_reads->read({pose.position, pose.position});
    return m_inner->factor(pose, mode);
  }

  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int mode,
                 std::span<float> out) const override
  {
    const CostCells at = m_inner->costCells();
    const glm::vec2 lo = at.origin + glm::vec2(first) * at.cell;
    m_reads->read({lo,
                   lo + at.cell * glm::vec2(static_cast<float>(width),
                                            static_cast<float>(height))});
    m_inner->fillCells(first, width, height, mode, out);
  }

  float floor() const override { return m_inner->floor(); }

  bool noWait(glm::vec2 point) const override { return m_inner->noWait(point); }

  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override
  {
    m_reads->read(
        {origin,
         origin + cell * glm::vec2(static_cast<float>(std::max(width, 0)),
                                   static_cast<float>(std::max(height, 0)))});
    m_inner->raster(origin, cell, width, height, mode, out);
  }

private:
  std::shared_ptr<const CostLayer> m_inner;
  std::shared_ptr<RouteReads> m_reads;
};

/** A cost layer's cells as a dump captured them. */
struct CapturedCells
{
  /** The cells' factors, row by row. */
  std::vector<float> factors;
  /** The first cell captured, in the layer's lattice. */
  glm::ivec2 first{0};
  /** Where the cells lie and what a footprint pays over them. */
  CostCells lattice;
  /** How many cells across and up were captured. */
  glm::ivec2 size{0};
};

/**
 * A cost layer replayed from a dump routeJson() wrote: the factors and the
 * raster captured over a grid of cells, each cell's read for the whole cell,
 * the layer's floor, capped at 1, and its own cells where it has them. Off
 * the grid, and off its captured cells, it's ordinary ground.
 */
class CapturedCost : public CostLayer
{
public:
  /**
   * Sets the layer up from what was captured.
   * @param origin the grid's lower corner
   * @param cell metres of a cell's side
   * @param width the grid's cells across
   * @param height the grid's cells up
   * @param factors each cell's factor, row by row
   * @param lows each cell's raster() lower bound, row by row
   * @param floor the layer's floor(), capped at 1 as ordinary ground's factor
   * @param cells the layer's own cells; none for a layer without them
   */
  CapturedCost(glm::vec2 origin,
               float cell,
               int width,
               int height,
               std::vector<float> factors,
               std::vector<float> lows,
               float floor,
               CapturedCells cells)
      : m_cell(cell), m_cells(std::move(cells)), m_factors(std::move(factors)),
        m_floor(std::min(floor, 1.0f)), m_height(height),
        m_lows(std::move(lows)), m_origin(origin), m_width(width)
  {
  }

  CostCells costCells() const override { return m_cells.lattice; }

  float factor(Pose2 pose, int) const override
  {
    const glm::ivec2 c(glm::floor((pose.position - m_origin) / m_cell));

    if (c.x < 0 || c.y < 0 || c.x >= m_width || c.y >= m_height)
      return 1.0f;

    return m_factors[static_cast<std::size_t>(c.y) * m_width + c.x];
  }

  void fillCells(glm::ivec2 first,
                 int width,
                 int height,
                 int,
                 std::span<float> out) const override
  {
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
      {
        const glm::ivec2 c = first + glm::ivec2(x, y) - m_cells.first;
        const bool off = c.x < 0 || c.y < 0 || c.x >= m_cells.size.x ||
                         c.y >= m_cells.size.y;
        out[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
            static_cast<std::size_t>(x)] =
            off ? 1.0f
                : m_cells.factors[static_cast<std::size_t>(c.y) *
                                      static_cast<std::size_t>(m_cells.size.x) +
                                  static_cast<std::size_t>(c.x)];
      }
  }

  float floor() const override { return m_floor; }

  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int,
              std::vector<float>& out) const override
  {
    out.assign(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
        m_floor);

    // Each cell asked for is bounded by the least of the captured cells it
    // overlaps, and by ordinary ground where it reaches off the grid.
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
      {
        const glm::vec2 lo = origin + cell * glm::vec2(static_cast<float>(x),
                                                       static_cast<float>(y));
        // A hair in from each side, so a cell asked for on the captured grid
        // overlaps its own cell only, whatever the rounding.
        const glm::ivec2 a(glm::floor((lo - m_origin) / m_cell + 1e-3f));
        const glm::ivec2 b(glm::ceil((lo + cell - m_origin) / m_cell - 1e-3f) -
                           1.0f);
        const bool off =
            a.x < 0 || a.y < 0 || b.x >= m_width || b.y >= m_height;
        float least = off ? 1.0f : std::numeric_limits<float>::infinity();

        for (int cy = std::max(a.y, 0); cy <= std::min(b.y, m_height - 1); ++cy)
          for (int cx = std::max(a.x, 0); cx <= std::min(b.x, m_width - 1);
               ++cx)
            least = std::min(
                least, m_lows[static_cast<std::size_t>(cy) * m_width + cx]);

        out[static_cast<std::size_t>(y) * width + x] = std::max(least, m_floor);
      }
  }

private:
  float m_cell = 1.0f;
  CapturedCells m_cells;
  std::vector<float> m_factors;
  float m_floor = 1.0f;
  int m_height = 0;
  std::vector<float> m_lows;
  glm::vec2 m_origin{0.0f};
  int m_width = 0;
};

/**
 * A box as JSON.
 * @param b the box
 * @return [back, front, half, shift, bottom, top]
 */
json box(const Box3& b)
{
  return json::array({b.back, b.front, b.half, b.shift, b.bottom, b.top});
}

/**
 * A box from JSON, as box() wrote it.
 * @param j the JSON
 * @return the box
 */
Box3 boxOf(const json& j)
{
  return {.back = j.at(0).get<float>(),
          .bottom = j.at(4).get<float>(),
          .front = j.at(1).get<float>(),
          .half = j.at(2).get<float>(),
          .shift = j.at(3).get<float>(),
          .top = j.at(5).get<float>()};
}

/**
 * Boxes as JSON.
 * @param bs the boxes
 * @return an array of box()es
 */
json boxes(const std::vector<Box3>& bs)
{
  json out = json::array();

  for (const Box3& b : bs)
    out.push_back(box(b));

  return out;
}

/**
 * Boxes from JSON, as boxes() wrote them.
 * @param j the JSON
 * @return the boxes
 */
std::vector<Box3> boxesOf(const json& j)
{
  std::vector<Box3> out;
  out.reserve(j.size());

  for (const json& b : j)
    out.push_back(boxOf(b));

  return out;
}

/**
 * Where the dumps go: SFS_ROUTE_DUMP's folder, read and made once. A folder
 * that can't be made, or whose name isn't a path on this system, is warned of
 * once and dumps nothing.
 * @return the folder; null for no dumps
 */
const DumpFolder* dumpFolder()
{
  static const std::optional<DumpFolder> folder =
      []() -> std::optional<DumpFolder>
  {
    const char* name = debugFeatures::environment("SFS_ROUTE_DUMP");

    if (!name || !*name)
      return std::nullopt;

    int most = DEFAULT_DUMP_MOST;

    if (const char* given = debugFeatures::environment("SFS_ROUTE_DUMP_MOST");
        given && *given)
    {
      char* end = nullptr;
      const long read = std::strtol(given, &end, 10);

      if (end == given || *end != '\0' || read < 0 ||
          read > std::numeric_limits<int>::max())
        LOG_WARN(
            std::string("Navigation: SFS_ROUTE_DUMP_MOST isn't a count: ") +
            given + "; the route dump stops at " +
            std::to_string(DEFAULT_DUMP_MOST));
      else
        most = static_cast<int>(read);
    }

    // Some standard libraries throw making a path of a name that isn't in
    // the system's code page.
    try
    {
      DumpFolder out{
          .most = most, .name = name, .path = std::filesystem::path(name)};
      std::error_code error;
      std::filesystem::create_directories(out.path, error);

      if (error)
      {
        LOG_WARN("Navigation: the route dump can't make " + out.name + ": " +
                 error.message() + "; nothing is dumped");
        return std::nullopt;
      }

      return out;
    }
    catch (const std::exception& e)
    {
      LOG_WARN(std::string("Navigation: the route dump can't make ") + name +
               ": " + e.what() + "; nothing is dumped");
    }
    catch (...)
    {
      LOG_WARN(std::string("Navigation: the route dump can't make ") + name +
               "; nothing is dumped");
    }

    return std::nullopt;
  }();
  return folder ? &*folder : nullptr;
}

/**
 * A float that may be infinite as JSON, which has no infinity.
 * @param v the float
 * @return it, or null for infinity
 */
json number(float v) { return std::isfinite(v) ? json(v) : json(nullptr); }

/**
 * A float from JSON, as number() wrote it.
 * @param j the JSON
 * @return the float; infinity for null
 */
float numberOf(const json& j)
{
  return j.is_null() ? std::numeric_limits<float>::infinity() : j.get<float>();
}

/**
 * A pose as JSON.
 * @param p the pose
 * @return [x, y, heading]
 */
json pose(Pose2 p)
{
  return json::array({p.position.x, p.position.y, p.heading});
}

/**
 * A pose from JSON, as pose() wrote it.
 * @param j the JSON
 * @return the pose
 */
Pose2 poseOf(const json& j)
{
  return {{j.at(0).get<float>(), j.at(1).get<float>()}, j.at(2).get<float>()};
}

/**
 * Tunables as JSON.
 * @param t the tunables
 * @return an object of them by name
 */
json tunables(const Tunables& t)
{
  return {{"areaBudget", t.areaBudget},
          {"areaSpans", t.areaSpans},
          {"cell", t.cell},
          {"costPenalty", t.costPenalty},
          {"costScaling", t.costScaling},
          {"epsilon", t.epsilon},
          {"goalShotEvery", t.goalShotEvery},
          {"headingBin", t.headingBin},
          {"heuristicCell", t.heuristicCell},
          {"hitchBin", t.hitchBin},
          {"longTrip", t.longTrip},
          {"nonStraight", t.nonStraight},
          {"room", t.room},
          {"sampleStep", t.sampleStep},
          {"shotBound", t.shotBound},
          {"shotEveryLeast", t.shotEveryLeast},
          {"shotReach", t.shotReach},
          {"turnPower", t.turnPower},
          {"turnSpeed", t.turnSpeed}};
}

/**
 * Tunables from JSON, as tunables() wrote them. One written before a tunable
 * was added has that tunable's default, and one no longer planned by is
 * passed over.
 * @param j the JSON
 * @return the tunables
 */
Tunables tunablesOf(const json& j)
{
  const Tunables d;
  return {.areaBudget = j.value("areaBudget", d.areaBudget),
          .areaSpans = j.value("areaSpans", d.areaSpans),
          .cell = j.value("cell", d.cell),
          .costPenalty = j.value("costPenalty", d.costPenalty),
          .costScaling = j.value("costScaling", d.costScaling),
          .epsilon = j.value("epsilon", d.epsilon),
          .goalShotEvery = j.value("goalShotEvery", d.goalShotEvery),
          .headingBin = j.value("headingBin", d.headingBin),
          .heuristicCell = j.value("heuristicCell", d.heuristicCell),
          .hitchBin = j.value("hitchBin", d.hitchBin),
          .longTrip = j.value("longTrip", d.longTrip),
          .nonStraight = j.value("nonStraight", d.nonStraight),
          .room = j.value("room", d.room),
          .sampleStep = j.value("sampleStep", d.sampleStep),
          .shotBound = j.value("shotBound", d.shotBound),
          .shotEveryLeast = j.value("shotEveryLeast", d.shotEveryLeast),
          .shotReach = j.value("shotReach", d.shotReach),
          .turnPower = j.value("turnPower", d.turnPower),
          .turnSpeed = j.value("turnSpeed", d.turnSpeed)};
}

/**
 * A shape as JSON.
 * @param s the shape
 * @return an object of its kind, place, sizes, turn, height band and owner
 */
json shape(const Shape& s)
{
  return {
      {"bottom", s.bottom},
      {"centre", json::array({s.centre.x, s.centre.y, s.centre.z})},
      {"entity", s.entity},
      {"half", json::array({s.half.x, s.half.y, s.half.z})},
      {"kind", static_cast<int>(s.kind)},
      {"part", s.part},
      {"rotation",
       json::array({s.rotation.w, s.rotation.x, s.rotation.y, s.rotation.z})},
      {"top", s.top}};
}

/**
 * A shape from JSON, as shape() wrote it.
 * @param j the JSON
 * @return the shape
 */
Shape shapeOf(const json& j)
{
  const json& c = j.at("centre");
  const json& h = j.at("half");
  const json& r = j.at("rotation");
  return {.bottom = j.at("bottom").get<float>(),
          .centre = {c.at(0).get<float>(),
                     c.at(1).get<float>(),
                     c.at(2).get<float>()},
          .entity = j.at("entity").get<uint64_t>(),
          .half = {h.at(0).get<float>(),
                   h.at(1).get<float>(),
                   h.at(2).get<float>()},
          .kind = static_cast<ShapeKind>(j.at("kind").get<int>()),
          .part = j.at("part").get<uint32_t>(),
          .rotation = glm::quat(r.at(0).get<float>(),
                                r.at(1).get<float>(),
                                r.at(2).get<float>(),
                                r.at(3).get<float>()),
          .top = j.at("top").get<float>()};
}

/**
 * A point from JSON, as vec() wrote it.
 * @param j the JSON
 * @return the point
 */
glm::vec2 vecOf(const json& j)
{
  return {j.at(0).get<float>(), j.at(1).get<float>()};
}

/**
 * A solid's outline from a dump written before shapes were, as the shape
 * it stood for: an upright box turned to its yaw, or a round collider as an
 * upright capsule of its radius, its middle line as tall as its band less
 * its ends. A round collider shorter than it is wide becomes a sphere-ended
 * capsule as tall as it is wide, which reaches past its old band.
 * @param j the outline's JSON
 * @return the shape
 */
Shape outlineShapeOf(const json& j)
{
  const float bottom = j.at("bottom").get<float>();
  const float top = j.at("top").get<float>();
  const glm::vec2 centre = vecOf(j.at("centre"));
  const glm::vec2 half = vecOf(j.at("half"));
  const float yaw = j.at("yaw").get<float>();
  Shape s{.bottom = bottom,
          .centre = {centre.x, centre.y, 0.5f * (bottom + top)},
          .entity = j.at("id").get<uint64_t>(),
          .half = {half.x, half.y, 0.5f * (top - bottom)},
          .top = top};

  if (!j.at("circle").get<bool>())
  {
    s.rotation =
        glm::quat(std::cos(0.5f * yaw), 0.0f, 0.0f, std::sin(0.5f * yaw));
    return s;
  }

  // Upright: a capsule's middle line is along its own z, which stays the
  // world's.
  s.kind = ShapeKind::Capsule;
  s.half = {half.x, half.x, std::max(0.5f * (top - bottom) - half.x, 0.0f)};
  return s;
}

/**
 * A point as JSON.
 * @param v the point
 * @return [x, y]
 */
json vec(glm::vec2 v) { return json::array({v.x, v.y}); }

/**
 * A vehicle as JSON.
 * @param v the vehicle
 * @return an object of its numbers, boxes, trailer and modes by name
 */
json vehicle(const VehicleModel& v)
{
  json out = {{"accel", v.accel},
              {"boxes", boxes(v.boxes)},
              {"brake", v.brake},
              {"cuspPenalty", v.cuspPenalty},
              {"lateralAccel", v.lateralAccel},
              {"mayReverse", v.mayReverse},
              {"minRadius", v.minRadius},
              {"modes", json::array()},
              {"reversePenalty", v.reversePenalty},
              {"reverseSpeed", v.reverseSpeed},
              {"shuttleSeconds", v.shuttleSeconds},
              {"steerRate", v.steerRate},
              {"topSpeed", v.topSpeed},
              {"wheelbase", v.wheelbase}};

  if (v.wheels)
    out["wheels"] = {{"back", v.wheels->back},
                     {"front", v.wheels->front},
                     {"half", v.wheels->half}};

  if (v.trailer)
    out["trailer"] = {{"boxes", boxes(v.trailer->boxes)},
                      {"drawbar", v.trailer->drawbar},
                      {"forwardLimit", v.trailer->forwardLimit},
                      {"hitchBehind", v.trailer->hitchBehind},
                      {"reverseLimit", v.trailer->reverseLimit}};

  for (const VehicleMode& m : v.modes)
    out["modes"].push_back({{"boxes", boxes(m.boxes)},
                            {"forwardOnly", m.forwardOnly},
                            {"minRadius", m.minRadius}});

  return out;
}

/**
 * A vehicle from JSON, as vehicle() wrote it. One written before a field was
 * added has that field's default.
 * @param j the JSON
 * @return the vehicle
 */
VehicleModel vehicleOf(const json& j)
{
  VehicleModel v;
  v.accel = j.at("accel");
  v.boxes = boxesOf(j.at("boxes"));
  v.brake = j.at("brake");
  v.cuspPenalty = j.value("cuspPenalty", v.cuspPenalty);
  v.lateralAccel = j.at("lateralAccel");
  v.mayReverse = j.at("mayReverse");
  v.minRadius = j.at("minRadius");
  v.reversePenalty = j.value("reversePenalty", v.reversePenalty);
  v.reverseSpeed = j.at("reverseSpeed");
  v.shuttleSeconds = j.at("shuttleSeconds");
  v.steerRate = j.at("steerRate");
  v.topSpeed = j.at("topSpeed");
  v.wheelbase = j.at("wheelbase");

  if (j.contains("wheels"))
  {
    const json& w = j.at("wheels");
    v.wheels = VehicleComponent::WheelSpan{.back = w.at("back").get<float>(),
                                           .front = w.at("front").get<float>(),
                                           .half = w.at("half").get<float>()};
  }

  if (j.contains("trailer"))
  {
    const json& t = j.at("trailer");
    v.trailer = Towed{.boxes = t.contains("boxes")
                                   ? boxesOf(t.at("boxes"))
                                   : std::vector<Box3>{boxOf(t.at("box"))},
                      .drawbar = t.at("drawbar").get<float>(),
                      .forwardLimit = t.at("forwardLimit").get<float>(),
                      .hitchBehind = t.at("hitchBehind").get<float>(),
                      .reverseLimit = t.at("reverseLimit").get<float>()};
  }

  for (const json& m : j.at("modes"))
    v.modes.push_back({.boxes = boxesOf(m.at("boxes")),
                       .forwardOnly = m.at("forwardOnly").get<bool>(),
                       .minRadius = m.at("minRadius").get<float>()});

  return v;
}

/**
 * What a plan's world was as JSON, as routeJson() captures it: its
 * costmap's shapes and its overlay's, and its cost layer.
 * @param q the plan
 * @param reads what the plan read; null for none
 * @return an object of "shapes" and, with a cost layer, "cost"
 */
json world(const PlanRequest& q, const RouteReads* reads)
{
  json shapes = json::array();

  if (q.map)
    for (uint32_t i = 0; i < q.map->shapeCount(); ++i)
      shapes.push_back(shape(q.map->shape(i)));

  if (q.overlay)
    for (const Shape& s : q.overlay->shapes())
      shapes.push_back(shape(s));

  json out = {{"shapes", std::move(shapes)}};

  if (!q.cost)
    return out;

  // The cost layer at the heuristic's cells, over the turning room round its
  // start and goals and the whole area the plan read it over, a cell more all
  // round.
  const float cell = std::max(q.tunables.heuristicCell, 0.1f);
  const float room =
      std::max(DUMP_ROOM_RADII * q.vehicle.minRadius, DUMP_ROOM_LEAST);
  Rect area{q.from.position - room, q.from.position + room};

  for (const Goal& g : q.goals)
  {
    area.lo = glm::min(area.lo, g.pose.position - room);
    area.hi = glm::max(area.hi, g.pose.position + room);
  }

  if (const std::optional<Rect> read = reads ? reads->costArea() : std::nullopt)
  {
    area.lo = glm::min(area.lo, read->lo - cell);
    area.hi = glm::max(area.hi, read->hi + cell);
  }

  // On the lattice of cells from the origin, so a layer's edges on it are
  // captured where they are.
  area.lo = glm::floor(area.lo / cell) * cell;
  area.hi = glm::ceil(area.hi / cell) * cell;

  const int width =
      std::max(1, static_cast<int>(std::ceil((area.hi.x - area.lo.x) / cell)));
  const int height =
      std::max(1, static_cast<int>(std::ceil((area.hi.y - area.lo.y) / cell)));
  json factors = json::array();

  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
    {
      const glm::vec2 at =
          area.lo + cell * glm::vec2(static_cast<float>(x) + 0.5f,
                                     static_cast<float>(y) + 0.5f);
      factors.push_back(number(q.cost->factor({at, 0.0f}, q.mode)));
    }

  std::vector<float> lows;
  q.cost->raster(area.lo, cell, width, height, q.mode, lows);
  json raster = json::array();

  for (const float low : lows)
    raster.push_back(number(low));

  out["cost"] = {{"cell", cell},
                 {"factors", std::move(factors)},
                 {"floor", number(q.cost->floor())},
                 {"height", height},
                 {"origin", vec(area.lo)},
                 {"raster", std::move(raster)},
                 {"width", width}};
  const CostCells lattice = q.cost->costCells();

  if (lattice.cell <= 0.0f)
    return out;

  // The layer's own cells over the same area.
  const glm::ivec2 first(glm::floor((area.lo - lattice.origin) / lattice.cell));
  const glm::ivec2 last(glm::floor((area.hi - lattice.origin) / lattice.cell));
  const glm::ivec2 size = glm::max(last - first + 1, glm::ivec2(0));
  std::vector<float> filled(
      static_cast<std::size_t>(size.x) * static_cast<std::size_t>(size.y),
      1.0f);
  q.cost->fillCells(first, size.x, size.y, q.mode, filled);
  json cellFactors = json::array();

  for (const float f : filled)
    cellFactors.push_back(number(f));

  out["cost"]["cells"] = {{"barring", lattice.barring},
                          {"cell", lattice.cell},
                          {"escape", lattice.escape},
                          {"factors", std::move(cellFactors)},
                          {"first", json::array({first.x, first.y})},
                          {"least", number(lattice.least)},
                          {"origin", vec(lattice.origin)},
                          {"overhang", lattice.overhang},
                          {"size", json::array({size.x, size.y})}};
  return out;
}

} // namespace

void RouteReads::answer(Pose2 pose, bool accepted)
{
  const std::lock_guard lock(m_mutex);
  m_answers.insert_or_assign(
      {pose.position.x, pose.position.y, pose.heading}, accepted);
}

std::map<std::tuple<float, float, float>, bool> RouteReads::answers() const
{
  const std::lock_guard lock(m_mutex);
  return m_answers;
}

std::optional<Rect> RouteReads::costArea() const
{
  const std::lock_guard lock(m_mutex);
  return m_costArea;
}

void RouteReads::read(Rect area)
{
  const std::lock_guard lock(m_mutex);

  if (!m_costArea)
  {
    m_costArea = area;
    return;
  }

  m_costArea->lo = glm::min(m_costArea->lo, area.lo);
  m_costArea->hi = glm::max(m_costArea->hi, area.hi);
}

std::shared_ptr<RouteReads> captureReads(const PlanRequest& request,
                                         PlanRequest& out)
{
  if (!dumpFolder())
    return nullptr;

  auto reads = std::make_shared<RouteReads>();
  out = request;

  if (request.goalTest)
    out.goalTest = [test = request.goalTest, reads](Pose2 pose)
    {
      const bool accepted = test(pose);
      reads->answer(pose, accepted);
      return accepted;
    };

  if (request.cost)
    out.cost = std::make_shared<RecordedCost>(request.cost, reads);

  return reads;
}

void dumpRoute(const PlanRequest& request,
               const PlanResult& result,
               const RouteReads* reads)
{
  const DumpFolder* folder = dumpFolder();

  if (!folder)
    return;

  static std::atomic<bool> broken{false};
  static std::atomic<int> written{0};

  if (broken.load(std::memory_order_relaxed))
    return;

  const int n = written.fetch_add(1);

  if (n >= folder->most)
  {
    if (n == folder->most)
      LOG_WARN("Navigation: the route dump stops at " +
               std::to_string(folder->most) +
               " plans a run, as SFS_ROUTE_DUMP_MOST says");

    return;
  }

  const std::string name = "route-" + std::to_string(n) + ".json";

  // Nothing a dump throws reaches the plan: a dump that can't be laid out is
  // skipped, and a folder that can't be written to ends the dumps.
  try
  {
    std::ofstream file(folder->path / name);

    if (!file)
    {
      if (!broken.exchange(true))
        LOG_WARN("Navigation: the route dump can't write " + name + " in " +
                 folder->name + "; nothing more is dumped");

      return;
    }

    // A string that isn't UTF-8, such as a solid's name in a why, is written
    // with replacement characters.
    file << routeJson(request, &result, reads)
                .dump(1, ' ', false, json::error_handler_t::replace);
  }
  catch (const json::exception& e)
  {
    LOG_WARN("Navigation: the route dump can't write " + name + ": " +
             e.what());
  }
  catch (const std::exception& e)
  {
    if (!broken.exchange(true))
      LOG_WARN("Navigation: the route dump can't write " + name + " in " +
               folder->name + ": " + e.what() + "; nothing more is dumped");
  }
  catch (...)
  {
    if (!broken.exchange(true))
      LOG_WARN("Navigation: the route dump can't write " + name + " in " +
               folder->name + "; nothing more is dumped");
  }
}

nlohmann::json routeJson(const PlanRequest& request,
                         const PlanResult* result,
                         const RouteReads* reads)
{
  const PlanRequest& q = request;
  json goals = json::array();

  for (const Goal& g : q.goals)
    goals.push_back({{"arriveGear", g.arriveGear},
                     {"hitch", g.hitch ? json(*g.hitch) : json(nullptr)},
                     {"hitchTolerance", g.hitchTolerance},
                     {"pose", pose(g.pose)}});

  json startIn = json::array();

  if (q.startIn)
    for (const Overlap& o : *q.startIn)
      startIn.push_back({{"depth", o.depth},
                         {"id", o.id},
                         {"part", o.part},
                         {"point", vec(o.point)}});

  json out = {{"request",
               {{"budgetCap", q.budgetCap},
                {"from", pose(q.from)},
                {"goalRegion", static_cast<bool>(q.goalTest)},
                {"goals", std::move(goals)},
                {"hitch", q.hitch},
                {"mode", q.mode},
                {"nodeBudget", q.nodeBudget},
                {"overhangs", q.overhangs},
                {"search", q.search},
                {"smooth", q.smooth},
                {"speedCap", number(q.speedCap)},
                {"startIn", std::move(startIn)},
                {"startSpeed", q.startSpeed},
                {"tunables", tunables(q.tunables)},
                {"vehicle", vehicle(q.vehicle)},
                {"within",
                 q.within ? json::array({vec(q.within->lo), vec(q.within->hi)})
                          : json()}}},
              {"world", world(q, reads)}};

  // A goal region's answers, each [x, y, heading, accepted].
  if (q.goalTest && reads)
  {
    json answers = json::array();

    for (const auto& [at, accepted] : reads->answers())
      answers.push_back(json::array(
          {std::get<0>(at), std::get<1>(at), std::get<2>(at), accepted}));

    out["request"]["goalAnswers"] = std::move(answers);
  }

  if (!result)
    return out;

  out["result"] = {{"goal", result->goal},
                   {"nodes", result->stats.nodes},
                   {"cost", number(result->cost)},
                   {"seconds", result->seconds},
                   {"state", static_cast<int>(result->state)},
                   {"why", result->why}};

  // The way it took, each segment [gear, length, k0, k1], to check as it is
  // and to set beside a replay's.
  if (!result->path.segments.empty())
  {
    json segments = json::array();

    for (const Segment& s : result->path.segments)
      segments.push_back(json::array({s.gear, s.length, s.k0, s.k1}));

    out["result"]["segments"] = std::move(segments);
    out["result"]["start"] = pose(result->path.start);
    out["result"]["startHitch"] = result->path.startHitch;
  }

  return out;
}

std::optional<PlanRequest> routeRequest(const nlohmann::json& dump)
{
  try
  {
    const json& r = dump.at("request");
    const json& w = dump.at("world");

    PlanRequest q;

    if (r.at("goalRegion").get<bool>())
    {
      if (!r.contains("goalAnswers"))
      {
        LOG_WARN("Navigation: a route dump with a goal region can't be "
                 "replayed, as the region's answers aren't captured");
        return std::nullopt;
      }

      std::map<std::tuple<float, float, float>, bool> answers;

      for (const json& a : r.at("goalAnswers"))
        answers.emplace(std::tuple{a.at(0).get<float>(),
                                   a.at(1).get<float>(),
                                   a.at(2).get<float>()},
                        a.at(3).get<bool>());

      q.goalTest = CapturedGoals(std::move(answers));
    }

    q.budgetCap = r.at("budgetCap");

    q.from = poseOf(r.at("from"));

    for (const json& g : r.at("goals"))
    {
      Goal goal{.arriveGear = g.at("arriveGear").get<int>(),
                .hitchTolerance = g.at("hitchTolerance").get<float>(),
                .pose = poseOf(g.at("pose"))};

      if (!g.at("hitch").is_null())
        goal.hitch = g.at("hitch").get<float>();

      q.goals.push_back(goal);
    }

    q.hitch = r.at("hitch");
    q.mode = r.at("mode");
    q.nodeBudget = r.at("nodeBudget");
    q.overhangs = r.value("overhangs", uint64_t{0});
    q.search = r.at("search");
    q.smooth = r.at("smooth");
    q.speedCap = numberOf(r.at("speedCap"));

    if (r.contains("within") && !r.at("within").is_null())
      q.within = Rect{vecOf(r.at("within").at(0)), vecOf(r.at("within").at(1))};

    if (r.contains("startIn") && !r.at("startIn").empty())
    {
      std::vector<Overlap> held;

      for (const json& o : r.at("startIn"))
        held.push_back({.depth = o.at("depth").get<float>(),
                        .id = o.at("id").get<uint64_t>(),
                        .part = o.at("part").get<uint32_t>(),
                        .point = o.contains("point") ? vecOf(o.at("point"))
                                                     : glm::vec2(0.0f)});

      q.startIn = std::make_shared<const std::vector<Overlap>>(std::move(held));
    }

    q.startSpeed = r.at("startSpeed");
    q.tunables = tunablesOf(r.at("tunables"));
    q.vehicle = vehicleOf(r.at("vehicle"));
    std::vector<Shape> shapes;

    if (w.contains("shapes"))
    {
      shapes.reserve(w.at("shapes").size());

      for (const json& j : w.at("shapes"))
        shapes.push_back(shapeOf(j));
    }
    else
    {
      shapes.reserve(w.at("solids").size());

      for (const json& j : w.at("solids"))
        shapes.push_back(outlineShapeOf(j));
    }

    q.map = Costmap::build(std::move(shapes));

    if (!w.contains("cost"))
      return q;

    const json& c = w.at("cost");
    std::vector<float> factors;
    std::vector<float> lows;
    factors.reserve(c.at("factors").size());
    lows.reserve(c.at("raster").size());

    for (const json& f : c.at("factors"))
      factors.push_back(numberOf(f));

    for (const json& f : c.at("raster"))
      lows.push_back(numberOf(f));

    const float cell = c.at("cell").get<float>();
    const int width = c.at("width").get<int>();
    const int height = c.at("height").get<int>();
    const std::size_t cells = static_cast<std::size_t>(std::max(width, 0)) *
                              static_cast<std::size_t>(std::max(height, 0));

    if (!std::isfinite(cell) || cell <= 0.0f || factors.size() != cells ||
        lows.size() != cells)
    {
      LOG_WARN("Navigation: a route dump's cost layer doesn't fill its grid, "
               "so it can't be replayed");
      return std::nullopt;
    }

    CapturedCells captured;

    if (c.contains("cells"))
    {
      const json& l = c.at("cells");
      captured.lattice = {.barring = l.at("barring").get<bool>(),
                          .cell = l.at("cell").get<float>(),
                          .escape = l.at("escape").get<float>(),
                          .least = numberOf(l.at("least")),
                          .origin = vecOf(l.at("origin")),
                          .overhang = l.at("overhang").get<float>()};
      captured.first = {
          l.at("first").at(0).get<int>(), l.at("first").at(1).get<int>()};
      captured.size = {
          l.at("size").at(0).get<int>(), l.at("size").at(1).get<int>()};
      captured.factors.reserve(l.at("factors").size());

      for (const json& f : l.at("factors"))
        captured.factors.push_back(numberOf(f));

      if (!(captured.lattice.cell > 0.0f) ||
          captured.factors.size() !=
              static_cast<std::size_t>(captured.size.x) *
                  static_cast<std::size_t>(captured.size.y))
      {
        LOG_WARN("Navigation: a route dump's cost cells don't fill their "
                 "grid, so it can't be replayed");
        return std::nullopt;
      }
    }

    q.cost = std::make_shared<CapturedCost>(vecOf(c.at("origin")),
                                            cell,
                                            width,
                                            height,
                                            std::move(factors),
                                            std::move(lows),
                                            numberOf(c.at("floor")),
                                            std::move(captured));
    return q;
  }
  catch (const json::exception& e)
  {
    LOG_WARN(std::string("Navigation: a route dump can't be read: ") +
             e.what());
    return std::nullopt;
  }
}

} // namespace sfs::nav::vehicle
