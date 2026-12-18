#include "wayChecks.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/routeDump.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace wayChecks
{
namespace
{

/** Metres a witness may end from a goal and still reach it. */
constexpr float GOAL_REACH = 0.05f;
/** Radians a witness may end off a goal's heading and still reach it. */
constexpr float GOAL_TURN = 0.02f;
/** Radians a trailer's angle may pass its limit by, for rounding. */
constexpr float HITCH_ROUNDING = 1e-3f;
/** Seconds a price may differ by, at least, for rounding. */
constexpr float PRICE_ROUNDING = 0.01f;
/**
 * The budget cap the alternatives are planned with: more nodes than any
 * search holds within the checks' time limit, so none is left at a cap. Its
 * doubling stays within 32 bits.
 */
constexpr uint32_t UNCAPPED = 1u << 30;
/** A gate pen's wall, metres from its middle line to each face. */
constexpr float WALL_HALF = 0.1f;

/** A stretch of a way driven in one gear. */
struct Run
{
  /** Metres along the way where it ends. */
  float end = 0.0f;
  /** Its gear: 1 forward, -1 backing. */
  int gear = 1;
  /** Metres along the way where it starts. */
  float start = 0.0f;
  /** Radians it turns the vehicle by, signed. */
  float turn = 0.0f;
};

/** What the checks read of a rig as its request's mode has it. */
struct Limits
{
  /** Whether it may only go forward. */
  bool forwardOnly = false;
  /** Metres from its nose to its tail, trailer included. */
  float length = 0.0f;
  /** Its turning radius, metres. */
  float minRadius = 0.0f;
};

/**
 * A way's runs in one gear, in order.
 * @param segments the way
 * @return the runs
 */
std::vector<Run> runsOf(std::span<const Segment> segments)
{
  std::vector<Run> runs;
  float s = 0.0f;

  for (const Segment& seg : segments)
  {
    if (seg.length <= 0.0f)
      continue;

    if (runs.empty() || runs.back().gear != seg.gear)
      runs.push_back({.end = s, .gear = seg.gear, .start = s});

    Run& run = runs.back();
    run.turn +=
        static_cast<float>(seg.gear) * 0.5f * (seg.k0 + seg.k1) * seg.length;
    s += seg.length;
    run.end = s;
  }

  return runs;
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

/**
 * The rig as its request's mode has it: its turning radius, its length and
 * whether it may back up, as the planner's motions read them.
 * @param q the request
 * @return the limits
 */
Limits limitsOf(const PlanRequest& q)
{
  const Motions rig(q, false);
  return {.forwardOnly = rig.forwardOnly,
          .length = rig.length,
          .minRadius = rig.minRadius};
}

/**
 * The finding of a check, with where along the way it is.
 * @param check the check's id
 * @param verdict its verdict
 * @param detail what it found
 * @param way the way; null for none
 * @param at metres along it; below 0 for the way as a whole
 * @return the finding
 */
Finding findingOf(const char* check,
                  Verdict verdict,
                  std::string detail,
                  const VehiclePath* way = nullptr,
                  float at = -1.0f)
{
  Finding f{.at = at,
            .check = check,
            .detail = std::move(detail),
            .verdict = verdict};

  if (way && at >= 0.0f)
    f.pose = poseAt(*way, at);

  return f;
}

/**
 * Text with numbers put in, as std::snprintf does.
 * @param format the format
 * @param args what's put in
 * @return the text
 */
template <typename... Args>
std::string text(const char* format, Args... args)
{
  char out[512];
  std::snprintf(out, sizeof(out), format, args...);
  return out;
}

/**
 * The goal a way's end reaches, as a witness must: within GOAL_REACH and
 * GOAL_TURN of it, and arriving in the gear it asks.
 * @param q the request
 * @param segments the way
 * @param end where it ends
 * @return the goal's index; none when it reaches none
 */
std::optional<std::size_t>
goalReached(const PlanRequest& q, std::span<const Segment> segments, Pose2 end)
{
  const float run = limitsOf(q).length;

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
 * The same request with the rig's turning radius, in every mode, made
 * GENTLER times as wide.
 * @param q the request
 * @return the request
 */
PlanRequest gentlerOf(const PlanRequest& q)
{
  PlanRequest gentle = q;
  gentle.vehicle.minRadius *= GENTLER;

  for (VehicleMode& m : gentle.vehicle.modes)
    m.minRadius *= GENTLER;

  return gentle;
}

/**
 * Whether a check of a way needs a forward-only plan of its request: the way
 * backs up, the rig may, and a goal may be come to driving forward.
 * @param q the request
 * @param r the plan's result
 * @return true when it needs one
 */
bool needsForward(const PlanRequest& q, const PlanResult& r)
{
  if (r.state != PlanState::Found || backingOf(r.path.segments) <= 0.0f)
    return false;

  if (limitsOf(q).forwardOnly)
    return false;

  return q.goalTest ||
         std::any_of(q.goals.begin(),
                     q.goals.end(),
                     [](const Goal& g) { return g.arriveGear >= 0; });
}

/**
 * The same request with no budget cap, as the checks plan their
 * alternatives: found or Blocked, never left at a cap (only the
 * checks' time limit stops one).
 * @param q the request
 * @return the request
 */
PlanRequest uncapped(const PlanRequest& q)
{
  PlanRequest out = q;
  out.budgetCap = UNCAPPED;
  return out;
}

/**
 * A wall as a solid: from one point to another, WALL_HALF thick each side.
 * @param a one end
 * @param b the other end
 * @param id its solid's id
 * @return its outline
 */
SolidOutline wallOf(glm::vec2 a, glm::vec2 b, uint64_t id)
{
  const glm::vec2 d = b - a;
  return {.centre = 0.5f * (a + b),
          .half = {0.5f * glm::length(d), WALL_HALF},
          .id = id,
          .top = 3.0f,
          .yaw = std::atan2(d.y, d.x)};
}

} // namespace

Alternatives alternativesFor(const PlanRequest& q,
                             const PlanResult& r,
                             const Options& options,
                             const Alternatives& known)
{
  Alternatives out = known;

  if (!options.planAlternatives || r.state != PlanState::Found)
    return out;

  if (!out.forwardOnly && needsForward(q, r))
  {
    PlanRequest fq = uncapped(q);
    fq.vehicle.mayReverse = false;
    out.forwardOnly = planWithin(fq, options.planSeconds);
  }

  if (!out.gentler && wheelLockOutside(q, r.path))
    out.gentler = planWithin(uncapped(gentlerOf(q)), options.planSeconds);

  return out;
}

float backingOf(std::span<const Segment> segments)
{
  float m = 0.0f;

  for (const Segment& s : segments)
    if (s.gear < 0)
      m += s.length;

  return m;
}

Report checkWay(const PlanRequest& q,
                const PlanResult& r,
                std::span<const Witness> witnesses,
                const Options& options,
                const Alternatives& known)
{
  Report report;
  report.findings.push_back(proof(r));

  if (r.state != PlanState::Found)
    return report;

  const VehiclePath& way = r.path;
  report.alternatives = alternativesFor(q, r, options, known);
  report.findings.push_back(collision(q, way));
  report.findings.push_back(trailer(q, way));

  for (Finding& f : wheel(q, way, report.alternatives.gentler, options))
    report.findings.push_back(std::move(f));

  report.findings.push_back(
      reverse(q, r, report.alternatives.forwardOnly, options));
  std::vector<Witness> all(witnesses.begin(), witnesses.end());

  for (Witness& w : witnessesOf(report.alternatives))
    all.push_back(std::move(w));

  report.findings.push_back(optimal(q, r, all, options));
  return report;
}

Finding collision(const PlanRequest& q, const VehiclePath& way)
{
  if (way.empty())
    return findingOf("S-COL", Verdict::Pass, "no way to check");

  const std::vector<Segment> driven = drivenSteps(way);
  const std::optional<float> at =
      touchesAlong(q, way.start, way.startHitch, driven);

  if (!at)
    return findingOf("S-COL", Verdict::Pass, "clear");

  std::string what = "touches something";
  float hitch = way.startHitch;

  for (const PathPoint& p : way.points)
    if (p.s <= *at)
      hitch = p.hitch;

  if (const std::optional<Space::Hit> hit = touches(q, poseAt(way, *at), hitch))
    what = text("touches solid %llu at (%.2f, %.2f)",
                static_cast<unsigned long long>(hit->id),
                hit->point.x,
                hit->point.y);

  return findingOf(
      "S-COL", Verdict::Fail, what + text(" %.2f m along", *at), &way, *at);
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
    std::optional<Witness> recorded;

    if (const auto result = dump.find("result"); result != dump.end())
    {
      name += " (game: state " + std::to_string(result->value("state", -1)) +
              ", " + std::to_string(result->value("nodes", 0u)) + " nodes)";

      if (result->contains("segments") && result->contains("start"))
      {
        Witness w{.source = "recorded",
                  .startHitch = result->value("startHitch", 0.0f)};
        const nlohmann::json& start = result->at("start");
        w.start = {{start.at(0).get<float>(), start.at(1).get<float>()},
                   start.at(2).get<float>()};

        for (const nlohmann::json& s : result->at("segments"))
          w.segments.push_back({.gear = s.at(0).get<int>(),
                                .length = s.at(1).get<float>(),
                                .k0 = s.at(2).get<float>(),
                                .k1 = s.at(3).get<float>()});

        if (!w.segments.empty())
          recorded = std::move(w);
      }
    }

    out.push_back({.kind = set,
                   .name = std::move(name),
                   .q = std::move(*q),
                   .recorded = std::move(recorded)});
  }

  return out;
}

int cuspsOf(std::span<const Segment> segments)
{
  const std::size_t runs = runsOf(segments).size();
  return runs == 0 ? 0 : static_cast<int>(runs) - 1;
}

std::vector<Case>
gateCases(const std::string& kind, const VehicleModel& vehicle, float side)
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
                        std::min(vehicle.trailer->box.back, 0.0f));

  const float length = nose + tail;
  const float gap = 2.0f * (vehicle.halfWidth() + side);
  const float pen = std::max(30.0f, 3.0f * length + 10.0f);
  // Room before the wall to come round onto the gap's line with the whole
  // rig straight: a turn and the rig's length, and some.
  const float runUp = 2.0f * vehicle.minRadius + length + 5.0f;
  std::vector<Case> out;

  for (int degrees = 0; degrees <= 90; degrees += 5)
  {
    const float a = static_cast<float>(degrees) * PI / 180.0f;
    const Pose2 frame{{0.0f, 0.0f}, a};
    const auto at = [&](glm::vec2 local) { return toWorld(frame, local); };
    const float half = 0.5f * pen;
    // The pen: its wall in front at x = 0 with the gap in the middle, its
    // back wall at x = pen.
    const std::vector<SolidOutline> walls{
        wallOf(at({0.0f, -half}), at({0.0f, -0.5f * gap}), 1),
        wallOf(at({0.0f, 0.5f * gap}), at({0.0f, half}), 2),
        wallOf(at({0.0f, half}), at({pen, half}), 3),
        wallOf(at({pen, half}), at({pen, -half}), 4),
        wallOf(at({pen, -half}), at({0.0f, -half}), 5)};
    const auto space = std::make_shared<BoxSpace>(walls);
    const Pose2 goal{at({std::max(half, tail + nose + 3.0f), 0.0f}), a};

    for (const bool ahead : {true, false})
    {
      PlanRequest q;
      q.vehicle = vehicle;
      q.space = space;
      q.from = ahead ? Pose2{at({-runUp, 0.0f}), a}
                     : Pose2{at({-runUp, runUp}), a - 0.5f * PI};
      q.goals = {{.pose = goal}};
      out.push_back({.kind = kind,
                     .name = text("%s gap %.2f m at %d deg, from %s",
                                  kind.c_str(),
                                  gap,
                                  degrees,
                                  ahead ? "ahead" : "the side"),
                     .q = std::move(q)});
    }
  }

  return out;
}

