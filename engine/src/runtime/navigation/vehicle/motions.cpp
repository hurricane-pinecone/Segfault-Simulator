#include "engine/runtime/navigation/vehicle/motions.h"

#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The curvature bins of a room shape's stretch each way, an eighth of the
 * tightest turn's curvature apiece (Motions::sweptRoom()).
 */
constexpr int BEND_BINS = 8;

/**
 * Metres deeper into a let-off shape than where the way started that a step
 * may end and still count as no closer: the depth's rounding, so a way sliding
 * along what it stands against isn't refused for a hair. It's measured from
 * the start's depth, never added up step by step (Motions::escapeStep()).
 */
constexpr float DEEPER = 1e-3f;

/** Metres the probes are stretched to, either way along (Motions::probe()). */
constexpr float EXT[] =
    {0.0f, 0.05f, 0.1f, 0.15f, 0.2f, 0.3f, 0.45f, 0.65f, 0.9f, 1.2f};

/**
 * The curvature levels the paths are laid at, as fractions of full lock: full
 * lock and wider, as a wide bend at a higher speed is often quicker. Each has
 * the sharpness that lets the wheel keep up at that bend's own speed.
 */
constexpr float LEVELS[] = {1.0f, 0.5f, 0.25f};

/** Metres the probes are widened to, sideways (Motions::probe()). */
constexpr float WIDE[] =
    {0.0f, 0.01f, 0.02f, 0.04f, 0.07f, 0.1f, 0.14f, 0.2f, 0.3f};

} // namespace

Motions::Motions(const PlanRequest& request, bool search)
    : cost(request.cost.get()), q(request), space(*request.space)
{
  const VehicleModel& v = q.vehicle;

  if (q.mode > 0 && q.mode <= static_cast<int>(v.modes.size()))
  {
    const VehicleModel::Mode& m = v.modes[static_cast<std::size_t>(q.mode - 1)];
    boxes = m.boxes.empty() ? std::span<const Box3>(v.boxes)
                            : std::span<const Box3>(m.boxes);
    minRadius = m.minRadius;
    forwardOnly = m.forwardOnly || !v.mayReverse;
  }
  else
  {
    boxes = v.boxes;
    minRadius = v.minRadius;
    forwardOnly = !v.mayReverse;
  }

  float nose = 0.0f;
  float tail = 0.0f;

  for (const Box3& b : boxes)
  {
    reachX = std::max({reachX, -b.back, b.front});
    reachY = std::max(reachY, b.half + std::abs(b.shift));
    nose = std::max(nose, b.front);
    tail = std::max(tail, -b.back);
  }

  if (v.trailer)
  {
    towX = std::max(-v.trailer->box.back, v.trailer->box.front);
    towY = v.trailer->box.half + std::abs(v.trailer->box.shift);
    tail = std::max(tail,
                    v.trailer->hitchBehind + v.trailer->drawbar -
                        std::min(v.trailer->box.back, 0.0f));
  }

  length = nose + tail;
  grow = q.tunables.gap;
  room = std::max(q.tunables.room, 0.0f);
  roomCost = std::max(q.tunables.roomCost, 0.0f);
  roomStep = std::max(q.tunables.roomStep, 0.0f);

  if (search)
  {
    const float kmax = 1.0f / std::max(minRadius, 0.01f);

    for (float level : LEVELS)
    {
      const float k = kmax * level;
      levels.emplace_back(k, v.curvatureRate() / bendSpeed(v, k));
    }
  }

  inscribed = 1e9f;

  for (const Box3& b : boxes)
  {
    if (b.back > 0.0f || b.front < 0.0f || std::abs(b.shift) > b.half)
      continue;

    inscribed =
        std::min({inscribed, -b.back, b.front, b.half - std::abs(b.shift)});
  }

  if (inscribed > 1e8f)
    inscribed = 0.0f;
}

bool Motions::clearBetween(Pose2 a,
                           Pose2 b,
                           float ha,
                           float hb,
                           float k,
                           std::span<const uint64_t> ignore,
                           int depth) const
{
  const auto [body, tow, hm] = sweepOf(a, b, ha, hb, k);
  bool ok = body.probe && fitsAt(body.probe, body.at, ignore);

  if (ok && q.vehicle.trailer)
    ok = tow.probe && fitsAt(tow.probe, tow.at, ignore);

  if (ok)
    return true;

  // Too much motion for one look, or a look that touched, is looked over in
  // halves, down to a couple of centimetres, where it's a touch.
  if (depth >= 4 || glm::length(b.position - a.position) < 0.02f)
    return false;

  return clearBetween(a, body.at, ha, hm, k, ignore, depth + 1) &&
         clearBetween(body.at, b, hm, hb, k, ignore, depth + 1);
}

