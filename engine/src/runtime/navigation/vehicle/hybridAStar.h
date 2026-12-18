#pragma once

#include "engine/core/util/minHeap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "freeSpaceTable.h"
#include "heuristic2d.h"
#include "primitives.h"
#include "searchScratch.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

/**
 * The built-in window search, as the planner registers it: the search in
 * hybridAStar.cpp, its shots in shots.cpp. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * Where a thread's searches spend their time, in milliseconds, for PlanStats.
 */
struct ProfTimes
{
  /** Growing primitives from nodes, their checks and prices among it. */
  double grow = 0.0;
  /** Calls to grow a primitive, counted to time one in 8. */
  uint64_t growCalls = 0;
  /** Building heuristics. */
  double heur = 0.0;
  /** Reading nodes' heuristics. */
  double lookups = 0.0;
  /** Heuristic reads, counted to time one in 8. */
  uint64_t lookupCalls = 0;
  /** Trying shots. */
  double shot = 0.0;
  /**
   * Getting free-space tables, made, read or waited for, within `heur`: off
   * the plan's own clock, as one is made only once.
   */
  double tables = 0.0;
};

/**
 * Hybrid A* over continuous-curvature motions, with analytic
 * continuous-curvature shots to the goal tried more often as it nears, after
 * Dolgov, Thrun, Montemerlo and Diebel, "Path Planning for Autonomous
 * Vehicles in Unknown Semi-structured Environments", IJRR 2010. It searches
 * one window, the planner's repair of a stretch its drivable curves can't
 * drive, weighted by Tunables::epsilon (Pohl 1970), and takes the first way
 * it finds to a goal. Its guide is the most of the rig's free-space table
 * (FreeSpaceTable) and the obstacle heuristic, the 2D time round what's solid
 * (ObstacleHeuristic), as Nav2 Smac's.
 * Resumable: run() grows poses up to a budget and stops; run() again with
 * more goes on where it stopped. What it grows into is a SearchScratch, its
 * thread's to reuse once it's done.
 */
class HybridAStar : public VehicleSearch
{
public:
  /**
   * Sets the search up from where the context's request starts.
   * @param ctx the vehicle, the window, and what one plan's windows share
   */
  explicit HybridAStar(const SearchContext& ctx);

  HybridAStar(const HybridAStar&) = delete;

  ~HybridAStar() override;

  HybridAStar& operator=(const HybridAStar&) = delete;

  Way bestSoFar() const override;

  /**
   * What hems it in: what the motions out of the poses nearest the goal by
   * the heuristic run into, a handful, each collider once.
   * @return the solids met
   */
  std::vector<Space::Hit> blockers() const override;

  Way found() const override;

  uint32_t grown() const override;

  bool leftArea() const override;

  Status run(uint32_t budget) override;

  uint32_t shots() const override;

private:
  /**
   * Sets the search up in a scratch.
   * @param ctx the vehicle, the window, and what one plan's windows share
   * @param scratch what it grows into, SearchScratch::take()'s
   */
  HybridAStar(const SearchContext& ctx, SearchScratch& scratch);

  /**
   * A node's search bin: its cell, heading, trailer angle and gear.
   * @param n the node
   * @return the bin's key
   */
  uint64_t binOf(const SearchNode& n) const;

  /**
   * The way to a node: the primitives' segments, and the shot into the goal
   * when it's the way found.
   * @param i the node
   * @param withShot whether the way found's shot into its goal is added
   * @return the way
   */
  Way chainTo(int32_t i, bool withShot) const;

  /**
   * The node a walk from another gets to.
   * @param from the node walked from
   * @param w the walk, carried on from `from`; its end is the node's pose
   * @param prim the primitive it came by, as SearchNode::prim
   * @return the node, its heuristic and bin not yet set
   */
  SearchNode childOf(uint32_t from, const Motions::Walk& w, int32_t prim) const;

  /**
   * Drives a primitive from a node: its poses from the table, checked and
   * priced as Motions::walk() does, by the same functions.
   * @param n the node
   * @param f the way it faces
   * @param l its left
   * @param prim the primitive
   * @param w the walk, carried on from the node; its end is the new pose
   * @return false if the primitive touches, passes the trailer's limits or
   * meets barred ground
   */
  bool grow(const SearchNode& n,
            glm::vec2 f,
            glm::vec2 l,
            const Primitive& prim,
            Motions::Walk& w);

  /**
   * A node's guide, weighted: the most of the obstacle heuristic's time
   * round what's solid, with the time it loses getting up to speed from its
   * own on the way left (VehicleModel::speedUpSeconds(), over the obstacle
   * heuristic's way, never shorter than the straight line to the nearest
   * goal), and the free-space table's time to the nearest goal from its pose
   * and trailer angle, which is nothing beyond the table.
   * @param n the node
   * @return seconds times Tunables::epsilon
   */
  float hOf(const SearchNode& n) const;

  /**
   * Takes a shot that gets to a goal as the way found.
   * @param from the node shot from
   * @param word the shot
   * @param gi the goal it gets to
   */
  void offer(uint32_t from, std::span<const Segment> word, int gi);

  /**
   * Whether a word is worth checking: its reference point never in a cell
   * where it certainly touches. It's cheap, with no boxes and no trailer.
   * @param from where the word starts
   * @param word the word
   * @return false when it certainly touches
   */
  bool plausible(Pose2 from, std::span<const Segment> word) const;