Finding optimal(const PlanRequest& q,
                const PlanResult& r,
                std::span<const Witness> witnesses,
                const Options& options)
{
  if (r.state != PlanState::Found)
    return findingOf("S-OPT", Verdict::Pass, "no way to judge");

  const float found =
      priceOf(q, r.path.start, r.path.startHitch, r.path.segments, false);

  if (!std::isfinite(found))
    return findingOf(
        "S-OPT", Verdict::Fail, "the way's own price walk refuses it");

  int judged = 0;
  int unreached = 0;
  int refused = 0;
  const Witness* best = nullptr;
  float bestPrice = std::numeric_limits<float>::infinity();

  for (const Witness& w : witnesses)
  {
    if (glm::distance(w.start.position, q.from.position) > GOAL_REACH ||
        std::abs(sfs::math::wrapAngle(w.start.heading - q.from.heading)) >
            GOAL_TURN)
    {
      ++unreached;
      continue;
    }

    const VehiclePath path = sampled(q, w);
    const Pose2 end = path.end();
    const std::optional<std::size_t> goal = goalReached(q, w.segments, end);
    const bool inRegion = q.goalTest && q.goalTest(end);

    if (!goal && !inRegion)
    {
      ++unreached;
      continue;
    }

    if (goal &&
        !q.goals[*goal].hitchOk(path.points.empty() ? w.startHitch
                                                    : path.points.back().hitch))
    {
      ++unreached;
      continue;
    }

    const float price = priceOf(q, w.start, w.startHitch, w.segments, true);

    if (!std::isfinite(price) || collision(q, path).verdict == Verdict::Fail)
    {
      ++refused;
      continue;
    }

    ++judged;

    if (price < bestPrice)
    {
      bestPrice = price;
      best = &w;
    }
  }

  const std::string counts =
      text("%d witness(es) judged, %d not reaching the goal, %d not clear",
           judged,
           unreached,
           refused);

  if (!best)
    return findingOf("S-OPT", Verdict::Pass, counts);

  const float slack = std::max(PRICE_ROUNDING, 1e-3f * found);

  if (found > options.epsilon * bestPrice + slack)
    return findingOf("S-OPT",
                     Verdict::Fail,
                     text("the %s way prices %.2f s, the way found %.2f s "
                          "(%.1f%% dearer); ",
                          best->source.c_str(),
                          bestPrice,
                          found,
                          100.0f * (found / bestPrice - 1.0f)) +
                         counts);

  return findingOf(
      "S-OPT",
      Verdict::Pass,
      text(
          "the way found %.2f s, the best witness %.2f s; ", found, bestPrice) +
          counts);
}

