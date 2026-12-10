#include "engine/runtime/navigation/vehicle/routeDump.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

using nlohmann::json;

/** The route dump's folder. */
struct DumpFolder
{
  /** Its name as SFS_ROUTE_DUMP gives it, for warnings. */
  std::string name;
  /** The folder. */
  std::filesystem::path path;
};

/**
 * A cost layer replayed from a dump routeJson() wrote: the factors and the
 * raster captured over a grid of cells, each cell's read for the whole cell,
 * and the layer's floor, capped at 1. Off the grid it's ordinary ground.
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
   */
  CapturedCost(glm::vec2 origin,
               float cell,
               int width,
               int height,
               std::vector<float> factors,
               std::vector<float> lows,
               float floor)
      : m_cell(cell), m_factors(std::move(factors)),
        m_floor(std::min(floor, 1.0f)), m_height(height),
        m_lows(std::move(lows)), m_origin(origin), m_width(width)
  {
  }

  float factor(Pose2 pose, int) const override
  {
    const glm::ivec2 c(glm::floor((pose.position - m_origin) / m_cell));

    if (c.x < 0 || c.y < 0 || c.x >= m_width || c.y >= m_height)
      return 1.0f;

    return m_factors[static_cast<std::size_t>(c.y) * m_width + c.x];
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

    // Some standard libraries throw making a path of a name that isn't in
    // the system's code page.
    try
    {
      DumpFolder out{.name = name, .path = std::filesystem::path(name)};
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
  return {{"cell", t.cell},
          {"checkStep", t.checkStep},
          {"exactStep", t.exactStep},
          {"gap", t.gap},
          {"goalShotEvery", t.goalShotEvery},
          {"headingBin", t.headingBin},
          {"heuristicCell", t.heuristicCell},
          {"hitchBin", t.hitchBin},
          {"improveNodes", t.improveNodes},
          {"openClear", t.openClear},
          {"room", t.room},
          {"roomCost", t.roomCost},
          {"roomStep", t.roomStep},
          {"searchWeight", t.searchWeight},
          {"turnSpeed", t.turnSpeed}};
}

/**
 * Tunables from JSON, as tunables() wrote them.
 * @param j the JSON
 * @return the tunables
 */
Tunables tunablesOf(const json& j)
{
  return {.cell = j.at("cell").get<float>(),
          .checkStep = j.at("checkStep").get<float>(),
          .exactStep = j.at("exactStep").get<float>(),
          .gap = j.at("gap").get<float>(),
          .goalShotEvery = j.at("goalShotEvery").get<float>(),
          .headingBin = j.at("headingBin").get<float>(),
          .heuristicCell = j.at("heuristicCell").get<float>(),
          .hitchBin = j.at("hitchBin").get<float>(),
          .improveNodes = j.at("improveNodes").get<uint32_t>(),
          .openClear = j.at("openClear").get<float>(),
          .room = j.at("room").get<float>(),
          .roomCost = j.at("roomCost").get<float>(),
          .roomStep = j.at("roomStep").get<float>(),
          .searchWeight = j.at("searchWeight").get<float>(),
          .turnSpeed = j.at("turnSpeed").get<float>()};
}

/**
 * A point as JSON.
 * @param v the point
 * @return [x, y]
 */
json vec(glm::vec2 v) { return json::array({v.x, v.y}); }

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
 * A vehicle as JSON.
 * @param v the vehicle
 * @return an object of its numbers, boxes, trailer and modes by name
 */
json vehicle(const VehicleModel& v)
{
  json out = {{"accel", v.accel},
              {"boxes", boxes(v.boxes)},
              {"brake", v.brake},
              {"lateralAccel", v.lateralAccel},
              {"mayReverse", v.mayReverse},
              {"minRadius", v.minRadius},
              {"modes", json::array()},
              {"reverseSpeed", v.reverseSpeed},
              {"shuttleSeconds", v.shuttleSeconds},
              {"steerRate", v.steerRate},
              {"topSpeed", v.topSpeed},
              {"wheelbase", v.wheelbase}};

  if (v.trailer)
    out["trailer"] = {{"box", box(v.trailer->box)},
                      {"drawbar", v.trailer->drawbar},
                      {"forwardLimit", v.trailer->forwardLimit},
                      {"hitchBehind", v.trailer->hitchBehind},
                      {"reverseLimit", v.trailer->reverseLimit}};

  for (const VehicleModel::Mode& m : v.modes)
    out["modes"].push_back({{"boxes", boxes(m.boxes)},
                            {"forwardOnly", m.forwardOnly},
                            {"minRadius", m.minRadius}});

  return out;
}

/**
 * A vehicle from JSON, as vehicle() wrote it.
 * @param j the JSON
 * @return the vehicle
 */
VehicleModel vehicleOf(const json& j)
{
  VehicleModel v;
  v.accel = j.at("accel");
  v.boxes = boxesOf(j.at("boxes"));
  v.brake = j.at("brake");
  v.lateralAccel = j.at("lateralAccel");
  v.mayReverse = j.at("mayReverse");
  v.minRadius = j.at("minRadius");
  v.reverseSpeed = j.at("reverseSpeed");
  v.shuttleSeconds = j.at("shuttleSeconds");
  v.steerRate = j.at("steerRate");
  v.topSpeed = j.at("topSpeed");
  v.wheelbase = j.at("wheelbase");

  if (j.contains("trailer"))
  {
    const json& t = j.at("trailer");
    v.trailer = Trailer{.box = boxOf(t.at("box")),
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
 * What a plan's world was as JSON, as routeJson() captures it: its solids'
 * outlines and its cost layer.
 * @param q the plan
 * @return an object of "solids" and, with a cost layer, "cost"
 */
json world(const PlanRequest& q)
{
  json solids = json::array();

  if (q.space)
    for (const SolidOutline& s : q.space->outlines())
      solids.push_back({{"bottom", s.bottom},
                        {"centre", vec(s.centre)},
                        {"circle", s.circle},
                        {"half", vec(s.half)},
                        {"id", s.id},
                        {"top", s.top},
                        {"yaw", s.yaw}});

  json out = {{"solids", std::move(solids)}};

  if (!q.cost)
    return out;

  // The cost layer over the area its first search covers, without the coarse
  // graph's way, at the heuristic's cells.
  const Rect wanted = searchArea(q, {}, q.margin);
  const Rect widest = searchBounds(q);
  const Rect area{
      glm::max(wanted.lo, widest.lo), glm::min(wanted.hi, widest.hi)};

  const float cell = std::max(q.tunables.heuristicCell, 0.1f);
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
  return out;
}

} // namespace

void dumpRoute(const PlanRequest& request, const PlanResult& result)
{
  const DumpFolder* folder = dumpFolder();

  if (!folder)
    return;

  static std::atomic<bool> broken{false};
  static std::atomic<int> written{0};

  if (broken.load(std::memory_order_relaxed))
    return;

  const int n = written.fetch_add(1);

  if (n >= ROUTE_DUMP_MOST)
  {
    if (n == ROUTE_DUMP_MOST)
      LOG_WARN("Navigation: the route dump stops at " +
               std::to_string(ROUTE_DUMP_MOST) + " plans a run");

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
    file << routeJson(request, &result)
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

nlohmann::json routeJson(const PlanRequest& request, const PlanResult* result)
{
  const PlanRequest& q = request;
  json goals = json::array();

  for (const Goal& g : q.goals)
    goals.push_back({{"arriveGear", g.arriveGear},
                     {"hitch", g.hitch ? json(*g.hitch) : json(nullptr)},
                     {"hitchTolerance", g.hitchTolerance},
                     {"pose", pose(g.pose)}});

  json corridor = json::array();

  for (const glm::vec2 p : q.corridor)
    corridor.push_back(vec(p));

  json startIn = json::array();

  if (q.startIn)
    for (const Space::Overlap& o : *q.startIn)
      startIn.push_back({{"depth", o.depth}, {"id", o.id}, {"part", o.part}});

  json out = {{"request",
               {{"budgetCap", q.budgetCap},
                {"corridor", std::move(corridor)},
                {"corridorFrom", q.corridorFrom},
                {"corridorWidth", q.corridorWidth},
                {"from", pose(q.from)},
                {"goalRegion", static_cast<bool>(q.goalTest)},
                {"goals", std::move(goals)},
                {"hitch", q.hitch},
                {"margin", q.margin},
                {"mode", q.mode},
                {"nodeBudget", q.nodeBudget},
                {"search", q.search},
                {"smooth", q.smooth},
                {"speedCap", number(q.speedCap)},
                {"startIn", std::move(startIn)},
                {"startSpeed", q.startSpeed},
                {"tunables", tunables(q.tunables)},
                {"vehicle", vehicle(q.vehicle)}}},
              {"world", world(q)}};

  if (result)
    out["result"] = {{"goal", result->goal},
                     {"nodes", result->stats.nodes},
                     {"seconds", result->seconds},
                     {"state", static_cast<int>(result->state)},
                     {"why", result->why}};

  return out;
}

std::optional<PlanRequest> routeRequest(const nlohmann::json& dump)
{
  try
  {
    const json& r = dump.at("request");
    const json& w = dump.at("world");

    if (r.at("goalRegion").get<bool>())
    {
      LOG_WARN("Navigation: a route dump with a goal region can't be "
               "replayed, as the region isn't captured");
      return std::nullopt;
    }

    PlanRequest q;
    q.budgetCap = r.at("budgetCap");

    for (const json& p : r.at("corridor"))
      q.corridor.push_back(vecOf(p));

    q.corridorFrom = r.at("corridorFrom");
    q.corridorWidth = r.at("corridorWidth");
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
    q.margin = r.at("margin");
    q.mode = r.at("mode");
    q.nodeBudget = r.at("nodeBudget");
    q.search = r.at("search");
    q.smooth = r.at("smooth");
    q.speedCap = numberOf(r.at("speedCap"));

    if (r.contains("startIn") && !r.at("startIn").empty())
    {
      std::vector<Space::Overlap> held;

      for (const json& o : r.at("startIn"))
        held.push_back({.depth = o.at("depth").get<float>(),
                        .id = o.at("id").get<uint64_t>(),
                        .part = o.at("part").get<uint32_t>()});

      q.startIn =
          std::make_shared<const std::vector<Space::Overlap>>(std::move(held));
    }

    q.startSpeed = r.at("startSpeed");
    q.tunables = tunablesOf(r.at("tunables"));
    q.vehicle = vehicleOf(r.at("vehicle"));
    std::vector<SolidOutline> solids;
    solids.reserve(w.at("solids").size());

    for (const json& s : w.at("solids"))
      solids.push_back({.bottom = s.at("bottom").get<float>(),
                        .centre = vecOf(s.at("centre")),
                        .circle = s.at("circle").get<bool>(),
                        .half = vecOf(s.at("half")),
                        .id = s.at("id").get<uint64_t>(),
                        .top = s.at("top").get<float>(),
                        .yaw = s.at("yaw").get<float>()});

    q.space = std::make_shared<BoxSpace>(std::move(solids));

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

    q.cost = std::make_shared<CapturedCost>(vecOf(c.at("origin")),
                                            cell,
                                            width,
                                            height,
                                            std::move(factors),
                                            std::move(lows),
                                            numberOf(c.at("floor")));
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
