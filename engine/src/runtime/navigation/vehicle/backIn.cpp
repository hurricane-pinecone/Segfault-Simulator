#include "backIn.h"

#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace sfs::nav::vehicle
{

namespace
{

/** Metres a step of a way in is at most. */
constexpr float STEP = 0.2f;
/** Lock kept spare on a corner's way in, for the steering to answer with. */
constexpr float SPARE_LOCK = 1.3f;
/** The share of its backing limit a corner's way in may fold the trailer. */
constexpr float SPARE_FOLD = 0.9f;
/** Rig lengths ahead of a goal a straight way in starts from. */
constexpr std::array<float, 5> STRAIGHTS{0.5f, 1.0f, 1.5f, 2.0f, 3.0f};
/** Poses the search out of a goal grows at most. */
constexpr std::size_t MOST_NODES = 20000;
/** Metres across its position bins, and of each motion. */
constexpr float CELL = 1.0f, MOTION = 1.5f;
/** Its heading bins round a turn. */
constexpr int HEADINGS = 24;
/** Ways round a corner kept: in all, and at any one heading. */
constexpr std::size_t MOST_CORNERS = 12, MOST_PER_HEADING = 2;
/** Rig lengths ways round a corner at one heading start apart. */
constexpr float APART = 0.25f;
/** Radians a trailer may be at where a corner's way in starts. */
constexpr float NEARLY_STRAIGHT = 0.1f;
/** Radians: the most a line-up's tolerance is, and the least worth having. */
constexpr float MOST_OFF = 0.5f, LEAST_OFF = 0.01f;
/** Goes at finding the point along a way the rig is level with. */
constexpr int NEARER = 6;
/** Halvings a line-up's tolerance is found to. */
constexpr int HALVINGS = 6;

/** What the steering weighs along a way, per square of what it's off by: to
 * the side, the heading, the trailer's angle, the curvature, how fast the
 * wheel turns; and where it ends. */
constexpr double SIDE = 1.0, TURNED = 0.3, FOLDED = 0.01, BENT = 0.1,
                 WHEEL = 0.5, END_PLACE = 1e4, END_FOLDED = 1e2;

/** Off to the side, the heading, the trailer's angle, the curvature, 1. */
constexpr int N = 5;
using Vec = std::array<double, N>;
using Mat = std::array<Vec, N>;

/** A pose the search out of a goal has reached. */
struct Node
{
  /** The search cost to it. */
  float cost = 0.0f;
  /** The curvature it was come to by. */
  float k = 0.0f;
  /** The node before it; -1 for the goal. */
  int parent = -1;
  /** The walk at it. */
  RigCheck::Walk walk;
};

/**
 * Two matrices multiplied.
 * @param a the left one
 * @param b the right one
 * @return their product
 */
Mat times(const Mat& a, const Mat& b)
{
  Mat out{};

  for (int i = 0; i < N; ++i)
    for (int k = 0; k < N; ++k)
      for (int j = 0; j < N; ++j)
        out[i][j] += a[i][k] * b[k][j];

  return out;
}

} // namespace

Goal InWay::lineUp() const
{
  return {.hitch = steps.front().hitch,
          .hitchTolerance = tolerance,
          .pose = steps.front().pose};
}

BackIn::BackIn(const RigCheck& rig) : m_rig(rig)
{
  const VehicleModel& v = rig.request.vehicle;
  m_sharpest =
      v.curvatureRate() / glm::max(v.speedAt(-1, v.maxCurvature(), 0.0f), 0.1f);
}

void BackIn::corners(const Goal& goal, std::vector<InWay>& out) const
{
  using Item = std::pair<float, int>;
  const float lock = m_rig.request.vehicle.maxCurvature() / SPARE_LOCK;
  const float fold = SPARE_FOLD * m_rig.hitchLimit(-1);
  const std::array<float, 5> bends{
      0.0f, 0.5f * lock, -0.5f * lock, lock, -lock};
  std::vector<Node> nodes;
  std::priority_queue<Item, std::vector<Item>, std::greater<>> open;
  std::unordered_set<uint64_t> done;
  std::unordered_map<int, std::vector<glm::vec2>> kept;
  std::vector<int> ends;
  const auto headingBin = [](float heading)
  {
    const float turns = math::wrapAngle(heading) / (2.0f * PI) + 0.5f;
    return static_cast<int>(turns * HEADINGS) % HEADINGS;
  };
  Node first;
  first.walk.end = goal.pose;
  first.walk.hitch = goal.hitch.value_or(0.0f);
  nodes.push_back(first);
  open.emplace(0.0f, 0);

  while (!open.empty() && nodes.size() < MOST_NODES &&
         ends.size() < MOST_CORNERS)
  {
    const int at = open.top().second;
    open.pop();
    const Node node = nodes[static_cast<std::size_t>(at)];
    const Pose2 pose = node.walk.end;
    const glm::vec2 off = (pose.position - goal.pose.position) / CELL;
    const auto x = static_cast<uint64_t>(std::lround(off.x) + (1 << 20));
    const auto y = static_cast<uint64_t>(std::lround(off.y) + (1 << 20));
    const int heading = headingBin(pose.heading);
    // A pose a straight brought it to isn't one a bend did: the trailer's
    // angle is another.
    const uint64_t bent = node.k == 0.0f ? 0 : 1;
    const uint64_t key =
        (((x << 21 | y) << 5 | static_cast<uint64_t>(heading)) << 1) | bent;

    if (!done.insert(key).second)
      continue;

    // In line again, having turned: a pose to back in from.
    const bool turned =
        std::abs(math::wrapAngle(pose.heading - goal.pose.heading)) > 0.1f;

    if (turned && node.k == 0.0f &&
        std::abs(node.walk.hitch) < NEARLY_STRAIGHT && runUp(pose))
    {
      std::vector<glm::vec2>& there = kept[heading];
      const bool apart = std::ranges::none_of(
          there,
          [&](glm::vec2 at)
          { return glm::distance(at, pose.position) < APART * m_rig.length; });

      if (apart && there.size() < MOST_PER_HEADING)
      {
        there.push_back(pose.position);
        ends.push_back(at);
      }
    }

    for (const float k : bends)
    {
      const Segment motion{1, MOTION, k, k};
      Node next{.k = k, .parent = at, .walk = node.walk};

      if (!m_rig.walk(
              pose, std::span<const Segment>(&motion, 1), true, next.walk) ||
          std::abs(next.walk.hitch) > fold)
        continue;

      next.cost = next.walk.cost;
      open.emplace(next.cost, static_cast<int>(nodes.size()));
      nodes.push_back(std::move(next));
    }
  }

  std::vector<Segment> outWay;

  for (const int end : ends)
  {
    outWay.clear();

    for (int i = end; nodes[static_cast<std::size_t>(i)].parent >= 0;
         i = nodes[static_cast<std::size_t>(i)].parent)
    {
      const float k = nodes[static_cast<std::size_t>(i)].k;
      outWay.push_back({1, MOTION, k, k});
    }

    std::ranges::reverse(outWay);
    InWay way = along(goal, outWay);

    if (tolerated(way))
      out.push_back(std::move(way));
  }
}

bool BackIn::lay(const InWay& way,
                 const RigCheck::Walk& from,
                 std::vector<Segment>& out,
                 RigCheck::Walk& end) const
{
  const float kmax = m_rig.request.vehicle.maxCurvature();
  out.clear();
  RigCheck::Walk w = from;
  std::size_t i = 0;
  float into = 0.0f;
  float k = 0.0f;

  // The rig keeps to its steps by how far along the way it is, not by how far
  // it has driven, as off to the side the two differ.
  for (std::size_t laid = 0; laid < 2 * way.steps.size() + 10; ++laid)
  {
    for (int nearer = 0; nearer < NEARER; ++nearer)
    {
      const InWay::Step& s = way.steps[i];
      const Pose2 on = advance(s.pose, {-1, s.length, s.k, s.k}, into);
      const float ahead =
          glm::dot(on.position - w.end.position, math::directionOf(on.heading));
      into = glm::max(into + ahead, 0.0f);

      if (into >= s.length && i + 1 < way.steps.size())
      {
        into -= s.length;
        ++i;
      }
      else if (std::abs(ahead) < 1e-4f)
        break;
    }

    const InWay::Step& s = way.steps[i];
    const bool last = i + 1 == way.steps.size();
    const float left = s.length - into;

    if (last && left < 1e-3f)
      break;

    const Pose2 on = advance(s.pose, {-1, s.length, s.k, s.k}, into);
    const float hitchNext =
        last ? way.goal.hitch.value_or(0.0f) : way.steps[i + 1].hitch;
    const float hitchOn = glm::mix(s.hitch, hitchNext, into / s.length);
    const glm::vec2 heading = math::directionOf(on.heading);
    const glm::vec2 off = w.end.position - on.position;
    const std::array<double, 3> by{heading.x * off.y - heading.y * off.x,
                                   math::wrapAngle(w.end.heading - on.heading),
                                   math::wrapAngle(w.hitch - hitchOn)};

    // It stands where it starts, so the wheel is turned to what suits first.
    if (laid == 0)
      k = glm::clamp(
          static_cast<float>(way.setOff[0] * by[0] + way.setOff[1] * by[1] +
                             way.setOff[2] * by[2] + way.setOff[3]),
          -kmax,
          kmax);

    const float sharpness = glm::clamp(
        static_cast<float>(-(s.gain[0] * by[0] + s.gain[1] * by[1] +
                             s.gain[2] * by[2] + s.gain[3] * k + s.gain[4])),
        -m_sharpest,
        m_sharpest);
    const float ds = last ? glm::min(STEP, left) : STEP;
    const float next = glm::clamp(k + sharpness * ds, -kmax, kmax);
    out.push_back({-1, ds, k, next});
    k = next;

    if (!m_rig.walk(
            w.end, std::span<const Segment>(&out.back(), 1), false, w) ||
        std::abs(w.hitch) > 0.5f * PI)
      return false;
  }

  end = from;
  return !out.empty() && m_rig.walk(from.end, out, true, end) &&
         arrives(end.end, way.goal.pose) && way.goal.hitchOk(end.hitch) &&
         arrivesAsAsked(way.goal, out, m_rig.length);
}

std::optional<InWay> BackIn::straightFrom(const Goal& goal, Pose2 from) const
{
  const glm::vec2 heading = math::directionOf(goal.pose.heading);
  const float ahead = glm::dot(from.position - goal.pose.position, heading);
  const float turned = math::wrapAngle(from.heading - goal.pose.heading);

  if (ahead < STEP || std::abs(turned) > 0.25f * PI)
    return std::nullopt;

  const Segment straight{1, ahead, 0.0f, 0.0f};
  return along(goal, std::span<const Segment>(&straight, 1));
}

void BackIn::straights(const Goal& goal, std::vector<InWay>& out) const
{
  for (const float lengths : STRAIGHTS)
  {
    const float run = lengths * m_rig.length;

    // Asked to be backed into, the rig comes in its own length that way.
    if (goal.arriveGear < 0 && lengths < 1.0f)
      continue;

    const Segment straight{1, run, 0.0f, 0.0f};
    RigCheck::Walk w;

    if (!m_rig.walk(goal.pose, std::span<const Segment>(&straight, 1), true, w))
      break;

    InWay way = along(goal, std::span<const Segment>(&straight, 1));

    if (tolerated(way))
      out.push_back(std::move(way));
  }
}

InWay BackIn::along(const Goal& goal, std::span<const Segment> outWay) const
{
  InWay way{.goal = goal};
  RigCheck::Walk w;
  w.end = goal.pose;
  w.hitch = goal.hitch.value_or(0.0f);

  for (const Segment& seg : outWay)
  {
    const int parts =
        glm::max(1, static_cast<int>(std::ceil(seg.length / STEP)));
    const Segment part{
        1, seg.length / static_cast<float>(parts), seg.k0, seg.k0};

    for (int i = 0; i < parts; ++i)
    {
      m_rig.walk(w.end, std::span<const Segment>(&part, 1), false, w);
      way.steps.push_back({.hitch = w.hitch,
                           .k = part.k0,
                           .length = part.length,
                           .pose = w.end});
    }
  }

  std::ranges::reverse(way.steps);

  // The answers, worked back from the goal (the Riccati recursion), of what
  // it's off by as it backs: linear about the way at each step.
  const Towed& towed = *m_rig.towed();
  const double bar = glm::max(towed.drawbar, LEAST_DRAWBAR);
  const double hitch = towed.hitchBehind;
  const double bar2 = bar * bar;
  Mat s{};
  s[0][0] = END_PLACE;
  s[1][1] = END_PLACE * bar2;
  s[2][2] = END_FOLDED * bar2;

  for (std::size_t i = way.steps.size(); i-- > 0;)
  {
    InWay::Step& step = way.steps[i];
    const double ds = step.length;
    const double k = step.k;
    const double fold = step.hitch;
    const double pulls =
        std::cos(fold) / bar + k * hitch * std::sin(fold) / bar;
    const double turns = 1.0 + hitch * std::cos(fold) / bar;
    Mat a{};
    a[0][1] = -1.0;
    a[1][0] = k * k;
    a[1][3] = -1.0;
    a[1][4] = k;
    a[2][2] = pulls;
    a[2][3] = -turns;
    a[2][4] = turns * k;
    const Mat twice = times(a, a);
    Mat over{};
    Vec input{};

    for (int r = 0; r < N; ++r)
    {
      for (int c = 0; c < N; ++c)
        over[r][c] =
            (r == c ? 1.0 : 0.0) + a[r][c] * ds + 0.5 * twice[r][c] * ds * ds;

      input[r] = (r == 3 ? ds : 0.0) + 0.5 * a[r][3] * ds * ds;
    }

    const Mat ahead = times(s, over);
    double weight = WHEEL * bar2 * bar2 * ds;

    for (int r = 0; r < N; ++r)
      for (int c = 0; c < N; ++c)
      {
        weight += input[r] * s[r][c] * input[c];
        step.gain[c] += input[r] * ahead[r][c];
      }

    for (double& g : step.gain)
      g /= weight;

    Mat before{};

    for (int r = 0; r < N; ++r)
      for (int c = 0; c < N; ++c)
      {
        for (int m = 0; m < N; ++m)
          before[r][c] += over[m][r] * ahead[m][c];

        before[r][c] -= step.gain[r] * step.gain[c] * weight;
      }

    before[0][0] += SIDE * ds;
    before[1][1] += TURNED * bar2 * ds;
    before[2][2] += FOLDED * bar2 * ds;
    before[3][3] += BENT * bar2 * ds;
    before[3][4] -= BENT * bar2 * k * ds;
    before[4][3] -= BENT * bar2 * k * ds;
    before[4][4] += BENT * bar2 * k * k * ds;

    for (int r = 0; r < N; ++r)
      for (int c = 0; c < N; ++c)
        s[r][c] = 0.5 * (before[r][c] + before[c][r]);
  }

  // The curvature that makes the least of what's left, at a stand.
  if (s[3][3] > 0.0)
    way.setOff = {-s[3][0] / s[3][3],
                  -s[3][1] / s[3][3],
                  -s[3][2] / s[3][3],
                  -s[3][4] / s[3][3]};

  return way;
}

bool BackIn::runUp(Pose2 at) const
{
  const Segment run{1, m_rig.length, 0.0f, 0.0f};
  RigCheck::Walk w;
  const Pose2 from{
      at.position - math::directionOf(at.heading) * run.length, at.heading};
  return m_rig.walk(from, std::span<const Segment>(&run, 1), true, w);
}

bool BackIn::tolerated(InWay& way) const
{
  std::vector<Segment> segs;
  RigCheck::Walk end;
  const auto laid = [&](float off)
  {
    RigCheck::Walk from;
    from.end = way.steps.front().pose;
    from.hitch = way.steps.front().hitch + off;
    return lay(way, from, segs, end);
  };

  if (!laid(0.0f))
    return false;

  way.cost = end.cost;
  way.tolerance = MOST_OFF;

  for (const float side : {1.0f, -1.0f})
  {
    float good = 0.0f;
    float bad = way.tolerance;

    for (int i = 0; i < HALVINGS; ++i)
    {
      const float mid = 0.5f * (good + bad);
      (laid(side * mid) ? good : bad) = mid;
    }

    way.tolerance = glm::min(way.tolerance, good);
  }

  return way.tolerance >= LEAST_OFF;
}

} // namespace sfs::nav::vehicle