PlanResult planWithin(PlanRequest q, double seconds)
{
  std::atomic<bool> cancel{false};
  std::mutex mutex;
  std::condition_variable woken;
  bool done = false;
  std::thread watch(
      [&]
      {
        std::unique_lock lock(mutex);

        if (!woken.wait_for(lock,
                            std::chrono::duration<double>(seconds),
                            [&] { return done; }))
          cancel.store(true, std::memory_order_relaxed);
      });
  q.cancel = &cancel;
  PlanResult r = planNow(q);

  {
    const std::lock_guard lock(mutex);
    done = true;
  }

  woken.notify_all();
  watch.join();
  return r;
}

Finding proof(const PlanResult& r)
{
  if (r.state == PlanState::Found)
    return findingOf("S-PROOF", Verdict::Pass, "found");

  if (r.state == PlanState::Blocked)
  {
    if (!r.why.starts_with("no way"))
      return findingOf(
          "S-PROOF", Verdict::Fail, "Blocked with no reason: " + r.why);

    if (r.blockers.empty())
      return findingOf(
          "S-PROOF", Verdict::Fail, "Blocked without what blocks it: " + r.why);

    return findingOf(
        "S-PROOF",
        Verdict::Pass,
        text("blocked by %zu solid(s): ", r.blockers.size()) + r.why);
  }

  if (r.why == "cancelled")
    return findingOf(
        "S-PROOF",
        Verdict::Unknown,
        text("stopped by the checks' time limit at %u nodes", r.stats.nodes));

  return findingOf(
      "S-PROOF",
      Verdict::Fail,
      text("neither found nor blocked after %u nodes: ", r.stats.nodes) +
          r.why);
}