bool Motions::clearRange(const std::vector<Pose2>& p,
                         const std::vector<float>& h,
                         float kmax,
                         float ds,
                         std::size_t i0,
                         std::size_t i1,
                         std::span<const uint64_t> ignore) const
{
  if (i1 - i0 <= 1)
    return clearBetween(p[i0], p[i1], h[i0], h[i1], kmax, ignore);

  const std::size_t m = (i0 + i1) / 2;
  const float half = static_cast<float>(std::max(m - i0, i1 - m)) * ds;
  const float turn =
      std::max(std::abs(math::wrapAngle(p[m].heading - p[i0].heading)),
               std::abs(math::wrapAngle(p[i1].heading - p[m].heading)));
  const void* pb = probe(
      false, half + turn * reachY, turn * reachX + 0.5f * kmax * half * half);
  bool ok = pb && fitsAt(pb, p[m], ignore);

  if (ok && q.vehicle.trailer)
  {
    const Trailer& t = *q.vehicle.trailer;
    const Pose2 ta = trailerPose(t, p[i0], h[i0]);
    const Pose2 tm = trailerPose(t, p[m], h[m]);
    const Pose2 tb = trailerPose(t, p[i1], h[i1]);
    const float th = std::max(glm::length(tm.position - ta.position),
                              glm::length(tb.position - tm.position));
    const float tt =
        std::max(std::abs(math::wrapAngle(tm.heading - ta.heading)),
                 std::abs(math::wrapAngle(tb.heading - tm.heading)));
    const void* pt = probe(true, th + tt * towY, tt * towX + 0.5f * th * tt);
    ok = pt && fitsAt(pt, tm, ignore);
  }

  if (ok)
    return true;

  return clearRange(p, h, kmax, ds, i0, m, ignore) &&
         clearRange(p, h, kmax, ds, m, i1, ignore);
}

Motions::Escape Motions::escapeStep(Pose2 a,
                                    Pose2 b,
                                    float ha,
                                    float hb,
                                    float k,
                                    std::span<const uint64_t> ignore,
                                    std::span<const Space::Overlap> startIn,
                                    uint64_t& cleared,
                                    std::optional<Space::Hit>* touched) const
{
  m_swept.clear();

  if (!sweptOverlaps(
          a, b, ha, hb, k, ignore, startIn, cleared, m_swept, 0, touched))
    return Escape::Touched;

  if (m_swept.empty())
  {
    cleared = everyOf(startIn);
    return Escape::Out;
  }

  // Each shape it touches where the step ends is judged exactly there, by how
  // deep it stands in it against how deep it stood where the way started: the
  // look over the motion is stretched past both ends, deeper than either.
  m_overlapsAt.clear();
  letOffAt(b, hb, ignore, m_overlapsAt);

  for (const Space::Overlap& now : m_overlapsAt)
  {
    const int i = letOffIndex(startIn, cleared, now);

    if (i < 0 ||
        now.depth > startIn[static_cast<std::size_t>(i)].depth + DEEPER)
    {
      if (touched)
        *touched = Space::Hit{.id = now.id, .point = now.point};

      return Escape::Touched;
    }
  }

  uint64_t still = 0;

  for (const Space::Overlap& shape : m_swept)
    still |= uint64_t{1} << letOffIndex(startIn, cleared, shape);

  cleared |= everyOf(startIn) & ~still;
  return Escape::Within;
}

float Motions::estimate(std::span<const Segment> segs) const
{
  float c = 0.0f;
  int gear = 0;

  for (const Segment& s : segs)
  {
    const float dkds = s.length > 0 ? (s.k1 - s.k0) / s.length : 0.0f;
    const float dt =
        s.length /
        speedFor(s.gear, 0.5f * (std::abs(s.k0) + std::abs(s.k1)), dkds);

    if (gear != 0 && gear != s.gear)
      c += q.vehicle.cuspSeconds(q.tunables.turnSpeed);

    gear = s.gear;
    c += dt;
  }

  return c * (cost ? cost->floor() : 1.0f);
}

float Motions::leastTime(std::span<const Segment> segs) const
{
  float c = 0.0f;

  for (const Segment& s : segs)
  {
    if (s.length <= 0.0f)
      continue;

    const float dkds = (s.k1 - s.k0) / s.length;
    const float k =
        s.k0 * s.k1 <= 0.0f ? 0.0f : std::min(std::abs(s.k0), std::abs(s.k1));
    c += s.length / speedFor(s.gear, k, dkds);
  }

  return c * (cost ? cost->floor() : 1.0f);
}

float Motions::leastTime(glm::vec2 a, glm::vec2 b) const
{
  const float top = std::max(speedFor(1, 0.0f, 0.0f), speedFor(-1, 0.0f, 0.0f));
  return glm::length(b - a) / top * (cost ? cost->floor() : 1.0f);
}

void Motions::letOffAt(Pose2 p,
                       float hitch,
                       std::span<const uint64_t> ignore,
                       std::vector<Space::Overlap>& out) const
{
  out.clear();
  space.overlaps(probe(false, 0.0f, 0.0f), p, ignore, out);

  if (q.vehicle.trailer)
    space.overlaps(probe(true, 0.0f, 0.0f),
                   trailerPose(*q.vehicle.trailer, p, hitch),
                   ignore,
                   out);

  onceEach(out);
}

