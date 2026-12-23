#include "engine/runtime/navigation/vehicle/smoother.h"

#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/mat3x3.hpp>
#include <glm/glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Metres between the curvature knots the gradient pass moves, at most. */
constexpr float KNOT_SPACING = 1.0f;
/** Metres between the knots a stretch's clothoid transitions are laid on. */
constexpr float TRANSITION_SPACING = 0.25f;
/** Gradient steps the gradient pass takes. */
constexpr int GRADIENT_STEPS = 24;
/**
 * The most a gradient step changes a knot's curvature, as a share of full
 * lock.
 */
constexpr float STEP_SHARE = 0.04f;
/** Gauss-Newton steps that bring a run's end back onto its pose. */
constexpr int END_STEPS = 6;
/**
 * The fewest knot spaces a stretch is bent or eased over, however short, so
 * the closing has knots enough to bring it onto its end.
 */
constexpr std::size_t LEAST_KNOTS = 8;
/** The shortest straight a stretch is split on, in knot spaces. */
constexpr float SPLIT_SPACES = 4.0f;
/**
 * Rounds of closing a run onto its end and easing its steering back within
 * the wheel's rate that a fit or a transition settles in.
 */
constexpr int SETTLE_ROUNDS = 6;
/** Metres a run may end off its pose and still be taken. */
constexpr float CLOSE_METRES = 0.001f;
/** Radians a run may end off its pose's heading and still be taken. */
constexpr float CLOSE_RADIANS = 0.001f;
/** The gentleness term's weight: curvature squared, per metre. */
constexpr float GENTLE_WEIGHT = 0.5f;
/** The obstacle term's weight: the inflation cost, per metre. */
constexpr float INFLATION_WEIGHT = 1.0f;
/** Metres either way the inflation's slope is read over. */
constexpr float SLOPE_PROBE = 0.1f;
/**
 * Metres of clearance past the room kept at which a knot is far enough from
 * everything that the gradient pass never reads its inflation again.
 */
constexpr float FAR_SPARE = 0.5f;

/**
 * A stretch of a way in one gear, as the smoother bends it: the curvature at
 * evenly spaced knots, linear between them, from a pose to a pose. Where the
 * vehicle stands at an end (the way's start from a stand, a cusp), the wheel
 * may be turned standing, so the curvature there is free to move.
 */
struct Run
{
  /** Whether its first knot is free: it starts standing. */
  bool freeFrom = false;
  /** Whether its last knot is free: it ends standing at a cusp. */
  bool freeTo = false;
  /** Where it starts. */
  Pose2 from;
  /** Its gear. */
  int gear = 1;
  /** Metres between knots. */
  float h = 0.0f;
  /** The curvature at each knot. */
  std::vector<float> k;
  /** Where it must end. */
  Pose2 to;

  /**
   * The first knot the smoother may move.
   * @return its index
   */
  inline std::size_t firstFree() const { return freeFrom ? 0 : 1; }

  /**
   * One past the last knot the smoother may move.
   * @return its index
   */
  inline std::size_t endFree() const
  {
    return freeTo ? k.size() : k.size() - 1;
  }
};

/**
 * A run's segments: one from each knot to the next.
 * @param run the run
 * @param out given the segments, after what it holds
 */
void layRun(const Run& run, std::vector<Segment>& out)
{
  for (std::size_t i = 0; i + 1 < run.k.size(); ++i)
    out.push_back({run.gear, run.h, run.k[i], run.k[i + 1]});
}

/**
 * A run's knots' poses, by THE motion model's own step (advance()).
 * @param run the run
 * @param poses given each knot's pose
 */
void knotPoses(const Run& run, std::vector<Pose2>& poses)
{
  poses.assign(1, run.from);

  for (std::size_t i = 0; i + 1 < run.k.size(); ++i)
    poses.push_back(advance(
        poses.back(), {run.gear, run.h, run.k[i], run.k[i + 1]}, run.h));
}

/**
 * Brings a run's end back onto its pose by Gauss-Newton on its free knots,
 * bounded at full lock: a knot's curvature turns the rest of the run about
 * it, so the end's heading moves by the knot's share of the run (half a
 * space at an end knot, a whole one inside) and its place by that turn of
 * the arm from the knot to the end. A knot at full lock that a step would
 * push past it is held there and the step taken by the others (the active
 * set of bounded least squares).
 * @param run the run, its inner knots moved
 * @param most full lock, which no knot passes
 * @param poses scratch for the knots' poses
 */