Finding reverse(const PlanRequest& q,
                const PlanResult& r,
                const std::optional<PlanResult>& forwardOnly,
                const Options& options)
{
  if (r.state != PlanState::Found)
    return findingOf("S-REV", Verdict::Pass, "no way to judge");

  const float backing = backingOf(r.path.segments);

  if (backing <= 0.0f)
    return findingOf("S-REV", Verdict::Pass, "forward all the way");

  if (!needsForward(q, r))
    return findingOf(
        "S-REV", Verdict::Pass, "backing is asked for (the goal or the rig)");

  const std::vector<Run> runs = runsOf(r.path.segments);
  float first = 0.0f;

  for (const Run& run : runs)
    if (run.gear < 0)
    {
      first = run.start;
      break;
    }

  if (!forwardOnly)
    return findingOf("S-REV", Verdict::Unknown, "forward only not planned");

  const std::string way =
      text("%d change(s) of direction, %.1f m backing, %.2f s",
           cuspsOf(r.path.segments),
           backing,
           r.seconds);

  if (forwardOnly->state == PlanState::Blocked)
    return findingOf(
        "S-REV", Verdict::Pass, way + "; no way driven forward only");

  if (forwardOnly->state != PlanState::Found)
    return findingOf(
        "S-REV",
        Verdict::Unknown,
        way + "; forward only unsettled (" + forwardOnly->why + ")");

  const float slack = q.tunables.forwardSlack;
  const float worth = (1.0f + slack) * r.seconds;

  if (forwardOnly->seconds <= worth + options.sameSeconds)
    return findingOf("S-REV",
                     Verdict::Fail,
                     way + text(" where forward only takes %.2f s, within "
                                "%.0f%% of it",
                                forwardOnly->seconds,
                                100.0f * slack),
                     &r.path,
                     first);

  return findingOf("S-REV",
                   Verdict::Pass,
                   way + text("; forward only takes %.2f s, over %.0f%% more",
                              forwardOnly->seconds,
                              100.0f * slack));
}

