#include "primitives.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Metres of the search's straight primitive. */
constexpr float STRAIGHT = 1.5f;
/** Metres a turn primitive is about, its clothoids and its arc together. */
constexpr float TURN_LENGTH = 2.0f;
/** How many of the rig's steering levels the search turns at, tightest first.
 */
constexpr std::size_t TURN_LEVELS = 2;

/**
 * Fills a primitive's samples with Motions::steps(), as Motions::walk()
 * drives them.
 * @param rig the vehicle
 * @param prim the primitive, its segments laid and its samples empty
 * @param step metres between samples
 */
void tabulate(const Motions& rig, Primitive& prim, float step)
{
  Pose2 at;
  prim.gear = prim.segs.empty() ? 1 : prim.segs.front().gear;
  prim.lead = prim.segs.size();

  for (std::size_t i = 0; i < prim.segs.size(); ++i)
  {
    const Segment& seg = prim.segs[i];

    if (seg.length <= 0.0f)
      continue;

    prim.lead = std::min(prim.lead, i);
    rig.steps(
        at,
        seg,
        step,
        [&](const Motions::Step& s)
        {
          at = s.at;
          prim.samples.push_back({.ds = static_cast<float>(seg.gear) * s.ds,
                                  .p = s.at.position,
                                  .turn = s.at.heading});
          prim.dts.push_back(s.dt);
          prim.lengths.push_back(s.ds);
          return true;
        });
    prim.ends.push_back(prim.samples.size());
    prim.bend.push_back(std::max(std::abs(seg.k0), std::abs(seg.k1)));
  }
}

} // namespace

void primitivesInto(const Motions& rig, std::vector<Primitive>& out)
{
  std::size_t used = 0;
  // The next primitive, emptied, its buffers kept.
  const auto next = [&]() -> Primitive&
  {
    if (used == out.size())
      out.emplace_back();

    Primitive& p = out[used];
    p.bend.clear();
    p.dts.clear();
    p.ends.clear();
    p.lengths.clear();
    p.samples.clear();
    p.segs.clear();
    return p;
  };

  for (int gear : {1, -1})
  {
    if (!rig.mayDrive(gear))
      continue;

    next().segs.push_back({gear, STRAIGHT, 0.0f, 0.0f});
    ++used;

    for (std::size_t li = 0; li < TURN_LEVELS; ++li)
    {
      const Steering& st = rig.levels[li];
      const float deflection = turnPrimitive(st).deflection;

      for (int sense : {1, -1})
        if (st.turn(deflection, sense, gear, true, true, next().segs))
          ++used;
    }
  }

  out.resize(used);

  for (Primitive& p : out)
    tabulate(rig, p, rig.request.tunables.checkStep);
}

TurnPrimitive turnPrimitive(const Steering& steering)
{
  const float arc =
      std::max(0.0f, TURN_LENGTH - 2.0f * steering.clothoidLength());
  return {.arc = arc,
          .deflection = 2.0f * steering.clothoidTurn() + arc * steering.kappa(),
          .length = 2.0f * steering.clothoidLength() + arc};
}

} // namespace sfs::nav::vehicle