bool Motions::priceSteps(std::span<const Pose2> poses,
                         std::span<const float> hitches,
                         std::span<const float> dts,
                         std::span<const float> lengths,
                         bool withRoom,
                         Walk& w) const
{
  const bool roomy = withRoom && room > 0.0f;

  for (std::size_t i = 0; i < dts.size(); ++i)
  {
    const float factor = cost ? groundAt(*cost, poses[i + 1], q.mode) : 1.0f;

    if (!std::isfinite(factor))
      return false;

    if (!roomy)
    {
      w.cost += dts[i] * factor;
      continue;
    }

    if (w.roomRun <= 0.0f)
    {
      w.roomFrom = poses[i];
      w.roomFromHitch = hitches[i];
    }

    w.roomHeld += dts[i] * factor;
    w.roomRun += lengths[i];

    if (w.roomRun >= roomStep - 1e-4f)
      settleRoom(poses[i + 1], hitches[i + 1], w);
  }

  return true;
}

const void* Motions::probe(bool trailer, float ext, float wide) const
{
  static_assert(std::size(EXT) == EXTS && std::size(WIDE) == WIDES,
                "the probes' counts must be the EXT and WIDE arrays' own");
  int e = 0;

  while (e < EXTS && EXT[e] < ext - 1e-5f)
    ++e;

  int w = 0;

  while (w < WIDES && WIDE[w] < wide - 1e-5f)
    ++w;

  if (e >= EXTS || w >= WIDES)
    return nullptr;

  std::shared_ptr<const void>& slot =
      (trailer ? m_towProbes
               : m_bodyProbes)[static_cast<std::size_t>(e * WIDES + w)];

  if (!slot)
    slot =
        trailer
            ? space.prepare(
                  std::span(&q.vehicle.trailer->box, 1), grow, EXT[e], WIDE[w])
            : space.prepare(boxes, grow, EXT[e], WIDE[w]);

  return slot.get();
}

float Motions::roomAround(glm::vec2 point) const
{
  readyRoom();
  ++checkStats().rooms;
  return 1.0f + roomCost * roomShort(space.clearance(m_bodyBand.get(), point),
                                     inscribed);
}

float Motions::roomAt(Pose2 from,
                      float fromHitch,
                      Pose2 at,
                      float hitch,
                      int gear) const
{
  readyRoom();
  CheckStats& stats = checkStats();
  const StopwatchScope<8> timed(stats.roomMs, stats.roomPoses++);
  float rho = roomOf(sweptRoom(false, from, at, gear), m_bodyBand.get(), at);

  if (q.vehicle.trailer)
  {
    const Trailer& t = *q.vehicle.trailer;
    const Pose2 towAt = trailerPose(t, at, hitch);
    const RoomShape& tow =
        sweptRoom(true, trailerPose(t, from, fromHitch), towAt, gear);

    if (!tow.discs.empty())
      rho = std::max(rho, roomOf(tow, m_towBand.get(), towAt));
  }

  return rho;
}

void Motions::settleRoom(Pose2 at, float hitch, Walk& w) const
{
  if (w.roomRun <= 0.0f && w.roomHeld <= 0.0f)
    return;

  w.cost += w.roomHeld *
            (1.0f +
             roomCost * roomAt(w.roomFrom, w.roomFromHitch, at, hitch, w.gear));
  w.roomHeld = 0.0f;
  w.roomRun = 0.0f;
}

std::shared_ptr<const std::vector<Space::Overlap>>
Motions::startOf(Pose2 from,
                 float hitch,
                 std::span<const uint64_t> ignore) const
{
  if (m_startKnown && m_startFrom == from && m_startHitch == hitch &&
      std::ranges::equal(m_startIgnore, ignore))
    return m_startIn;

  m_overlapsAt.clear();
  letOffAt(from, hitch, ignore, m_overlapsAt);

  // A replan of a way out from where an earlier plan of it was held keeps
  // the earlier depths, so restarts never add their rounding up.
  if (q.startIn && from == q.from && hitch == q.hitch)
    for (Space::Overlap& now : m_overlapsAt)
      for (const Space::Overlap& held : *q.startIn)
        if (held.id == now.id && held.part == now.part &&
            now.depth <= held.depth + DEEPER)
          now.depth = std::min(now.depth, held.depth);

  m_startFrom = from;
  m_startHitch = hitch;
  m_startIgnore.assign(ignore.begin(), ignore.end());
  m_startKnown = true;
  m_startIn =
      m_overlapsAt.empty()
          ? nullptr
          : std::make_shared<const std::vector<Space::Overlap>>(m_overlapsAt);
  return m_startIn;
}

std::optional<Space::Hit> Motions::touches(Pose2 p,
                                           std::optional<float> hitch) const
{
  if (std::optional<Space::Hit> hit = space.hit(probe(false, 0.0f, 0.0f), p))
    return hit;

  if (!q.vehicle.trailer || !hitch)
    return std::nullopt;

  return space.hit(
      probe(true, 0.0f, 0.0f), trailerPose(*q.vehicle.trailer, p, *hitch));
}

