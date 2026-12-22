#pragma once

#include "engine/core/util/flatHashMap.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "obstacleHeuristic.h"
#include "primitives.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

/**
 * A plan's memory (routedSearch.cpp, hybridAStar.cpp, shots.cpp), reused from
 * one plan to the next on a thread. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/** A pose the search has reached: Dolgov's continuous state per node. */
struct SearchNode
{
  /**
   * Which of the way's start shapes a step has been clear of, as
   * RigCheck::Walk::cleared keeps them.
   */
  uint64_t cleared = 0;
  /** Metres left to get out of a touch it started in. */
  float escape = 0.0f;
  /** The search cost to it from the start. */
  float g = 0.0f;
  /** The gear it came in, 0 for the root. */
  int gear = 0;
  /** Its heuristic's cost to the goal, weighted. */
  float h = 0.0f;
  /** The trailer's angle on its hitch, as THE hitch model integrated it. */
  float hitch = 0.0f;
  /** Its search bin's key. */
  uint64_t key = 0;
  /** The node it was grown from; -1 for the root. */
  int32_t parent = -1;
  /** Where it is. */
  Pose2 pose;
  /** The primitive it came by: -1 for the root. */
  int32_t prim = -1;
};

/**
 * An open node: its f, its h and its index. The least f pops first; of equal
 * f, the lower h, the one nearer the goal; then the lower index, so pops are
 * total and the same on any thread.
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

    if (h != o.h)
      return h > o.h;

    return i > o.i;
  }

  /** Its g plus its weighted h. */
  float f = 0.0f;
  /** Its weighted h. */
  float h = 0.0f;
  /** Its index in the search's nodes. */
  uint32_t i = 0;
};

/**
 * Words laid out flat, with no allocation per word once its buffers have
 * grown: word i is at(i), cheapest first.
 */
struct WordList
{
  /** A word: its rough cost and where its segments are. */
  struct Entry
  {
    /** Its segments' count. */
    uint32_t count = 0;
    /** Its rough search cost, on the cheapest ground and with no room priced.
     */
    float estimate = 0.0f;
    /** Its first segment's index in segs. */
    uint32_t first = 0;
    /** The steering level it is laid at: its index in SearchScratch::levels. */
    uint32_t level = 0;
  };

  /**
   * A word.
   * @param i its place, cheapest first
   * @return its segments
   */
  inline std::span<const Segment> at(std::size_t i) const
  {
    return {segs.data() + order[i].first, order[i].count};
  }

  /** Empties it, keeping its room. */
  inline void clear()
  {
    order.clear();
    segs.clear();
  }

  /**
   * How many words there are.
   * @return the count
   */
  inline std::size_t size() const { return order.size(); }

  /** The words, cheapest first. */
  std::vector<Entry> order;
  /** Every word's segments, one after another. */
  std::vector<Segment> segs;
};

/**
 * Everything a plan's tiers and searches grow into, kept on its thread when
 * it's done for the next to reuse: once a thread's plans have grown it, they
 * allocate nothing for it. A plan takes one with take() and gives it back
 * with give(), which empties every field; each search of the plan empties
 * only its own (clearSearch()). A thread keeps at most one, and none larger
 * than MAX_KEPT_SCRATCH_BYTES, so one huge search doesn't hold its memory for
 * good.
 *
 * Its layout: the nodes, the open heap's storage and the bins are each one
 * contiguous block, grown by doubling; the obstacle heuristic's arrays are
 * flat over its cells.
 */
struct SearchScratch
{
  /**
   * About how many bytes its buffers hold.
   * @return the bytes
   */
  std::size_t bytes() const;

  /**
   * Empties every field, keeping their room: clearSearch(), and the steering
   * levels, the route and its passages' scratch.
   */
  void clear();

  /**
   * Empties what one search grows into, keeping their room and what the
   * plan's other searches share: its steering levels, its route and the
   * thread's obstacle heuristic.
   */
  void clearSearch();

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
  /** The goals' poses, as the obstacle heuristic is seeded with them. */
  std::vector<Pose2> goalPoses;
  /**
   * The thread's obstacle heuristic, for plans with no keep of their own or
   * whose keep another plan holds: its arrays are kept across clear().
   */
  std::unique_ptr<ObstacleHeuristic> heuristic;
  /** The steering levels the shots' words are laid at, tightest first. */
  std::vector<Steering> levels;
  /**
   * The route's corners as they're lined up through its narrow passages and
   * for backing into its goal.
   */
  std::vector<RouteCorner> lined;
  /** Every pose reached, the root first. */
  std::vector<SearchNode> nodes;
  /** The open heap's storage, the least f first. */
  std::vector<OpenItem> open;
  /** The route's points over a stretch the costmap finds may be narrow. */
  std::vector<glm::vec2> passage;
  /** The motions grown from each pose. */
  std::vector<Primitive> prims;
  /** The plan's coarse route: its corners, the start first and a goal last. */
  std::vector<RouteCorner> route;
  /** The way found's last stretch, the shot into its goal. */
  std::vector<Segment> shot;
  /** The solids either side of a narrow passage, as it's measured. */
  std::vector<const Shape*> sides;
  /** The search bins shots have been tried from. */
  FlatHashSet<uint64_t> shotFrom;
  /** A shot to a goal's lined-up pose and the straight in, laid end to end. */
  std::vector<Segment> whole;
  /** The shots' word lists, laid out flat: to a goal, and to its lined-up pose.
   */
  WordList wordLists[2];
};

} // namespace sfs::nav::vehicle
