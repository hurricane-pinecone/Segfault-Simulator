#include "engine/runtime/navigation/vehicle/smoother.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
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
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * Poses on from each pose every one of which a shortcut is tried to, past the
 * halvings of the way left: the turns of a first-found way are a few links
 * long, so a shortcut over one is never jumped over.
 */
constexpr std::size_t NEAR_LINKS = 16;
/** Words tried to each pose. */
constexpr int WORD_TRIES = 3;
/**
 * Radians a towing rig's trailer may come to a pose off the angle the search
 * had it at, for the way on from there to be the way it checked.
 */
constexpr float SAME_HITCH = 0.05f;

/** Metres between the curvature knots the gradient pass moves, at most. */
constexpr float KNOT_SPACING = 1.0f;
/** Gradient steps the gradient pass takes. */
constexpr int GRADIENT_STEPS = 24;
/**
 * The most a gradient step changes a knot's curvature, as a share of full
 * lock.
 */
constexpr float STEP_SHARE = 0.04f;
/** Gauss-Newton steps that bring a run's end back onto its pose. */
constexpr int END_STEPS = 3;
/** The gentleness term's weight: curvature squared, per metre. */
constexpr float GENTLE_WEIGHT = 0.5f;
/** The obstacle term's weight: the room's price, per metre. */
constexpr float ROOM_WEIGHT = 1.0f;
/** Metres either way the room's slope is read over. */
constexpr float ROOM_PROBE = 0.1f;

/**
 * A stretch of a way in one gear, as the gradient pass bends it: the
 * curvature at evenly spaced knots, linear between them, from a pose to a
 * pose. Its first and last knots stay as they are, so the steering is
 * continuous where it joins the rest of the way.
 */