bool Motions::walk(Pose2 from,
                   std::span<const Segment> segs,
                   float step,
                   bool check,
                   Walk& w,
                   bool wantHit) const
{
  const bool priced = cost || (room > 0.0f && w.priceRoom);
  Pose2 at = from;

  // Getting out of a touch, the shapes it stands touching where it starts are
  // let off, by escapeStep()'s rule, unless it was given the way's own.
  if (check && w.escape > 0.0f && !w.startIn)
  {
    w.startIn = startOf(from, w.hitch, w.ignore);
    w.cleared = 0;

    if (!w.startIn)
      w.escape = 0.0f;
  }

  for (const Segment& seg : segs)
  {
    if (seg.length <= 0.0f)
      continue;

    if (forwardOnly && seg.gear < 0)
      return false;

    // A stretch ends where the gear changes: its room is read over the way it
    // came.
    if (w.gear != 0 && seg.gear != w.gear)
      settleRoom(at, w.hitch, w);

    startOn(seg, w);
    // Clear of a touch already, the stretch's samples are gathered and looked
    // over at once (clearRange()); getting out of one, pose by pose.
    const bool together = check && w.escape <= 0.0f;
    // Getting out of a touch, depths are judged at each step's end, so it
    // steps at the final check's spacing whatever it was asked: the search
    // judges each step as the final check will.
    const float stride =
        check && w.escape > 0.0f ? std::min(step, q.tunables.checkStep) : step;
    // Priced once it's found clear, in the same order, a way that touches is
    // never priced. Where it touches is asked for as it goes.
    const bool defer = together && !wantHit && priced;
    const float bend = std::max(std::abs(seg.k0), std::abs(seg.k1));
    float ds = 0.0f;
    m_poses.clear();
    m_hitches.clear();
    m_dts.clear();
    m_lengths.clear();

    if (together)
    {
      m_poses.push_back(at);
      m_hitches.push_back(w.hitch);
    }

    const bool stepped = steps(
        at,
        seg,
        stride,
        [&](const Step& s)
        {
          const Pose2 was = at;
          const float hitchWas = w.hitch;
          const float hitchAt =
              hitchAfter(w.hitch, static_cast<float>(seg.gear) * s.ds, s.km);
          at = s.at;
          ds = s.ds;
          const std::array<Pose2, 2> ends{was, at};
          const std::array<float, 2> hitches{hitchWas, hitchAt};

          if (!defer && !priceSteps(ends,
                                    hitches,
                                    std::span(&s.dt, 1),
                                    std::span(&s.ds, 1),
                                    w.priceRoom,
                                    w))
            return false;

          w.hitch = hitchAt;

          if (!hitchKept(hitchWas, w.hitch, seg.gear, w.slack))
            return false;

          if (together)
          {
            m_poses.push_back(at);
            m_hitches.push_back(w.hitch);
            m_dts.push_back(s.dt);
            m_lengths.push_back(s.ds);
            return true;
          }

          if (!check)
            return true;

          // Out of the touch, or out of reach of the way out, what it
          // touches is named whatever it is, the shapes it started
          // touching among them.
          if (w.escape <= 0.0f)
            return clearBetween(was, at, hitchWas, w.hitch, s.km, w.ignore) ||
                   failed(w, at, wantHit);

          const Escape out = escapeStep(was,
                                        at,
                                        hitchWas,
                                        w.hitch,
                                        s.km,
                                        w.ignore,
                                        *w.startIn,
                                        w.cleared,
                                        wantHit ? &w.hit : nullptr);

          if (out == Escape::Touched)
          {
            w.end = at;
            return false;
          }

          w.escape = out == Escape::Out ? 0.0f : w.escape - s.ds;
          return true;
        });

    if (!stepped)
      return false;

    if (together &&
        !clearRange(
            m_poses, m_hitches, bend, ds, 0, m_poses.size() - 1, w.ignore))
    {
      // Where it touches is the first sample that does, for the debug marker.
      if (!wantHit)
        return false;

      for (std::size_t i = 1; i < m_poses.size(); ++i)
        if (!clearBetween(m_poses[i - 1],
                          m_poses[i],
                          m_hitches[i - 1],
                          m_hitches[i],
                          bend,
                          w.ignore))
          return failed(w, m_poses[i], true);

      return false;
    }

    if (defer &&
        !priceSteps(m_poses, m_hitches, m_dts, m_lengths, w.priceRoom, w))
      return false;
  }

  settleRoom(at, w.hitch, w);
  w.end = at;
  return true;
}

std::vector<std::vector<Segment>>
Motions::words(Pose2 a, Pose2 b, bool cusps, int cuspSamples) const
{
  WordList list;
  wordsInto(a, b, cusps, cuspSamples, list);
  std::vector<std::vector<Segment>> out;
  out.reserve(list.size());

  for (std::size_t i = 0; i < list.size(); ++i)
    out.emplace_back(list.at(i).begin(), list.at(i).end());

  return out;
}

