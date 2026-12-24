#pragma once

#include "distanceTable.h"
#include "engine/core/util/minHeap.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "obstacleHeuristic.h"
#include "searchScratch.h"
#include "shots.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

/**
 * The built-in vehicle search, Nav2 Smac's hybrid A*: Dolgov et al.'s
 * continuous states binned on a lattice, grown by a fixed set of motion
 * primitives, guided by the larger of a distance table and an obstacle
 * heuristic, and finished by analytic shots. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * This thread's running totals of the search's parts, for a plan's stats:
 * the caller reads and resets them (takeProfTimes()).
 */
struct ProfTimes
{
  /** Milliseconds growing nodes, sampled. */
  double grow = 0.0;
  /** Nodes grown, the samples' count. */
  uint64_t growCalls = 0;
  /** Milliseconds in the heuristics, their tables' getting included. */
  double heur = 0.0;
  /** Milliseconds trying shots. */
  double shot = 0.0;
  /** Milliseconds getting the distance tables, read or made. */
  double tables = 0.0;
};

/**
 * Nav2 Smac's hybrid A* (Dolgov, Thrun, Montemerlo and Diebel 2010) over the
 * request's costmap, in the context's area, from its start to its goals: each
 * node a pose and its trailer's angle, binned by cell, heading and, towing,
 * the trailer's angle bin, the cheapest in a bin kept and a bin closed once
 * grown; grown by the primitives (primitives.h) walked by THE walk
 * (RigCheck::walk()), which checks, swings the trailer and prices them by
 * search cost, cusps included. Its heuristic is the weighted larger of the
 * distance table (distanceTable.h) and the plan's obstacle heuristic
 * (obstacleHeuristic.h), less its cost at the search's own target when that
 * is a pose along the plan's route. THE shots (shots.h) at Smac's schedule
 * finish it, the start's own first and uncapped.
 *
 * run() goes on from where the last call left it, up to a budget of nodes
 * grown in all, so the planner may double it. Its memory is the plan's
 * scratch, or the thread's when the context gives none, given back when it's
 * destroyed.
 */
class HybridAStar : public VehicleSearch
{
public:
  /**
   * A search set up for a plan: its root at the context's start.
   * @param context the rig, area, cells, start, goals and heuristic; its rig
   *   kept by reference
   */
  explicit HybridAStar(const SearchContext& context);
  HybridAStar(const HybridAStar&) = delete;
  /** Gives a scratch it took back to its thread. */
  ~HybridAStar() override;
  HybridAStar& operator=(const HybridAStar&) = delete;

  /**
   * The clear way so far, to the node the heuristic puts nearest a goal.
   * @return the way, with no goal
   */
  Way bestSoFar() const override;

  /**
   * What stands between the start and the goals when it's Exhausted: what
   * the nodes nearest a goal ran into.
   * @return the solids, each once
   */
  std::vector<Hit> blockers() const override;

  /**
   * The way found, its last shot included.
   * @return the way and its goal, an index into the context's goals; empty
   *   before it's Found
   */
  Way found() const override;

  /**
   * How many nodes it has grown.
   * @return the count
   */
  uint32_t grown() const override;

  /**
   * Whether a node's primitives would have left the search's area.
   * @return true when one would
   */
  bool leftArea() const override;

  /**
   * Searches on until a way is found, it's proven there's none in its area,
   * the budget of nodes grown in all is spent or the request is cancelled.
   * @param budget the most nodes grown in all, this call's and the earlier
   * @return Found, Exhausted, or Budget
   */
  Status run(uint32_t budget) override;

  /**
   * How many shots it has walked.
   * @return the count
   */
  uint32_t shots() const override;

  /**
   * Whether it has grown as many nodes as it may without coming nearer a goal.
   * @return true if it has
   */
  bool stalled() const override;

private:
  /** A pose the guide leads to. */
  struct Aim
  {
    /** Metres from it on to its goal. */
    float past = 0.0f;
    /** The pose. */
    Pose2 pose;
  };

  /**
   * A search using a scratch.
   * @param context the rig, area, cells, start, goals and heuristic
   * @param scratch the scratch it grows into
   * @param owned whether it took the scratch and gives it back
   */
  HybridAStar(const SearchContext& context, SearchScratch& scratch, bool owned);

  /** Sets what the guide leads to, m_aims, from the goals. */
  void aim();

  /**
   * A node's search bin: its cell, heading bin, trailer's angle bin when
   * towing, and gear.
   * @param n the node
   * @return the bin's key
   */
  uint64_t binOf(const SearchNode& n) const;

