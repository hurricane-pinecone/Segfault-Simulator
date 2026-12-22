#pragma once

#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <vector>

/**
 * The built-in search's motion primitives (hybridAStar.cpp), Nav2 Smac's
 * motion table: in each gear the search may drive, a straight and arcs left
 * and right at full lock and at half lock. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * One motion primitive: a straight or an arc in a gear, from the origin facing
 * +X. The search grows a node by driving it with the one walk
 * (RigCheck::walk()), which checks it, swings the trailer by THE hitch model
 * and prices it.
 */
struct Primitive
{
  /** Its gear, its segment's. */
  int gear = 1;
  /** Its one segment. */
  Segment seg;
};

/**
 * Radians an arc primitive turns through by Nav2 Smac's chord rule: the
 * fewest whole heading bins whose chord on the arc's circle is at least
 * sqrt(2) cells, so every primitive leaves the cell it starts in.
 * @param radius the arc's radius, metres
 * @param cell the search's cell, metres
 * @param headingBin the search's heading bin, radians
 * @return radians, a whole number of bins, at least one and at most half a
 *   turn
 */
float chordTurn(float radius, float cell, float headingBin);

/**
 * The search's primitives: in each gear it may drive (forward, and backing
 * unless `forwardOnly`), a straight as long as the full-lock arc's chord, and
 * arcs left and right at full lock (`minRadius`) and at half lock (twice it,
 * Smac's primitive interpolation), each turning by chordTurn(). Laid into
 * `out` in a fixed order, its room kept, so a search laying them again
 * allocates nothing.
 * @param minRadius the tightest turn, metres
 * @param cell the search's cell, metres
 * @param headingBin the search's heading bin, radians
 * @param forwardOnly whether only forward primitives are laid
 * @param out given the primitives, in place of what it held
 */
void primitivesInto(float minRadius,
                    float cell,
                    float headingBin,
                    bool forwardOnly,
                    std::vector<Primitive>& out);

} // namespace sfs::nav::vehicle
