#include "primitives.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sfs::nav::vehicle
{

float chordTurn(float radius, float cell, float headingBin)
{
  const float bin = std::max(headingBin, 1e-3f);
  const float r = std::max(radius, 1e-3f);
  const float chord = SQRT2 * std::max(cell, 1e-3f);

  // A chord longer than the circle's diameter is never reached: half a turn
  // is the most an arc primitive turns.
  const int most = std::max(1, static_cast<int>(std::floor(PI / bin)));
  int bins = 1;

  while (bins < most &&
         2.0f * r * std::sin(0.5f * static_cast<float>(bins) * bin) < chord)
    ++bins;

  return static_cast<float>(bins) * bin;
}

void primitivesInto(float minRadius,
                    float cell,
                    float headingBin,
                    bool forwardOnly,
                    std::vector<Primitive>& out)
{
  out.clear();
  const float full = std::max(minRadius, 1e-3f);
  const float fullTurn = chordTurn(full, cell, headingBin);
  const float half = 2.0f * full;
  const float halfTurn = chordTurn(half, cell, headingBin);
  const float straight = 2.0f * full * std::sin(0.5f * fullTurn);

  for (const int gear : {1, -1})
  {
    if (gear < 0 && forwardOnly)
      continue;

    out.push_back({.gear = gear, .seg = {gear, straight, 0.0f, 0.0f}});

    for (const float sense : {1.0f, -1.0f})
    {
      out.push_back(
          {.gear = gear,
           .seg = {gear, full * fullTurn, sense / full, sense / full}});
      out.push_back(
          {.gear = gear,
           .seg = {gear, half * halfTurn, sense / half, sense / half}});
    }
  }
}

} // namespace sfs::nav::vehicle