struct Run
{
  /** Its gear. */
  int gear = 1;
  /** Metres between knots. */
  float h = 0.0f;
  /** The curvature at each knot. */
  std::vector<float> k;
  /** Where it starts. */
  Pose2 from;
  /** Where it must end. */
  Pose2 to;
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
 * Brings a run's end back onto its pose by Gauss-Newton on its inner knots:
 * a knot's curvature turns the rest of the run about it, so the end's
 * heading moves by the knot's share of the run and its place by that turn of
 * the arm from the knot to the end.
 * @param run the run, its inner knots moved
 * @param most full lock, which no knot passes
 * @param poses scratch for the knots' poses
 */
void closeRun(Run& run, float most, std::vector<Pose2>& poses)
{
  const std::size_t m = run.k.size();
  const float g = static_cast<float>(run.gear);

  for (int step = 0; step < END_STEPS; ++step)
  {
    knotPoses(run, poses);
    const Pose2 end = poses.back();
    const glm::vec3 e{end.position - run.to.position,
                      math::wrapAngle(end.heading - run.to.heading)};
    // J J^T of the end's x, y and heading by the inner knots, symmetric.
    float a[3][3] = {};

    for (std::size_t j = 1; j + 1 < m; ++j)
    {
      const glm::vec2 arm = end.position - poses[j].position;
      const glm::vec3 row{-g * run.h * arm.y, g * run.h * arm.x, g * run.h};

      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
          a[r][c] += row[r] * row[c];
    }

    const glm::mat3 jj{a[0][0],
                       a[1][0],
                       a[2][0],
                       a[0][1],
                       a[1][1],
                       a[2][1],
                       a[0][2],
                       a[1][2],
                       a[2][2]};

    if (std::abs(glm::determinant(jj)) < 1e-9f)
      return;

    const glm::vec3 lambda = glm::inverse(jj) * e;

    for (std::size_t j = 1; j + 1 < m; ++j)
    {
      const glm::vec2 arm = end.position - poses[j].position;
      const glm::vec3 row{-g * run.h * arm.y, g * run.h * arm.x, g * run.h};
      run.k[j] = std::clamp(run.k[j] - glm::dot(row, lambda), -most, most);
    }
  }
}

/**
 * The gradient pass over a run (Dolgov et al.'s smoother, in the curvature
 * a driver steers by): its inner knots moved down the gradient of the
 * smoothness of the steering, its gentleness and, keeping room, the room's
 * price along it, each step brought back onto the run's end.
 * @param rig the rig
 * @param run the run, bent
 * @param discs the rig's room discs, in its own frame
 */
void bendRun(const Motions& rig, Run& run, const std::vector<glm::vec2>& discs)
{
  const std::size_t m = run.k.size();
  const float most = rig.request.vehicle.maxCurvature();
  const float g = static_cast<float>(run.gear);
  const bool roomy = rig.room > 0.0f && !discs.empty();
  std::vector<Pose2> poses;
  std::vector<float> grad(m, 0.0f);
  std::vector<glm::vec2> pull(m, glm::vec2(0.0f));
  // The room's price at a point.
  const auto priced = [&](glm::vec2 at) { return rig.roomAround(at) - 1.0f; };

  for (int step = 0; step < GRADIENT_STEPS; ++step)
  {
    knotPoses(run, poses);
    std::fill(grad.begin(), grad.end(), 0.0f);

    for (std::size_t i = 1; i + 1 < m; ++i)
      grad[i] = 2.0f * ((run.k[i] - run.k[i - 1]) - (run.k[i + 1] - run.k[i])) /
                    run.h +
                2.0f * GENTLE_WEIGHT * run.k[i] * run.h;

    // The room's slope at each knot, carried back to every knot before it:
    // a knot's curvature swings the rest of the run about it.
    if (roomy)
    {
      for (std::size_t i = 0; i < m; ++i)
      {
        const glm::vec2 f = math::directionOf(poses[i].heading);
        const glm::vec2 l = math::leftOf(f);
        glm::vec2 slope(0.0f);

        for (const glm::vec2 d : discs)
        {
          const glm::vec2 at = poses[i].position + f * d.x + l * d.y;
          slope.x += priced(at + glm::vec2(ROOM_PROBE, 0.0f)) -
                     priced(at - glm::vec2(ROOM_PROBE, 0.0f));
          slope.y += priced(at + glm::vec2(0.0f, ROOM_PROBE)) -
                     priced(at - glm::vec2(0.0f, ROOM_PROBE));
        }

        pull[i] = ROOM_WEIGHT * run.h * slope / (2.0f * ROOM_PROBE);
      }

      float twist = 0.0f;
      glm::vec2 summed(0.0f);

      for (std::size_t j = m - 1; j-- > 1;)
      {
        const glm::vec2 p = poses[j + 1].position;
        twist += pull[j + 1].y * p.x - pull[j + 1].x * p.y;
        summed += pull[j + 1];
        const glm::vec2 q = poses[j].position;
        grad[j] += g * run.h * (twist - (summed.y * q.x - summed.x * q.y));
      }
    }

    float steepest = 0.0f;

    for (std::size_t i = 1; i + 1 < m; ++i)
      steepest = std::max(steepest, std::abs(grad[i]));

    if (steepest <= 1e-6f)
      break;

    // Steps shrink as it goes, so it settles rather than rocks.
    const float rate = STEP_SHARE * most / steepest *
                       static_cast<float>(GRADIENT_STEPS - step) /
                       static_cast<float>(GRADIENT_STEPS);

    for (std::size_t i = 1; i + 1 < m; ++i)
      run.k[i] = std::clamp(run.k[i] - rate * grad[i], -most, most);

    closeRun(run, most, poses);
  }
}

/**
 * The gradient pass after shortcutting: each stretch in one gear bent by
 * bendRun(), its cusps and ends kept where they are. The bent way is taken
 * only when THE walk finds it clear, it comes to the goal as asked, its
 * steering is within the rig's, and it's no dearer than the way it bends,
 * room and all, so it only ever trades needless full lock and tight passes
 * for a way as quick.
 * @param rig the rig
 * @param segs the shortcut way
 * @param from where it starts
 * @param start the walk where it starts
 * @param goal the goal; null when its gear and trailer's angle don't matter
 * @return the bent way, or the shortcut way
 */
std::vector<Segment> bent(const Motions& rig,
                          const std::vector<Segment>& segs,
                          Pose2 from,
                          const Motions::Walk& start,
                          const Goal* goal)
{
  const float checkStep = rig.request.tunables.checkStep;
  Motions::Walk was = start;

  // The shortcut way is clear: its price is all that's wanted of it.
  if (segs.empty() || start.escape > 0.0f ||
      !rig.walk(from, segs, checkStep, false, was))
    return segs;

  float sharpest = 0.0f;

  for (const Steering& level : rig.levels)
    sharpest = std::max(sharpest, level.sigma());

  std::vector<glm::vec2> discs;

  if (rig.room > 0.0f)
    rig.roomDiscs(false, discs);

  std::vector<Segment> out;
  Pose2 at = from;
  std::size_t first = 0;

  while (first < segs.size())
  {
    std::size_t end = first + 1;
    float length = segs[first].length;

    while (end < segs.size() && segs[end].gear == segs[first].gear)
      length += segs[end++].length;

    const std::span<const Segment> laid(segs.data() + first, end - first);
    const Pose2 to = endOf(at, laid);
    const auto knots =
        static_cast<std::size_t>(std::ceil(length / KNOT_SPACING));

    // A short run has nothing to bend.
    if (knots < 3)
    {
      out.insert(out.end(), laid.begin(), laid.end());
      at = to;
      first = end;
      continue;
    }

    Run run{.gear = segs[first].gear,
            .h = length / static_cast<float>(knots),
            .from = at,
            .to = to};
    // The run's own curvature at each knot, linear along each segment.
    std::size_t si = first;
    float segStart = 0.0f;

    for (std::size_t i = 0; i <= knots; ++i)
    {
      const float s = std::min(static_cast<float>(i) * run.h, length);

      while (si + 1 < end && s > segStart + segs[si].length)
        segStart += segs[si++].length;

      const Segment& seg = segs[si];
      const float t = seg.length > 0.0f
                          ? std::clamp((s - segStart) / seg.length, 0.0f, 1.0f)
                          : 0.0f;
      run.k.push_back(seg.k0 + (seg.k1 - seg.k0) * t);
    }

    run.k.front() = segs[first].k0;
    run.k.back() = segs[end - 1].k1;
    bendRun(rig, run, discs);
    std::vector<Pose2> poses;
    knotPoses(run, poses);
    bool steerable = arrives(poses.back(), to);

    for (std::size_t i = 0; steerable && i + 1 < run.k.size(); ++i)
      steerable = std::abs(run.k[i + 1] - run.k[i]) <= sharpest * run.h + 1e-4f;

    if (steerable)
      layRun(run, out);
    else
      out.insert(out.end(), laid.begin(), laid.end());

    at = to;
    first = end;
  }

  Motions::Walk w = start;

  if (!rig.walk(from, out, checkStep, true, w) || w.cost > was.cost + 1e-3f ||
      (goal &&
       (!arrivesAsAsked(*goal, out, rig.length) || !goal->hitchOk(w.hitch))))
    return segs;

  return out;
}

/**
 * A search's way as it searched it: its links one after another.
 * @param way the way
 * @return its segments
 */
std::vector<Segment> asSearched(const Way& way)
{
  std::vector<Segment> out;

  for (const std::vector<Segment>& link : way.links)
    out.insert(out.end(), link.begin(), link.end());

  return out;
}

/**
 * Whether the rest of a way, its links from a pose on, is still clear walked
 * on from another state than the search had there, as a shortcut's trailer
 * angle leaves it, and comes to the goal with its trailer as it asks.
 * @param rig the rig
 * @param way the way
 * @param from the pose its rest starts at
 * @param w the walk where it starts
 * @param goal the goal; null when its trailer's angle doesn't matter
 * @return true when the rest is clear
 */
bool restClear(const Motions& rig,
               const Way& way,
               std::size_t from,
               Motions::Walk w,
               const Goal* goal)
{
  for (std::size_t k = from; k < way.links.size(); ++k)
    if (!rig.walk(way.poses[k],
                  way.links[k],
                  rig.request.tunables.checkStep,
                  true,
                  w))
      return false;

  return !goal || goal->hitchOk(w.hitch);
}

} // namespace