void Motions::wordsInto(Pose2 a,
                        Pose2 b,
                        bool cusps,
                        int cuspSamples,
                        WordList& out) const
{
  out.segs.clear();
  out.order.clear();

  for (std::size_t i = 0; i < levels.size(); ++i)
  {
    Steering::Words w;
    w.reverse = !forwardOnly;
    w.cusps = cusps && !forwardOnly && i == 0;
    w.cuspSamples = cuspSamples;
    levels[i].paths(a,
                    b,
                    w,
                    [&](std::span<const Segment> p)
                    {
                      out.order.push_back(
                          {.count = static_cast<uint32_t>(p.size()),
                           .estimate = estimate(p),
                           .first = static_cast<uint32_t>(out.segs.size())});
                      out.segs.insert(out.segs.end(), p.begin(), p.end());
                    });
  }

  std::stable_sort(out.order.begin(),
                   out.order.end(),
                   [](const WordList::Entry& x, const WordList::Entry& y)
                   { return x.estimate < y.estimate; });
}

float Motions::discSpacing(float radius, float room)
{
  const float sag = std::min(0.1f * room, radius);
  return std::max(
      2.0f * std::sqrt(radius * radius - (radius - sag) * (radius - sag)),
      0.05f);
}

uint64_t Motions::everyOf(std::span<const Space::Overlap> startIn)
{
  return startIn.size() >= 64 ? ~uint64_t{0}
                              : (uint64_t{1} << startIn.size()) - 1;
}

bool Motions::failed(Walk& w, Pose2 at, bool wantHit) const
{
  w.end = at;

  if (!wantHit)
    return false;

  w.hit = space.hitExcept(probe(false, 0.0f, 0.0f), at, w.ignore);

  if (!w.hit && q.vehicle.trailer)
    w.hit = space.hitExcept(probe(true, 0.0f, 0.0f),
                            trailerPose(*q.vehicle.trailer, at, w.hitch),
                            w.ignore);

  return false;
}

int Motions::letOffIndex(std::span<const Space::Overlap> startIn,
                         uint64_t cleared,
                         const Space::Overlap& shape)
{
  const std::size_t n = std::min<std::size_t>(startIn.size(), 64);

  for (std::size_t i = 0; i < n; ++i)
    if (startIn[i].id == shape.id && startIn[i].part == shape.part)
      return (cleared >> i & 1u) != 0 ? -1 : static_cast<int>(i);

  return -1;
}

void Motions::onceEach(std::vector<Space::Overlap>& overlaps)
{
  std::size_t kept = 0;

  for (std::size_t i = 0; i < overlaps.size(); ++i)
  {
    const Space::Overlap& o = overlaps[i];
    const auto end = overlaps.begin() + static_cast<std::ptrdiff_t>(kept);
    const auto same = std::find_if(overlaps.begin(),
                                   end,
                                   [&](const Space::Overlap& k) {
                                     return k.id == o.id && k.part == o.part;
                                   });

    if (same == end)
      overlaps[kept++] = o;
    else
      same->depth = std::max(same->depth, o.depth);
  }

  overlaps.resize(kept);
}

void Motions::readyRoom() const
{
  if (m_roomReady)
    return;

  m_roomReady = true;
  m_bodyBand = space.prepareClearance(boxes);

  if (q.vehicle.trailer)
    m_towBand = space.prepareClearance(std::span(&q.vehicle.trailer->box, 1));

  // A stretch is settled once it's roomStep long, so it's at most that and a
  // step: lengths 0 .. that in cells, for each gear and bend.
  const float cell = std::max(q.tunables.cell, 0.05f);
  const auto lengths = static_cast<std::size_t>(std::ceil(
                           (roomStep + q.tunables.checkStep) / cell)) +
                       1;
  const std::size_t shapes = 2 * lengths * (2 * BEND_BINS + 1);
  m_sweptBody.resize(shapes);

  if (q.vehicle.trailer)
    m_sweptTow.resize(shapes);
}

