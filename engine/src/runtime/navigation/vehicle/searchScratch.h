#pragma once

#include "engine/core/util/flatHashMap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "heuristic.h"
#include "primitives.h"

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * The built-in search's memory (hybridAStar.cpp), reused from one search to
 * the next on a thread. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/** A pose the search has reached. */
struct SearchNode
{
  /**
   * Which of the way's start shapes a step has been clear of, as
   * Motions::Walk::cleared keeps them.
   */
  uint64_t cleared = 0;
  /** Metres left to get out of a touch it started in. */
  float escape = 0.0f;
  /** Seconds to it from the start. */
  float g = 0.0f;
  /** The gear it came in, 0 for the root. */
  int gear = 0;
  /** Its heuristic's seconds to the goal, weighted. */
  float h = 0.0f;
  /** The trailer's angle on its hitch. */
  float hitch = 0.0f;
  /** Its search bin, as binKeyOf() gives it. */
  uint64_t key = 0;
  /** The node it was grown from; -1 for the root. */
  int32_t parent = -1;
  /** Where it is. */
  Pose2 pose;
  /** The primitive it came by: -1 for the root. */
  int32_t prim = -1;
  /** m/s it's going there, as its way priced it (Motions::Walk::speed). */
  float speed = 0.0f;
};

/**
 * An open node: its f, its g and its index. The least f pops first; of equal
 * f, the larger g, the one further along and nearer the goal; then the lower
 * index, so pops are total.
 */
struct OpenItem
{
  /**
   * Whether this one pops after another.
   * @param o the other
   * @return true when it does
   */
  inline bool operator>(const OpenItem& o) const
  {
    if (f != o.f)
      return f > o.f;

    if (g != o.g)
      return g < o.g;

    return i > o.i;
  }

  /** Its g plus its weighted h. */
  float f = 0.0f;
  /** Seconds to it from the start. */
  float g = 0.0f;
  /** Its index in the search's nodes. */
  uint32_t i = 0;
};

/**
 * Everything a search grows into, kept on its thread when it's done for the
 * next to reuse: once a thread's searches have grown it, they allocate nothing
 * for it. A search takes one with take() and gives it back with give(), which
 * empties every field. A thread keeps at most one, and none larger than
 * MAX_KEPT_SCRATCH_BYTES, so one huge search doesn't hold its memory for
 * good.
 *
 * Its layout: the nodes, the open heap's storage and the bins are each one
 * contiguous block, grown by doubling.
 */
struct SearchScratch
{
  /**
   * About how many bytes its buffers hold.
   * @return the bytes
   */
  std::size_t bytes() const;

  /** Empties every field, keeping their room. */
  void clear();

  /**
   * Gives a scratch back to this thread's spares, or frees it if the thread
   * has enough, it's too large to keep, or the thread is ending.
   * @param scratch the scratch, taken with take()
   */
  static void give(SearchScratch* scratch);

  /**
   * A scratch from this thread's spares, or a new one, empty either way.
   * @return the scratch, to give back with give()
   */
  static SearchScratch* take();

  /** The cheapest node in each search bin. */
  FlatHashMap<uint64_t, uint32_t> best;
  /** The search's heuristic. */
  Heuristic heur;
  /** grow()'s scratch: the trailer's angles. */
  std::vector<float> hitches;
  /** Every pose reached, the root first. */
  std::vector<SearchNode> nodes;
  /** The open heap's storage, the least f first. */
  std::vector<OpenItem> open;
  /** grow()'s scratch: the poses. */
  std::vector<Pose2> poses;
  /** The motions grown from each pose. */
  std::vector<Primitive> prims;
  /** The goals' poses. */
  std::vector<Pose2> seeds;
  /** The way found's last stretch, the shot into its goal. */
  std::vector<Segment> shot;
  /** The search bins shots have been tried from. */
  FlatHashSet<uint64_t> shotFrom;
  /**
   * The cheapest clear shot priced above its bound (HybridAStar::tryShots()),
   * kept for when none comes within it.
   */
  std::vector<Segment> spare;
  /**
   * The solids sealing the goals off when the 2D relaxation found them out
   * of reach in the window (ObstacleHeuristic::sealedFrom()), nearest the start
   * first.
   */
  std::vector<Space::Hit> walls;
  /** A shot to a goal's lined-up pose and the straight in, laid end to end. */
  std::vector<Segment> whole;
  /** The shots' word lists, laid out flat. */
  Motions::WordList wordLists[2];
};

} // namespace sfs::nav::vehicle