std::vector<Segment> smooth(const Motions& rig, const Way& c, const Goal* goal)
{
  std::vector<Segment> out;
  const std::size_t n = c.poses.size();

  if (n < 2)
    return out;

  // Where the way drives forward, a shortcut that backs is taken only when
  // it's quicker by more than Tunables::forwardSlack, as a driver doesn't
  // back to save a moment.
  const float slack = 1.0f + std::max(rig.request.tunables.forwardSlack, 0.0f);
  const float checkStep = rig.request.tunables.checkStep;
  const bool towing = rig.request.vehicle.trailer.has_value();
  std::vector<std::size_t> backsBefore(n, 0);

  for (std::size_t k = 0; k + 1 < n; ++k)
    backsBefore[k + 1] = backsBefore[k] + (backs(c.links[k]) ? 1 : 0);

  std::size_t cur = 0;
  Motions::Walk state = rig.startWalk(c.poses[0], c.hitch[0]);
  std::vector<std::size_t> tries;
  Motions::WordList words;

  while (cur + 1 < n)
  {
    bool took = false;
    tries.clear();

    // The farthest first (Dolgov et al.'s shortcutting): the halvings of the
    // way left, then every pose within NEAR_LINKS.
    const std::size_t left = n - 1 - cur;

    for (std::size_t span = left; span > NEAR_LINKS; span /= 2)
      tries.push_back(cur + span);

    for (std::size_t span = std::min(left, NEAR_LINKS); span >= 2; --span)
      tries.push_back(cur + span);

    for (const std::size_t j : tries)
    {
      const float chain = c.g[j] - c.g[cur];
      int tried = 0;
      rig.wordsInto(c.poses[cur], c.poses[j], true, words);

      // Words come at every steering level, quickest first: a gentle curve
      // that's quicker than a turn at full lock is taken before it.
      for (std::size_t wi = 0; wi < words.size(); ++wi)
      {
        const std::span<const Segment> word = words.at(wi);

        if (rig.estimate(word) > chain + 1e-3f || tried++ >= WORD_TRIES)
          break;

        Motions::Walk w = state;
        w.cost = 0.0f;

        if (!rig.walk(c.poses[cur], word, checkStep, true, w) ||
            w.cost > chain + 1e-3f || !arrives(w.end, c.poses[j]))
          continue;

        if (backs(word) && backsBefore[j] == backsBefore[cur] &&
            w.cost * slack >= chain)
          continue;

        // The goal must be come to in the gear it asks for, which is the
        // last word's last gear.
        if (j == n - 1 && goal &&
            (!arrivesAsAsked(*goal, word, rig.length) ||
             !goal->hitchOk(w.hitch)))
          continue;

        // Towing, a trailer come to pose j at another angle than the search
        // had it there takes the shortcut only if the way on is still clear
        // from it.
        if (towing && j < n - 1 &&
            std::abs(math::wrapAngle(w.hitch - c.hitch[j])) > SAME_HITCH &&
            !restClear(rig, c, j, w, goal))
          continue;

        out.insert(out.end(), word.begin(), word.end());
        state = w;
        cur = j;
        took = true;
        break;
      }

      if (took)
        break;
    }

    if (took)
      continue;

    // With no shortcut, the way goes on as searched, one link on.
    const std::vector<Segment>& link = c.links[cur];
    Motions::Walk w = state;

    // The search's own link from its own state is clear, and so is one from
    // a trailer angle a shortcut changed, as that was walked on to the end.
    // Only less reach to get out of a touch than the search had there can
    // fail it: then the way is taken as searched, unsmoothed.
    if (!rig.walk(c.poses[cur], link, checkStep, true, w))
      return asSearched(c);

    out.insert(out.end(), link.begin(), link.end());
    state = w;
    ++cur;
  }

  // The links walked on from a shortcut's trailer angle must still leave it
  // at the angle the goal asks for.
  if (goal && !goal->hitchOk(state.hitch))
    return asSearched(c);

  return bent(
      rig, out, c.poses[0], rig.startWalk(c.poses[0], c.hitch[0]), goal);
}

} // namespace sfs::nav::vehicle