void closeRun(Run& run, float most, std::vector<Pose2>& poses)
{
  const std::size_t m = run.k.size();
  const std::size_t lo = run.firstFree();
  const std::size_t hi = run.endFree();
  const float g = static_cast<float>(run.gear);
  std::vector<glm::vec3> rows(m, glm::vec3(0.0f));
  std::vector<char> held(m, 0);

  for (int step = 0; step < END_STEPS; ++step)
  {
    knotPoses(run, poses);
    const Pose2 end = poses.back();
    const glm::vec3 e{end.position - run.to.position,
                      math::wrapAngle(end.heading - run.to.heading)};

    if (glm::length(glm::vec2(e)) <= 0.1f * CLOSE_METRES &&
        std::abs(e.z) <= 0.1f * CLOSE_RADIANS)
      return;

    for (std::size_t j = lo; j < hi; ++j)
    {
      const glm::vec2 arm = end.position - poses[j].position;
      const float share = j == 0 || j + 1 == m ? 0.5f * run.h : run.h;
      rows[j] = {-g * share * arm.y, g * share * arm.x, g * share};
      held[j] = 0;
    }

    glm::vec3 lambda(0.0f);
    bool settled = false;

    while (!settled)
    {
      // J J^T of the end's x, y and heading by the knots still free.
      glm::mat3 jj(0.0f);

      for (std::size_t j = lo; j < hi; ++j)
        if (!held[j])
          jj += glm::outerProduct(rows[j], rows[j]);

      if (std::abs(glm::determinant(jj)) < 1e-9f)
        return;

      lambda = glm::inverse(jj) * e;
      settled = true;

      for (std::size_t j = lo; j < hi; ++j)
      {
        if (held[j])
          continue;

        const float k = run.k[j] - glm::dot(rows[j], lambda);

        if ((k > most && run.k[j] >= most - 1e-6f) ||
            (k < -most && run.k[j] <= -most + 1e-6f))
        {
          held[j] = 1;
          settled = false;
        }
      }
    }

    for (std::size_t j = lo; j < hi; ++j)
      if (!held[j])
        run.k[j] =
            std::clamp(run.k[j] - glm::dot(rows[j], lambda), -most, most);
  }
}

/**
 * Whether a run ends on its pose, to a millimetre and a milliradian.
 * @param run the run
 * @param poses scratch for the knots' poses
 * @return true when it does
 */
bool closed(const Run& run, std::vector<Pose2>& poses)
{
  knotPoses(run, poses);
  const Pose2 end = poses.back();
  return glm::length(end.position - run.to.position) <= CLOSE_METRES &&
         std::abs(math::wrapAngle(end.heading - run.to.heading)) <=
             CLOSE_RADIANS;
}

/**
 * Whether a run's steering is the rig's: never past full lock, and never
 * turned faster along it than the wheel turns at the speed it manoeuvres at.
 * @param run the run
 * @param most full lock
 * @param sigma the most curvature changes per metre
 * @return true when it is
 */
bool steerable(const Run& run, float most, float sigma)
{
  for (std::size_t i = 0; i < run.k.size(); ++i)
  {
    if (std::abs(run.k[i]) > most + 1e-4f)
      return false;

    if (i > 0 && std::abs(run.k[i] - run.k[i - 1]) > sigma * run.h + 1e-4f)
      return false;
  }

  return true;
}

/**
 * Whether segments in one gear are steerable as they are: curvature
 * continuous at every joint and turned no faster than `sigma` along each.
 * @param segs the segments
 * @param sigma the most curvature changes per metre
 * @return true when they are
 */
bool steerable(std::span<const Segment> segs, float sigma)
{
  for (std::size_t i = 0; i < segs.size(); ++i)
  {
    if (std::abs(segs[i].k1 - segs[i].k0) > sigma * segs[i].length + 1e-4f)
      return false;

    if (i > 0 && std::abs(segs[i].k0 - segs[i - 1].k1) > 1e-4f)
      return false;
  }

  return true;
}

/**
 * Eases a run's steering within the wheel's rate (Fraichard and Scheuer's
 * clothoid transitions): its curvature changed no faster than `sigma` per
 * metre, limited from each end and the two met halfway, so each jump becomes
 * a clothoid centred on it. Both limited runs keep the rate, so their mean
 * does, and it stays within full lock.
 * @param run the run, eased
 * @param sigma the most curvature changes per metre
 */