float Motions::roomOf(const RoomShape& shape, const void* band, Pose2 at) const
{
  const glm::vec2 f = math::directionOf(at.heading);
  const glm::vec2 l{-f.y, f.x};
  const auto place = [&](glm::vec2 p)
  { return at.position + f * p.x + l * p.y; };
  CheckStats& stats = checkStats();
  ++stats.rooms;
  const float middle = space.clearance(band, place(shape.middle)).solid;

  if (middle - shape.reach >= room)
    return 0.0f;

  // Each disc's and corner's gap is taken to be at least a clearance read
  // anywhere less how far it is from there: one that can't come within the
  // room, or can't be shorter of it than the most found so far, isn't read.
  // That holds where the field is a true distance field, as the middle's
  // early-out above assumes too. A Room field's read may overstate the
  // distance by up to a cell's diagonal, so a member left unread could have
  // read up to that much nearer than its bound: the answer is the one reading
  // every member would give, to the field's own precision.
  const std::size_t discs = shape.discs.size();
  const std::size_t n = discs + shape.corners.size();
  m_roomGaps.resize(n);

  for (std::size_t j = 0; j < n; ++j)
    m_roomGaps[j] = middle - shape.fromMiddle[j];

  m_roomReads.assign(discs, Clearance{.solid = -1.0f});
  float rho = 0.0f;
  const auto read = [&](std::size_t member, glm::vec2 point, std::size_t next)
  {
    ++stats.rooms;
    const Clearance c = space.clearance(band, place(point));
    const float* apart = shape.apart.data() + member * n;

    for (std::size_t k = next; k < n; ++k)
      m_roomGaps[k] = std::max(m_roomGaps[k], c.solid - apart[k]);

    return c;
  };

  for (std::size_t j = 0; j < n; ++j)
  {
    const float least = std::max(m_roomGaps[j], 0.0f);
    const float most = (room - least) / room;

    if (least >= room || most * most <= rho)
      continue;

    if (j < discs)
    {
      m_roomReads[j] = read(j, shape.discs[j].at, j + 1);
      rho = std::max(rho, roomShort(m_roomReads[j], shape.discs[j].radius));
      continue;
    }

    // A corner is read with its disc's Voronoi edge.
    const RoomCorner& c = shape.corners[j - discs];
    Clearance& disc = m_roomReads[c.disc];

    if (disc.solid < 0.0f)
    {
      disc = read(c.disc, shape.discs[c.disc].at, j);
      rho = std::max(rho, roomShort(disc, shape.discs[c.disc].radius));
    }

    rho = std::max(rho,
                   roomShort({.solid = read(j, c.at, j + 1).solid,
                              .voronoi = disc.voronoi},
                             0.0f));
  }

  return rho;
}

void Motions::roomShapeOf(std::span<const Box3> boxes,
                          std::span<const Pose2> places,
                          float room,
                          RoomShape& out)
{
  out.discs.clear();
  out.corners.clear();
  out.apart.clear();
  out.fromMiddle.clear();
  out.middle = glm::vec2(0.0f);
  out.reach = 0.0f;
  const auto countOf = [&](const Box3& b)
  {
    const float r = std::max(b.half, 0.0f);
    const float span = b.front - b.back - 2.0f * r;
    return span > 0.0f
               ? static_cast<int>(std::ceil(span / discSpacing(r, room))) + 1
               : 1;
  };
  const auto local = [](Pose2 place, glm::vec2 p)
  {
    const glm::vec2 f = math::directionOf(place.heading);
    const glm::vec2 l{-f.y, f.x};
    const glm::vec2 d = p - place.position;
    return glm::vec2(glm::dot(d, f), glm::dot(d, l));
  };
  const auto global = [](Pose2 place, glm::vec2 p)
  {
    const glm::vec2 f = math::directionOf(place.heading);
    const glm::vec2 l{-f.y, f.x};
    return place.position + f * p.x + l * p.y;
  };
  // Whether a disc, or a point at a radius of 0, lies within a box laid at a
  // pose, `by` metres to spare.
  const auto within =
      [&](Pose2 place, const Box3& b, glm::vec2 p, float r, float by)
  {
    const glm::vec2 c = local(place, p);
    return c.x - r > b.back - by && c.x + r < b.front + by &&
           std::abs(c.y - b.shift) + r < b.half + by;
  };
  std::size_t most = 0;

  for (const Box3& b : boxes)
    most += static_cast<std::size_t>(countOf(b));

  out.discs.reserve(most * places.size());
  out.corners.reserve(4 * boxes.size() * places.size());
  // Each corner's end disc's middle until the discs are all laid.
  std::vector<glm::vec2> ends;
  ends.reserve(out.corners.capacity());
  const float spare = 0.1f * room;

  for (std::size_t pi = 0; pi < places.size(); ++pi)
  {
    const Pose2 place = places[pi];

    for (std::size_t i = 0; i < boxes.size(); ++i)
    {
      const Box3& b = boxes[i];
      const float r = std::max(b.half, 0.0f);
      const int n = countOf(b);

      // A disc within a box laid at a pose before this one, which the shape
      // stands for already, isn't laid again.
      for (int k = 0; k < n; ++k)
      {
        const float x = n == 1 ? 0.5f * (b.back + b.front)
                               : b.back + r +
                                     (b.front - b.back - 2.0f * r) *
                                         static_cast<float>(k) /
                                         static_cast<float>(n - 1);
        const glm::vec2 at = global(place, {x, b.shift});
        bool laid = false;

        for (std::size_t pj = 0; pj < pi && !laid; ++pj)
          for (const Box3& other : boxes)
            laid = laid || within(places[pj], other, at, r, spare);

        if (!laid)
          out.discs.push_back({.at = at, .radius = r});
      }

      // A corner within another of the boxes at this pose, or on or within
      // one at another pose, is left out.
      for (const float side : {-1.0f, 1.0f})
        for (const float x : {b.back, b.front})
        {
          const glm::vec2 at = global(place, {x, b.shift + side * b.half});
          bool inside = false;

          for (std::size_t pj = 0; pj < places.size() && !inside; ++pj)
            for (std::size_t j = 0; j < boxes.size() && !inside; ++j)
              inside =
                  pj == pi
                      ? j != i && within(places[pj], boxes[j], at, 0.0f, -1e-3f)
                      : within(places[pj], boxes[j], at, 0.0f, 1e-3f);

          if (inside)
            continue;

          const float end = x == b.back ? b.back + r : b.front - r;
          const float endDisc = n == 1 ? 0.5f * (b.back + b.front) : end;
          out.corners.push_back({.at = at});
          ends.push_back(global(place, {endDisc, b.shift}));
        }
    }
  }

  if (out.discs.empty())
  {
    out.corners.clear();
    out.apart.clear();
    out.fromMiddle.clear();
    return;
  }

  // Each corner's middle is the laid disc nearest its end disc's.
  for (std::size_t c = 0; c < out.corners.size(); ++c)
  {
    float nearest = INF;

    for (std::size_t d = 0; d < out.discs.size(); ++d)
    {
      const float gap = glm::length(out.discs[d].at - ends[c]);

      if (gap >= nearest)
        continue;

      nearest = gap;
      out.corners[c].disc = static_cast<uint32_t>(d);
    }
  }

  glm::vec2 lo = out.discs.front().at;
  glm::vec2 hi = lo;

  for (const RoomDisc& d : out.discs)
  {
    lo = glm::min(lo, d.at);
    hi = glm::max(hi, d.at);
  }

  out.middle = 0.5f * (lo + hi);

  for (const RoomDisc& d : out.discs)
    out.reach = std::max(out.reach, glm::length(d.at - out.middle) + d.radius);

  for (const RoomCorner& c : out.corners)
    out.reach = std::max(out.reach, glm::length(c.at - out.middle));

  // Each disc and corner's place and radius, for how far apart they are.
  const std::size_t n = out.discs.size() + out.corners.size();
  const auto member = [&](std::size_t j)
  {
    return j < out.discs.size()
               ? out.discs[j]
               : RoomDisc{.at = out.corners[j - out.discs.size()].at};
  };
  out.fromMiddle.resize(n);
  out.apart.resize(n * n);

  for (std::size_t i = 0; i < n; ++i)
  {
    const RoomDisc a = member(i);
    out.fromMiddle[i] = glm::length(a.at - out.middle) + a.radius;

    for (std::size_t j = 0; j < n; ++j)
    {
      const RoomDisc b = member(j);
      out.apart[i * n + j] = glm::length(a.at - b.at) + b.radius;
    }
  }
}

