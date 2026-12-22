#include "wayChecks.h"

#include "../behaviourChecks.h"
#include "../navBench.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace wayChecks
{
namespace
{

/** Metres a way may end from a goal and still reach it. */
constexpr float GOAL_REACH = 0.05f;
/** Radians a way may end off a goal's heading and still reach it. */
constexpr float GOAL_TURN = 0.02f;
/** Radians a trailer's angle may pass its limit by, for rounding. */
constexpr float HITCH_ROUNDING = 1e-3f;

/**
 * The goal a way's end reaches: within GOAL_REACH and GOAL_TURN of it, and
 * arriving in the gear it asks.
 * @param q the request
 * @param segments the way
 * @param end where it ends
 * @return the goal's index; none when it reaches none
 */
std::optional<std::size_t>
goalReached(const PlanRequest& q, std::span<const Segment> segments, Pose2 end)
{
  const float run = RigCheck(q).length;

  for (std::size_t i = 0; i < q.goals.size(); ++i)
  {
    const Goal& g = q.goals[i];

    if (glm::distance(g.pose.position, end.position) <= GOAL_REACH &&
        std::abs(sfs::math::wrapAngle(g.pose.heading - end.heading)) <=
            GOAL_TURN &&
        arrivesAsAsked(g, segments, run))
      return i;
  }

  return std::nullopt;
}

/**
 * The pose of a sampled way at some metres along it: its first point there
 * or past it.
 * @param way the way
 * @param s metres along it
 * @return the pose; the start for a way with no points
 */
Pose2 poseAt(const VehiclePath& way, float s)
{
  for (const PathPoint& p : way.points)
    if (p.s >= s - 1e-4f)
      return p.pose;

  return way.points.empty() ? way.start : way.points.back().pose;
}

} // namespace

float backingOf(std::span<const Segment> segments)
{
  float m = 0.0f;

  for (const Segment& s : segments)
    if (s.gear < 0)
      m += s.length;

  return m;
}

std::vector<Finding> checkWay(const PlanRequest& q, const PlanResult& r)
{
  if (r.state != PlanState::Found)
    return {};

  return {collision(q, r.path), trailer(q, r.path)};
}

Finding collision(const PlanRequest& q, const VehiclePath& way)
{
  // The oracle reads the request's world as a scenario's: every shape of its
  // costmap and its overlay, its vehicle's boxes those of the mode it's
  // planned in.
  auto shapes = std::make_shared<std::vector<Shape>>();

  if (q.map)
  {
    shapes->reserve(q.map->shapeCount());

    for (uint32_t i = 0; i < q.map->shapeCount(); ++i)
      shapes->push_back(q.map->shape(i));
  }

  if (q.overlay)
    shapes->insert(
        shapes->end(), q.overlay->shapes().begin(), q.overlay->shapes().end());

  const RigCheck rig(q);
  navBench::Scenario world;
  world.shapes = std::move(shapes);
  world.start = q.from;
  world.vehicle = q.vehicle;
  world.vehicle.boxes.assign(rig.boxes.begin(), rig.boxes.end());
  Finding f = navBench::checkTouch(world, way);
  f.check = "S-COL";
  return f;
}

std::vector<Case> corpus(const std::string& folder, int& refused, int& regions)
{
  std::vector<Case> out;
  refused = 0;
  regions = 0;
  std::vector<std::pair<long, std::filesystem::path>> files;

  for (const auto& file : std::filesystem::directory_iterator(folder))
  {
    const std::string stem = file.path().stem().string();

    if (file.path().extension() == ".json" && stem.starts_with("route-"))
      files.emplace_back(std::atol(stem.c_str() + 6), file.path());
  }

  std::sort(files.begin(), files.end());

  for (const auto& [number, path] : files)
  {
    std::ifstream in(path);
    const nlohmann::json dump = nlohmann::json::parse(in, nullptr, false);

    // A goal region is replayed from its answers, where they're captured.
    if (!dump.is_discarded() && dump.contains("request") &&
        dump["request"].value("goalRegion", false) &&
        !dump["request"].contains("goalAnswers"))
    {
      ++regions;
      continue;
    }

    std::optional<PlanRequest> q;

    if (!dump.is_discarded() && dump.contains("request"))
      q = routeRequest(dump);

    if (!q)
    {
      ++refused;
      continue;
    }

    float nearest = std::numeric_limits<float>::infinity();

    for (const Goal& g : q->goals)
      nearest =
          std::min(nearest, glm::distance(q->from.position, g.pose.position));

    const char* set = "trip";

    if (q->vehicle.trailer)
      set = "towing";
    else if (q->tunables.room <= 0.0f)
      set = "turn";
    else if (nearest < YARD_REACH)
      set = "yard";

    // Named with what the game's own plan came to, to set beside the replay's.
    std::string name = path.filename().string();

    if (const auto result = dump.find("result"); result != dump.end())
      name += " (game: state " + std::to_string(result->value("state", -1)) +
              ", " + std::to_string(result->value("nodes", 0u)) + " nodes)";

    out.push_back({.kind = set, .name = std::move(name), .q = std::move(*q)});
  }

  return out;
}

int cuspsOf(std::span<const Segment> segments)
{
  int cusps = 0;
  int gear = 0;

  for (const Segment& s : segments)
  {
    if (s.length <= 0.0f)
      continue;

    if (gear != 0 && s.gear != gear)
      ++cusps;

    gear = s.gear;
  }

  return cusps;
}

Finding findingOf(const char* check,
                  Verdict verdict,
                  std::string detail,
                  const VehiclePath* way,
                  float at)
{
  Finding f{.at = at,
            .check = check,
            .detail = std::move(detail),
            .verdict = verdict};

  if (way && at >= 0.0f)
    f.pose = poseAt(*way, at);

  return f;
}

std::vector<Case>
gateCases(const std::string& kind, const VehicleModel& vehicle, float side)
{
  std::vector<Case> out;
  const std::vector<Shape>* world = nullptr;
  std::shared_ptr<const CostmapSnapshot> map;

  for (const navBench::Scenario& s :
       navBench::gateScenarios(kind, vehicle, side))
  {
    // The two approaches at an angle share their pen.
    if (s.shapes.get() != world)
    {
      world = s.shapes.get();
      map = Costmap::build(*s.shapes);
    }

    PlanRequest q;
    q.vehicle = s.vehicle;
    q.map = map;
    q.from = s.start;
    q.goals = s.goals;
    out.push_back({.kind = kind, .name = s.name, .q = std::move(q)});
  }

  return out;
}

nlohmann::json toJson(const Finding& f)
{
  nlohmann::json out = {{"check", f.check},
                        {"verdict", verdictName(f.verdict)},
                        {"detail", f.detail}};

  if (f.at >= 0.0f)
  {
    out["at"] = f.at;
    out["pose"] = {f.pose.position.x, f.pose.position.y, f.pose.heading};
  }

  return out;
}

Finding trailer(const PlanRequest& q, const VehiclePath& way)
{
  if (!q.vehicle.trailer)
    return findingOf("S-HITCH", Verdict::Pass, "no trailer");

  const Towed& t = *q.vehicle.trailer;
  float most = 0.0f;

  for (const PathPoint& p : way.points)
  {
    const float limit = p.gear > 0 ? t.forwardLimit : t.reverseLimit;
    most = std::max(most, std::abs(p.hitch));

    if (std::abs(p.hitch) > limit + HITCH_ROUNDING)
      return findingOf("S-HITCH",
                       Verdict::Fail,
                       text("the trailer at %.1f deg %s, its limit %.1f deg",
                            p.hitch * 180.0f / PI,
                            p.gear > 0 ? "going forward" : "backing",
                            limit * 180.0f / PI),
                       &way,
                       p.s);
  }

  if (!way.points.empty())
  {
    const std::optional<std::size_t> goal =
        goalReached(q, way.segments, way.end());

    if (goal && !q.goals[*goal].hitchOk(way.points.back().hitch))
      return findingOf("S-HITCH",
                       Verdict::Fail,
                       text("the trailer ends at %.1f deg, the goal asks %.1f "
                            "+- %.1f deg",
                            way.points.back().hitch * 180.0f / PI,
                            *q.goals[*goal].hitch * 180.0f / PI,
                            q.goals[*goal].hitchTolerance * 180.0f / PI),
                       &way,
                       way.length());
  }

  return findingOf("S-HITCH",
                   Verdict::Pass,
                   text("the trailer at most %.1f deg", most * 180.0f / PI));
}

const char* verdictName(Verdict v)
{
  switch (v)
  {
  case Verdict::Pass:
    return "pass";
  case Verdict::Fail:
    return "fail";
  case Verdict::Unknown:
    return "unknown";
  }

  return "unknown";
}

} // namespace wayChecks