void easeRun(Run& run, float sigma)
{
  const float step = sigma * run.h;
  std::vector<float> ahead = run.k;
  std::vector<float> back = run.k;

  for (std::size_t i = 1; i < ahead.size(); ++i)
    ahead[i] = std::clamp(ahead[i], ahead[i - 1] - step, ahead[i - 1] + step);

  for (std::size_t i = back.size() - 1; i-- > 0;)
    back[i] = std::clamp(back[i], back[i + 1] - step, back[i + 1] + step);

  for (std::size_t i = 0; i < run.k.size(); ++i)
    run.k[i] = 0.5f * (ahead[i] + back[i]);
}

/**
 * Settles a run onto its end within the rig's steering, by alternating
 * projections: closed onto its end (closeRun()), and where that turns the
 * wheel faster than it turns, eased back within its rate (easeRun()) and
 * closed again, up to SETTLE_ROUNDS times.
 * @param run the run, settled
 * @param sigma the most curvature changes per metre
 * @param most full lock
 * @param poses scratch for the knots' poses
 */
void settle(Run& run, float sigma, float most, std::vector<Pose2>& poses)
{
  for (int round = 0; round < SETTLE_ROUNDS; ++round)
  {
    closeRun(run, most, poses);

    if (steerable(run, most, sigma))
      return;

    easeRun(run, sigma);
  }

  closeRun(run, most, poses);
}

/**
 * What driving a stretch as searched costs past its walk: standing to turn
 * the wheel at each jump in its curvature, braking to a stand and pulling
 * away again, as metres at turnSpeed, the way a cusp's stand is priced.
 * @param rig the rig
 * @param laid the stretch, in one gear
 * @return metres
 */
float standsOf(const RigCheck& rig, std::span<const Segment> laid)
{
  const VehicleModel& v = rig.request.vehicle;
  const float vm = std::max(rig.request.tunables.turnSpeed, 0.1f);
  const float stand = vm * (v.standSeconds(vm) + v.pullAwaySeconds(vm));
  float cost = 0.0f;

  for (std::size_t i = 1; i < laid.size(); ++i)
    if (std::abs(laid[i].k0 - laid[i - 1].k1) > 1e-4f)
      cost += stand;

  return cost;
}

/**
 * A run over a stretch of segments in one gear: knots at most `spacing`
 * apart and at least LEAST_KNOTS spaces, each at the stretch's own curvature
 * there.
 * @param laid the stretch
 * @param from where it starts
 * @param to where it ends
 * @param spacing the most metres between knots
 * @param freeFrom whether it starts standing (Run::freeFrom)
 * @param freeTo whether it ends standing at a cusp (Run::freeTo)
 * @return the run
 */
Run runOf(std::span<const Segment> laid,
          Pose2 from,
          Pose2 to,
          float spacing,
          bool freeFrom,
          bool freeTo)
{
  const float length = lengthOf(laid);
  const auto knots = std::max<std::size_t>(
      LEAST_KNOTS, static_cast<std::size_t>(std::ceil(length / spacing)));
  Run run{.freeFrom = freeFrom,
          .freeTo = freeTo,
          .from = from,
          .gear = laid.front().gear,
          .h = length / static_cast<float>(knots),
          .to = to};
  run.k.reserve(knots + 1);
  std::size_t si = 0;
  float segStart = 0.0f;

  for (std::size_t i = 0; i <= knots; ++i)
  {
    const float s = std::min(static_cast<float>(i) * run.h, length);

    while (si + 1 < laid.size() && s > segStart + laid[si].length)
      segStart += laid[si++].length;

    const Segment& seg = laid[si];
    const float t = seg.length > 0.0f
                        ? std::clamp((s - segStart) / seg.length, 0.0f, 1.0f)
                        : 0.0f;
    run.k.push_back(seg.k0 + (seg.k1 - seg.k0) * t);
  }

  run.k.front() = laid.front().k0;
  run.k.back() = laid.back().k1;
  return run;
}

/**
 * The gradient pass over a run (Dolgov et al.'s smoother, in the curvature a
 * driver steers by): its free knots moved down the gradient of the
 * smoothness of the steering, its gentleness (the bending energy, curvature
 * squared, so a bend relaxes wherever the end lets it) and, keeping room,
 * the inflation cost along it, each step brought back onto the run's end,
 * and settled at the last (settle()).
 * @param rig the rig
 * @param run the run, bent
 * @param hitch the trailer's angle where the run starts
 * @param sigma the most curvature changes per metre
 */