VehiclePath sampled(const PlanRequest& q, const Witness& w)
{
  VehiclePath path;
  path.start = w.start;
  path.startHitch = w.startHitch;
  path.segments = w.segments;
  sample(path,
         q.tunables.sampleStep,
         q.vehicle.trailer ? &*q.vehicle.trailer : nullptr);
  profile(path, q.vehicle, q.speedCap);
  return path;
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

nlohmann::json toJson(const Witness& w)
{
  nlohmann::json segments = nlohmann::json::array();

  for (const Segment& s : w.segments)
    segments.push_back({s.gear, s.length, s.k0, s.k1});

  return {{"source", w.source},
          {"start", {w.start.position.x, w.start.position.y, w.start.heading}},
          {"startHitch", w.startHitch},
          {"segments", std::move(segments)}};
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

std::vector<Finding> wheel(const PlanRequest& q,
                           const VehiclePath& way,
                           const std::optional<PlanResult>& gentler,
                           const Options& options)
{
  std::vector<Finding> out;
  const float most = 1.0f / std::max(limitsOf(q).minRadius, 0.01f);
  const Segment* last = nullptr;
  float s = 0.0f;
  std::optional<Finding> jump;

  for (const Segment& seg : way.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    if (last && last->gear == seg.gear &&
        std::abs(last->k1 - seg.k0) > JUMP_SHARE * most)
    {
      jump = findingOf("S-WHEEL",
                       Verdict::Fail,
                       text("the curvature jumps from %.3f to %.3f 1/m (full "
                            "lock %.3f) %.2f m along",
                            last->k1,
                            seg.k0,
                            most,
                            s),
                       &way,
                       s);
      break;
    }

    last = &seg;
    s += seg.length;
  }

  out.push_back(jump.value_or(
      findingOf("S-WHEEL", Verdict::Pass, "the curvature is continuous")));
  const std::optional<float> lock = wheelLockOutside(q, way);

  if (!lock)
  {
    out.push_back(
        findingOf("S-WHEEL",
                  Verdict::Pass,
                  "full lock only turning round or in a manoeuvre, if at all"));
    return out;
  }

  const std::string where = text("full lock %.1f m along, not turning round "
                                 "nor in a manoeuvre",
                                 *lock);

  if (!gentler)
  {
    out.push_back(findingOf(
        "S-WHEEL", Verdict::Unknown, where + "; gentler not planned"));
    return out;
  }

  if (gentler->state == PlanState::Found &&
      gentler->seconds <= way.duration() + options.sameSeconds)
  {
    out.push_back(
        findingOf("S-WHEEL",
                  Verdict::Fail,
                  where + text(" where a turn %.2f times as wide takes %.2f "
                               "s against %.2f s",
                               GENTLER,
                               gentler->seconds,
                               way.duration()),
                  &way,
                  *lock));
    return out;
  }

  if (gentler->state == PlanState::Partial)
  {
    out.push_back(findingOf(
        "S-WHEEL",
        Verdict::Unknown,
        where + "; the gentler way unsettled (" + gentler->why + ")"));
    return out;
  }

  out.push_back(findingOf(
      "S-WHEEL",
      Verdict::Pass,
      where + (gentler->state == PlanState::Found
                   ? text("; a gentler turn takes %.2f s", gentler->seconds)
                   : std::string("; no gentler way"))));
  return out;
}

std::optional<float> wheelLockOutside(const PlanRequest& q,
                                      const VehiclePath& way)
{
  const Limits rig = limitsOf(q);
  const float most = 1.0f / std::max(rig.minRadius, 0.01f);
  const float near = 2.0f * rig.minRadius + rig.length;
  const std::vector<Run> runs = runsOf(way.segments);
  std::vector<float> cusps;

  for (std::size_t i = 1; i < runs.size(); ++i)
    cusps.push_back(runs[i].start);

  float s = 0.0f;
  std::size_t run = 0;

  for (const Segment& seg : way.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    while (run + 1 < runs.size() && s >= runs[run].end - 1e-4f)
      ++run;

    const float k0 = std::abs(seg.k0);
    const float k1 = std::abs(seg.k1);
    const float lockAt = LOCK_SHARE * most;

    if (std::max(k0, k1) >= lockAt && std::abs(runs[run].turn) < TURN_ROUND)
    {
      // Where along the segment the curvature first reaches full lock.
      const float into =
          k0 >= lockAt ? 0.0f : seg.length * (lockAt - k0) / (k1 - k0);
      const float at = s + into;
      const bool nearCusp =
          std::any_of(cusps.begin(),
                      cusps.end(),
                      [&](float c) { return std::abs(c - at) <= near; });

      if (!nearCusp)
        return at;
    }

    s += seg.length;
  }

  return std::nullopt;
}

std::vector<Witness> witnessesOf(const Alternatives& alternatives)
{
  std::vector<Witness> out;

  for (const auto& [source, plan] :
       {std::pair{"forward only", &alternatives.forwardOnly},
        std::pair{"gentler", &alternatives.gentler}})
    if (*plan && (*plan)->state == PlanState::Found)
      out.push_back({.source = source,
                     .segments = (*plan)->path.segments,
                     .startHitch = (*plan)->path.startHitch,
                     .start = (*plan)->path.start});

  return out;
}

} // namespace wayChecks