  /**
   * Queues a node to grow, by its f.
   * @param i the node, its heuristic set
   */
  void queue(uint32_t i);

  /**
   * Builds the heuristic and the primitives, and queues the start: only once
   * a search is needed, so a way the first shot finds costs neither.
   */
  void ready();

  /**
   * Whether a shot is due from a node grown, by the shots' schedule, counted
   * down as it's asked.
   * @param n the node
   * @return true when shots are to be tried from it
   */
  bool shotDue(const SearchNode& n);

  /**
   * Walks a shot from a node with the one check: it gets to the goal clear,
   * its trailer at an angle the goal takes, cheaper than the cheapest so far.
   * @param n the node shot from
   * @param word the shot
   * @param g the goal
   * @param cheapest the cheapest clear shot's cost so far
   * @param w the walk, its cost the shot's
   * @return true when the shot is taken
   */
  bool shotWalk(const SearchNode& n,
                std::span<const Segment> word,
                const Goal& g,
                float cheapest,
                Motions::Walk& w) const;

  /**
   * Keeps a clear shot priced above its bound as the spare way, when it's
   * the cheapest such so far.
   * @param from the node shot from
   * @param word the shot
   * @param gi the goal it gets to
   * @param cost the way's whole cost, the node's and the shot's
   */
  void spare(uint32_t from, std::span<const Segment> word, int gi, float cost);

  /**
   * Whether a node has lost its bin to a cheaper pose since it was queued.
   * @param i the node
   * @return true when a cheaper pose holds its bin
   */
  bool superseded(uint32_t i) const;

  /**
   * Takes the spare shot as the way found, if there's one.
   * @return true when there was one
   */
  bool takeSpare();

  /**
   * Shoots from a node at the goals, the quickest few words to each, taking
   * the cheapest that gets there clear, in the gear and with the trailer's
   * angle the goal asks for. Near a goal, words with cusps are laid too, and
   * a goal hemmed in is shot at by way of its lined-up pose, a turn or two
   * out, and the straight in. It shoots once per search bin. A shot is taken
   * only within the search's bound, its price at most the node's weighted
   * heuristic (or epsilon times its quickest word's, before the heuristic is
   * built), so the way stays within epsilon of the best; one above it is
   * kept as the spare.
   * @param from the node shot from
   * @return true when a shot became the way found
   */
  bool tryShots(uint32_t from);

  /**
   * A walk carried on from a node.
   * @param n the node
   * @return the walk, its hitch, gear, escape and start shapes the node's
   */
  Motions::Walk walkFrom(const SearchNode& n) const;

  /** The window the search keeps within. */
  Rect m_area;
  /** The plan's cache, SearchContext::kept. */
  HeuristicCache* m_cache = nullptr;
  /** The node with the least heuristic: the clear way so far. */
  int32_t m_closest = 0;
  /** The node the way found ends at, or shoots from; -1 for none yet. */
  int32_t m_found = -1;
  /** The goal the way found reaches. */
  int m_goal = -1;
  /** Poses grown so far. */
  uint32_t m_grown = 0;
  /** Whether a motion left the window. */
  bool m_leftArea = false;
  /**
   * Each goal's straight in from its lined-up pose, forward and backing:
   * 1 clear, -1 not, 0 not yet walked.
   */
  std::vector<int8_t> m_linedIn;
  /** The poses waiting to be grown, the least f first, in the scratch. */
  MinHeap<OpenItem> m_open;
  /** Whether ready() has run. */
  bool m_ready = false;
  /** The plan. */
  const PlanRequest& m_request;
  /** The plan's vehicle, its space and costs. */
  const Motions& m_rig;
  /** Everything it grows into, its thread's to reuse once it's done. */
  SearchScratch& m_scratch;
  /**
   * Whether the 2D relaxation found the goals sealed off from the start
   * within the window (ObstacleHeuristic::sealedFrom()), so nothing is grown.
   */
  bool m_sealed = false;
  /** Metres the closest pose grown so far came to a goal. */
  float m_shotClosest = INF;
  /** Poses to grow before the next shot, the one grown now among them. */
  int m_shotIn = 0;
  /** Shots tried. */
  uint32_t m_shots = 0;
  /** The spare way's whole cost; infinite with none. */
  float m_spareCost = INF;
  /** The node the spare shot is from; -1 for none. */
  int32_t m_spareFrom = -1;
  /** The goal the spare shot gets to. */
  int m_spareGoal = -1;
  /**
   * The shapes the way stood touching where it starts, given to every walk
   * from a node; null when it starts clear.
   */
  std::shared_ptr<const std::vector<Space::Overlap>> m_startIn;
  /**
   * Each goal's free-space table, shared by every plan of a rig alike
   * (FreeSpaceTable::shared()); empty for a goal region.
   */
  std::vector<std::shared_ptr<const FreeSpaceTable>> m_tables;
  /** Whether the trailer's angle is binned too. */
  bool m_towing = false;
};

/**
 * This thread's searches' times since takeProfTimes() last handed them over.
 * @return the times, to add to
 */
ProfTimes& profTimes();

/**
 * Hands over where this thread's searches spent their time since the last
 * call, for PlanStats, and starts counting afresh.
 * @return the times
 */
ProfTimes takeProfTimes();

} // namespace sfs::nav::vehicle