void bendRun(const RigCheck& rig, Run& run, float hitch, float sigma)
{
  const std::size_t m = run.k.size();
  const std::size_t lo = run.firstFree();
  const std::size_t hi = run.endFree();
  const float most = 1.0f / std::max(rig.minRadius, 0.01f);
  const float g = static_cast<float>(run.gear);
  const float room = rig.request.tunables.room;
  const bool roomy = room > 0.0f && rig.costs.costPenalty > 0.0f;
  const float weight = INFLATION_WEIGHT * rig.costs.costPenalty;
  std::vector<Pose2> poses;
  std::vector<float> grad(m, 0.0f);
  std::vector<float> hitches(m, hitch);
  std::vector<glm::vec2> pull(m, glm::vec2(0.0f));
  // Knots far from everything, whose inflation is never read again.
  std::vector<char> far(m, 0);

  for (int step = 0; step < GRADIENT_STEPS; ++step)
  {
    knotPoses(run, poses);
    std::fill(grad.begin(), grad.end(), 0.0f);

    // The smoothness, the squared change between knots, and the gentleness,
    // each knot standing for its share of the run.
    for (std::size_t i = lo; i < hi; ++i)
    {
      const float before = i > 0 ? run.k[i] - run.k[i - 1] : 0.0f;
      const float after = i + 1 < m ? run.k[i + 1] - run.k[i] : 0.0f;
      const float share = i == 0 || i + 1 == m ? 0.5f * run.h : run.h;
      grad[i] = 2.0f * (before - after) / run.h +
                2.0f * GENTLE_WEIGHT * run.k[i] * share;
    }

    // The inflation's slope at each knot, carried back to every knot before
    // it: a knot's curvature swings the rest of the run about it.
    if (roomy)
    {
      for (std::size_t i = 0; i + 1 < m; ++i)
        hitches[i + 1] = rig.hitchAfter(
            hitches[i], g * run.h, 0.5f * (run.k[i] + run.k[i + 1]));

      for (std::size_t i = 0; i < m; ++i)
      {
        pull[i] = glm::vec2(0.0f);

        if (far[i])
          continue;

        const Pose2 at = poses[i];

        if (rig.inflationAt(at, hitches[i]) <= 0.0f)
        {
          far[i] =
              step == 0 && rig.clearance(at, hitches[i]) > room + FAR_SPARE;
          continue;
        }

        const auto priced = [&](glm::vec2 d) {
          return rig.inflationAt({at.position + d, at.heading}, hitches[i]);
        };
        const glm::vec2 slope{
            priced({SLOPE_PROBE, 0.0f}) - priced({-SLOPE_PROBE, 0.0f}),
            priced({0.0f, SLOPE_PROBE}) - priced({0.0f, -SLOPE_PROBE})};
        pull[i] = weight * run.h * slope / (2.0f * SLOPE_PROBE);
      }

      float twist = 0.0f;
      glm::vec2 summed(0.0f);

      for (std::size_t j = m - 1; j-- > lo;)
      {
        const glm::vec2 p = poses[j + 1].position;
        twist += pull[j + 1].y * p.x - pull[j + 1].x * p.y;
        summed += pull[j + 1];
        const glm::vec2 q = poses[j].position;
        grad[j] += g * run.h * (twist - (summed.y * q.x - summed.x * q.y));
      }
    }

    float steepest = 0.0f;

    for (std::size_t i = lo; i < hi; ++i)
      steepest = std::max(steepest, std::abs(grad[i]));

    if (steepest <= 1e-6f)
      break;

    // Steps shrink as it goes, so it settles rather than rocks.
    const float rate = STEP_SHARE * most / steepest *
                       static_cast<float>(GRADIENT_STEPS - step) /
                       static_cast<float>(GRADIENT_STEPS);

    for (std::size_t i = lo; i < hi; ++i)
      run.k[i] = std::clamp(run.k[i] - rate * grad[i], -most, most);

    closeRun(run, most, poses);
  }

  settle(run, sigma, most, poses);
}

/**
 * A way laid out flat, its arcs and straights merged where one runs on into
 * the next alike (the prune before smoothing), each segment marked by whether
 * any of it is the search's own (Way::curves).
 * @param way the way
 * @param out given its segments
 * @param searched given, for each, whether a search built any of it
 */