float Motions::roomShort(const Clearance& c, float radius) const
{
  const float gap = std::max(c.solid - radius, 0.0f);

  if (!(gap < room))
    return 0.0f;

  const float edge = std::max(c.voronoi, 0.0f);
  const float offMiddle =
      std::isinf(edge) ? 1.0f : edge / std::max(gap + edge, 1e-6f);
  const float shortfall = (room - gap) / room;
  return offMiddle * shortfall * shortfall;
}

float Motions::startSeconds(const Segment& seg) const
{
  const VehicleModel& v = q.vehicle;
  const float dkds = seg.length > 0.0f ? (seg.k1 - seg.k0) / seg.length : 0.0f;
  const float to = speedFor(seg.gear, std::abs(seg.k0), dkds);
  const float rolling = q.startSpeed;

  if (rolling == 0.0f || (rolling > 0.0f) == (seg.gear > 0))
    return v.pullAwaySeconds(to, std::abs(rolling));

  return v.reverseSeconds(std::abs(rolling), to);
}

std::tuple<Motions::Look, Motions::Look, float>
Motions::sweepOf(Pose2 a, Pose2 b, float ha, float hb, float k) const
{
  const float ds = glm::length(b.position - a.position);
  const float turn = std::abs(math::wrapAngle(b.heading - a.heading));
  const Pose2 m{0.5f * (a.position + b.position),
                a.heading + 0.5f * math::wrapAngle(b.heading - a.heading)};
  const float hm = ha + 0.5f * math::wrapAngle(hb - ha);
  const float bow = 0.125f * ds * ds * std::abs(k);
  const Look body{
      .at = m,
      .probe = probe(
          false, 0.5f * ds + 0.5f * turn * reachY, 0.5f * turn * reachX + bow)};

  if (!q.vehicle.trailer)
    return {body, Look{}, hm};

  const Trailer& t = *q.vehicle.trailer;
  const Pose2 ta = trailerPose(t, a, ha);
  const Pose2 tb = trailerPose(t, b, hb);
  const float tds = glm::length(tb.position - ta.position);
  const float tturn = std::abs(math::wrapAngle(tb.heading - ta.heading));
  const Look tow{.at = trailerPose(t, m, hm),
                 .probe = probe(true,
                                0.5f * tds + 0.5f * tturn * towY,
                                0.5f * tturn * towX + 0.125f * tds * tturn)};
  return {body, tow, hm};
}