  /**
   * The way to a node from the root.
   * @param i the node
   * @param withShot whether the shot found from it ends it
   * @return the way
   */
  Way chainTo(int32_t i, bool withShot) const;

  /**
   * The weighted heuristic of a pose: the larger of the distance table's
   * length on the cheapest ground and the obstacle heuristic, less its cost
   * at the search's target; with a turning guide, its cost where that's more.
   * @param p the pose
   * @return cost; infinite where no 2D way reaches a goal
   */
  float hOf(Pose2 p);

  /**
   * Queues a node on the open heap.
   * @param i its index
   */
  void queue(uint32_t i);

  /**
   * Sets the search up once, before the first node is grown: its primitives,
   * its distance table and its root.
   */
  void ready();

  /**
   * Whether a node is due a shot by Nav2 Smac's schedule: more often as the
   * goal nears.
   * @param n the node
   * @return true when it is
   */
  bool shotDue(const SearchNode& n);

  /**
   * Tries THE shot from a node to each goal: a node's words are at most
   * shotReach long, the start's uncapped.
   * @param from the node
   * @param root whether it's the start's own shot
   * @return true when one is clear
   */
  bool shotsFrom(uint32_t from, bool root);

  /**
   * Whether a node has had its bin taken by a cheaper one since it was
   * queued.
   * @param i its index
   * @return true when it has
   */
  bool superseded(uint32_t i) const;

  /**
   * A walk set up to go on from a node.
   * @param n the node
   * @return the walk
   */
  RigCheck::Walk walkFrom(const SearchNode& n) const;

  /** What the guide leads to: the goals, or where a trailer lines up. */
  std::vector<Aim> m_aims;
  /** The search's bounds. */
  Rect m_area;
  /** Metres across a search bin. */
  float m_cell = 0.5f;
  /** The node nearest a goal by its heuristic. */
  int32_t m_closest = 0;
  /** How many nodes had been grown when the nearest was. */
  uint32_t m_closestGrown = 0;
  /** The heuristic's weight, at least 1. */
  float m_epsilon = 1.0f;
  /** The node the way found leaves from by its shot; -1 before. */
  int32_t m_found = -1;
  /** The goal the way found reaches, in m_goals; -1 before. */
  int m_goal = -1;
  /** The poses it searches to. */
  std::span<const Goal> m_goals;
  /** How many nodes it has grown. */
  uint32_t m_grown = 0;
  /** Heading bins round the circle. */
  int m_headingBins = 72;
  /** Whether a node's primitives would have left the search's area. */
  bool m_leftArea = false;
  /**
   * Per goal, whether each of its straight ins (Shots::shoot()) is clear: 0 not
   * yet walked, 1 clear, -1 not.
   */
  std::vector<int8_t> m_linedIn;
  /** The plan's obstacle heuristic; null for none. */
  ObstacleHeuristic* m_obstacle = nullptr;
  /** The obstacle heuristic's cost at the search's target, taken off it. */
  float m_obstacleBase = 0.0f;
  /** The open heap, over the scratch's storage. */
  MinHeap<OpenItem> m_open;
  /** Whether it took its scratch and gives it back. */
  bool m_owned = false;
  /** Whether ready() has run. */
  bool m_ready = false;
  /** The plan. */
  const PlanRequest& m_request;
  /** THE check of every motion. */
  const RigCheck& m_rig;
  /** The scratch it grows into. */
  SearchScratch& m_scratch;
  /** Metres: the closest any node has come to a goal, for shotDue(). */
  float m_shotClosest = 0.0f;
  /** Nodes until the next shot is due. */
  int m_shotIn = 0;
  /** Metres: the most a node's shot reaches, straight and along its word. */
  float m_shotReach = 0.0f;
  /** THE shots, over the scratch. */
  Shots m_shots;
  /** The most nodes grown in a row coming no nearer a goal; 0 for no limit. */
  uint32_t m_stall = 0;
  /** The shapes the plan's start stands touching, for its way out; null for
   * none. */
  std::shared_ptr<const std::vector<Overlap>> m_startIn;
  /** The rig's distance table; null with a goal test. */
  std::shared_ptr<const DistanceTable> m_table;
  /** Whether the rig tows a trailer. */
  bool m_towing = false;
  /** The turning guide it's led by; null for none. */
  const TurningGuide* m_turning = nullptr;
};

/**
 * This thread's running totals of the search's parts.
 * @return the totals, which the caller may read and reset
 */
ProfTimes& profTimes();

/**
 * This thread's running totals, reset.
 * @return the totals before
 */
ProfTimes takeProfTimes();

} // namespace sfs::nav::vehicle