void pruned(const Way& way,
            std::vector<Segment>& out,
            std::vector<uint8_t>& searched)
{
  for (std::size_t k = 0; k < way.links.size(); ++k)
  {
    const uint8_t built = k >= way.curves.size() || way.curves[k] == 0;

    for (const Segment& seg : way.links[k])
    {
      if (seg.length <= 0.0f)
        continue;

      const bool constant = std::abs(seg.k1 - seg.k0) <= 1e-6f;

      if (!out.empty() && constant && out.back().gear == seg.gear &&
          std::abs(out.back().k1 - out.back().k0) <= 1e-6f &&
          std::abs(out.back().k0 - seg.k0) <= 1e-6f)
      {
        out.back().length += seg.length;
        searched.back() |= built;
        continue;
      }

      out.push_back(seg);
      searched.push_back(built);
    }
  }
}

/**
 * Splits a stretch in the middle of the straight nearest its own middle, so
 * each part can be smoothed on its own. On a straight the wheel is straight
 * ahead, so the two parts still meet in curvature.
 * @param raw the way's segments, the straight made two when it's split
 * @param searched whether the search built each segment, split with it
 * @param first the stretch's first segment
 * @param end one past its last, given the first part's when it's split
 * @return false when it has no straight long enough
 */
bool split(std::vector<Segment>& raw,
           std::vector<uint8_t>& searched,
           std::size_t first,
           std::size_t& end)
{
  const float half =
      0.5f * lengthOf(std::span(raw.data() + first, end - first));
  float along = 0.0f;
  float nearest = half;
  std::size_t at = end;

  for (std::size_t i = first; i < end; ++i)
  {
    const Segment& seg = raw[i];
    const float off = std::abs(along + 0.5f * seg.length - half);
    along += seg.length;

    if (seg.k0 == 0.0f && seg.k1 == 0.0f &&
        seg.length >= SPLIT_SPACES * KNOT_SPACING && off < nearest)
    {
      nearest = off;
      at = i;
    }
  }

  // A stretch that is one straight has nothing to smooth.
  if (at == end || end - first == 1)
    return false;

  raw[at].length *= 0.5f;
  const auto next = static_cast<std::ptrdiff_t>(at);
  raw.insert(raw.begin() + next, Segment(raw[at]));
  searched.insert(searched.begin() + next, uint8_t(searched[at]));
  end = at + 1;
  return true;
}

} // namespace

std::vector<Segment> asSearched(const Way& way)
{
  std::vector<Segment> out;

  for (const std::vector<Segment>& link : way.links)
    out.insert(out.end(), link.begin(), link.end());

  return out;
}