bool Motions::sweptOverlaps(Pose2 a,
                            Pose2 b,
                            float ha,
                            float hb,
                            float k,
                            std::span<const uint64_t> ignore,
                            std::span<const Space::Overlap> startIn,
                            uint64_t cleared,
                            std::vector<Space::Overlap>& out,
                            int depth,
                            std::optional<Space::Hit>* touched) const
{
  const auto [body, tow, hm] = sweepOf(a, b, ha, hb, k);
  const bool covered = body.probe && (!q.vehicle.trailer || tow.probe);
  const bool finest =
      depth >= 4 || glm::length(b.position - a.position) < 0.02f;
  const std::size_t first = out.size();

  if (covered)
  {
    space.overlaps(body.probe, body.at, ignore, out);

    if (q.vehicle.trailer)
      space.overlaps(tow.probe, tow.at, ignore, out);

    const auto stranger =
        std::find_if(out.begin() + static_cast<std::ptrdiff_t>(first),
                     out.end(),
                     [&](const Space::Overlap& o)
                     { return letOffIndex(startIn, cleared, o) < 0; });

    if (stranger == out.end())
      return true;

    if (finest)
    {
      if (touched)
        *touched = Space::Hit{.id = stranger->id, .point = stranger->point};

      return false;
    }
  }
  else if (finest)
    return false;

  // As clearBetween() looks, a look that touched what isn't let off is looked
  // over in halves, down to a couple of centimetres, where its touches stand.
  out.resize(first);
  return sweptOverlaps(a,
                       body.at,
                       ha,
                       hm,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched) &&
         sweptOverlaps(body.at,
                       b,
                       hm,
                       hb,
                       k,
                       ignore,
                       startIn,
                       cleared,
                       out,
                       depth + 1,
                       touched);
}

const Motions::RoomShape&
Motions::sweptRoom(bool trailer, Pose2 from, Pose2 to, int gear) const
{
  const float cell = std::max(q.tunables.cell, 0.05f);
  const float bin = 1.0f / (std::max(minRadius, 0.01f) * BEND_BINS);
  const float chord = glm::length(from.position - to.position);
  const float turn = math::wrapAngle(from.heading - to.heading);
  const float half = 0.5f * std::abs(turn);
  const float run = half > 1e-4f ? chord * half / std::sin(half) : chord;
  // Back from its end along the arc, in the other gear, its heading turns by
  // -gear k run.
  const float k = run > 1e-4f ? -turn / (static_cast<float>(gear) * run) : 0.0f;
  const int bend =
      std::clamp(static_cast<int>(std::lround(k / bin)), -BEND_BINS, BEND_BINS);
  std::vector<std::optional<RoomShape>>& shapes =
      trailer ? m_sweptTow : m_sweptBody;
  const std::size_t bends = 2 * BEND_BINS + 1;
  const std::size_t lengths = shapes.size() / (2 * bends);
  const std::size_t n = std::min(
      static_cast<std::size_t>(std::max(std::ceil(run / cell - 1e-3f), 0.0f)),
      lengths - 1);
  std::optional<RoomShape>& shape =
      shapes[((gear < 0 ? lengths : 0) + n) * bends +
             static_cast<std::size_t>(bend + BEND_BINS)];

  if (shape)
    return *shape;

  // The poses laid back along the arc, so close that no point of the boxes
  // moves further between two than the discs are apart.
  const std::span<const Box3> laid =
      trailer ? std::span(&q.vehicle.trailer->box, 1) : boxes;
  const float by = cell * static_cast<float>(n);
  const float kb = bin * static_cast<float>(bend);
  float reach = 0.0f;
  float spacing = INF;

  for (const Box3& b : laid)
  {
    reach = std::max(reach,
                     glm::length(glm::vec2(std::max(-b.back, b.front),
                                           b.half + std::abs(b.shift))));
    spacing = std::min(spacing, discSpacing(std::max(b.half, 0.0f), room));
  }

  const float stepBy =
      std::isfinite(spacing) ? spacing / (1.0f + std::abs(kb) * reach) : by;
  const int steps =
      by > 0.0f ? std::max(1, static_cast<int>(std::ceil(by / stepBy - 1e-4f)))
                : 0;
  std::vector<Pose2> places;
  places.reserve(static_cast<std::size_t>(steps) + 1);

  for (int i = 0; i <= steps; ++i)
  {
    const float s = steps > 0
                        ? by * static_cast<float>(i) / static_cast<float>(steps)
                        : 0.0f;
    places.push_back(advance(Pose2{}, {-gear, s, kb, kb}, s));
  }

  shape.emplace();
  roomShapeOf(laid, places, room, *shape);
  m_roomReads.reserve(shape->discs.size());
  m_roomGaps.reserve(shape->discs.size() + shape->corners.size());
  return *shape;
}

} // namespace sfs::nav::vehicle