std::vector<Segment>
smooth(const RigCheck& rig, const Way& way, const Goal* goal)
{
  // The curves the steering laid are continuous in curvature as they stand:
  // a way made only of them needs no smoothing.
  const bool built = std::any_of(way.curves.begin(),
                                 way.curves.end(),
                                 [](uint8_t curve) { return curve == 0; }) ||
                     way.curves.size() < way.links.size();

  if (!built || way.poses.empty() || way.hitch.empty())
    return asSearched(way);

  std::vector<Segment> raw;
  std::vector<uint8_t> searched;
  pruned(way, raw, searched);

  if (raw.empty())
    return asSearched(way);

  const Pose2 from = way.poses.front();
  const RigCheck::Walk start = rig.startWalk(from, way.hitch.front());

  // A way still getting out of a touch is kept as searched, as its way out
  // was judged step by step.
  if (start.escape > 0.0f)
    return asSearched(way);

  const float most = 1.0f / std::max(rig.minRadius, 0.01f);
  const float sigma = rig.request.vehicle.curvatureRate() /
                      std::max(rig.request.tunables.turnSpeed, 0.1f);
  // It sets off from a stand unless it's rolling the way it sets off.
  const float rolling = rig.request.startSpeed;
  const bool standsAtStart =
      rolling == 0.0f || (rolling > 0.0f) != (raw.front().gear > 0);
  std::vector<Segment> out;
  out.reserve(raw.size());
  std::vector<Pose2> poses;
  std::vector<Segment> tried;
  RigCheck::Walk w = start;
  Pose2 at = from;
  Pose2 rawAt = from;
  std::size_t first = 0;
  // Where the stretch ends, and before it the ends of those it was split off.
  std::vector<std::size_t> ends;

  while (first < raw.size())
  {
    if (ends.empty())
    {
      std::size_t next = first + 1;

      while (next < raw.size() && raw[next].gear == raw[first].gear)
        ++next;

      ends.push_back(next);
    }

    std::size_t end = ends.back();

    const std::span<const Segment> laid(raw.data() + first, end - first);
    const Pose2 to = endOf(rawAt, laid);
    RigCheck::Walk rawWalk = w;
    const bool rawClear = rig.walk(at, laid, true, rawWalk);
    const bool curves =
        std::none_of(searched.begin() + static_cast<std::ptrdiff_t>(first),
                     searched.begin() + static_cast<std::ptrdiff_t>(end),
                     [](uint8_t built) { return built != 0; });
    const bool rawSteerable = curves || steerable(laid, sigma);
    // At a cusp it stands and the wheel may be turned there; the way's own end
    // is kept as it comes in, and so is a straight it's split on.
    const bool freeFrom =
        first > 0 ? raw[first - 1].gear != raw[first].gear : standsAtStart;
    const bool freeTo = end < raw.size() && raw[end].gear != raw[first].gear;
    bool taken = false;

    // The fit, when the search built some of the stretch and it's long
    // enough to bend or has a jump to smooth; a stretch of the steering's
    // curves stays as laid. It's taken where it costs no more than driving
    // the stretch as searched, standing at each jump.
    if (!curves && (lengthOf(laid) >= 3.0f * KNOT_SPACING || !rawSteerable))
    {
      Run run = runOf(laid, at, to, KNOT_SPACING, freeFrom, freeTo);
      bendRun(rig, run, w.hitch, sigma);
      tried.clear();
      layRun(run, tried);
      RigCheck::Walk fit = w;
      const float asSearchedCost = rawWalk.cost + standsOf(rig, laid);

      if (closed(run, poses) && steerable(run, most, sigma) &&
          rig.walk(at, tried, true, fit) &&
          (!rawClear || fit.cost <= asSearchedCost + 1e-3f))
      {
        out.insert(out.end(), tried.begin(), tried.end());
        w = fit;
        taken = true;
      }
    }

    // Else clothoid transitions at its joints, where it has any to smooth.
    if (!taken && !rawSteerable)
    {
      Run run = runOf(laid, at, to, TRANSITION_SPACING, freeFrom, freeTo);
      easeRun(run, sigma);
      settle(run, sigma, most, poses);
      tried.clear();
      layRun(run, tried);
      RigCheck::Walk eased = w;

      if (closed(run, poses) && steerable(run, most, sigma) &&
          rig.walk(at, tried, true, eased))
      {
        out.insert(out.end(), tried.begin(), tried.end());
        w = eased;
        taken = true;
      }
    }

    // A stretch of curves laid on from where a stretch before it was bent to
    // end, a millimetre or a milliradian off where the search left it, is
    // closed back onto its own end, so the way still ends where it's asked.
    const bool drifted =
        glm::distance(at.position, rawAt.position) > 1e-4f ||
        std::abs(math::wrapAngle(at.heading - rawAt.heading)) > 1e-4f;

    if (!taken && curves && drifted)
    {
      Run run = runOf(laid, at, to, TRANSITION_SPACING, freeFrom, freeTo);
      settle(run, sigma, most, poses);
      tried.clear();
      layRun(run, tried);
      RigCheck::Walk closedWalk = w;

      if (closed(run, poses) && steerable(run, most, sigma) &&
          rig.walk(at, tried, true, closedWalk))
      {
        out.insert(out.end(), tried.begin(), tried.end());
        w = closedWalk;
        taken = true;
      }
    }

    // Else in two parts, so one tight place doesn't leave a long stretch as
    // searched.
    if (!taken && !rawSteerable && split(raw, searched, first, end))
    {
      for (std::size_t& later : ends)
        ++later;

      ends.push_back(end);
      continue;
    }

    // Else as searched: the speed profile stands the vehicle to turn its
    // wheel where it jumps.
    // A merged stretch walks in other steps than the search's, and THE
    // check's look over a step grows with it: where it touches, the way is
    // handed back in the search's own steps, which were clear.
    if (!taken)
    {
      if (!rawClear)
        return asSearched(way);

      out.insert(out.end(), laid.begin(), laid.end());
      w = rawWalk;
    }

    at = w.end;
    rawAt = to;
    first = end;
    ends.pop_back();
  }

  if (goal &&
      (!arrivesAsAsked(*goal, out, rig.length) || !goal->hitchOk(w.hitch)))
    return asSearched(way);

  return out;
}

} // namespace sfs::nav::vehicle
