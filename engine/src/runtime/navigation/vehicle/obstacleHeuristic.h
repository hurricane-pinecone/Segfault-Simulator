#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

/**
 * The search's obstacle heuristic (hybridAStar.cpp), Nav2 Smac's
 * obstacle_heuristic built as Silver's Reverse Resumable A*. Internal to the
 * vehicle planner.
 */
namespace sfs::nav::vehicle
{

class RigCheck;

/** A corner of a plan's coarse route (ObstacleHeuristic::routeInto()). */
struct RouteCorner
{
  /**
   * Whether it's the pose the rig backs into a goal from, where the goal is
   * in a narrow passage too narrow to turn round in, facing out: the leg from
   * it to the next corner, the goal, is one leg backing, never curved past
   * nor searched through.
   */
  bool backIn = false;
  /** Where it is, and the route's heading there. */
  Pose2 pose;
  /**
   * The room the route's legs pay for from its start to here: metres times
   * the rig's inflation along them, facing along each (RigCheck::walk()'s
   * measure), as the two-tier planner lays it; 0 until then.
   */
  float room = 0.0f;
  /** Metres along the route from its start. */
  float s = 0.0f;
  /**
   * Whether it's the pose the rig lines up at before a narrow passage: the
   * leg from it to the next corner, the pose past the passage, is driven
   * straight, never curved past nor searched through.
   */
  bool through = false;
};

/**
 * Turns a corner of a route, between two others, to face the mean of its two
 * legs' directions, as the route lays its corners.
 * @param route the route's corners
 * @param k the corner, neither the first nor the last
 */
void faceCorner(std::vector<RouteCorner>& route, std::size_t k);

/**
 * The cost of the cheapest 2D way from a point to the nearest goal over the
 * costmap, the rig taken as its reference point kept its inscribed radius off
 * every solid: an 8-connected search from the goals toward the start (Silver,
 * Cooperative Pathfinding, 2005), each step its length times the least the
 * ground costs there and the least the inflation can cost there (Nav2 Smac's
 * cost-aware obstacle heuristic). It's lazy: a point's cell settled already
 * is read; one that isn't resumes the search until it is, so a trip costs
 * only the cells its corridor touches. Its cells' prices are laid a block at
 * a time as the search first comes to them.
 *
 * A cell is shut only where the reference point anywhere in it surely
 * touches a solid, or stands on ground barred all over it, so every pose the
 * rig can reach is in a cell it reaches: a start it can't reach is out of
 * reach of every way of the rig too, the 2D relaxation's proof of Blocked.
 *
 * Memory: a page of cells (each one's price, cost and state) for each block
 * the search comes to, so it's what a trip passes that's stored, never the
 * whole of a wide map; each block's stamp and page; a binary heap and the list
 * of settled cells. All are reused, so a new search allocates nothing once
 * they've grown. One serves one plan at a time.
 */
class ObstacleHeuristic
{
public:
  /**
   * The cost from a point to the nearest goal, resuming the search until its
   * cell is settled: a lower bound on the search's cost from a pose there,
   * its cell's settled cost less what an 8-connected way overstates.
   * @param p the point
   * @return cost, metres times penalties; 0 with no goal in its area;
   *   infinite where no 2D way reaches or outside its area
   */
  float at(glm::vec2 p);

  /**
   * What hems the goals in when the start is out of their reach: the solids
   * along the shut cells bordering those the goals reach, the nearest the
   * start first, each entity once.
   * @param out given the solids, BLOCKER_MOST at most
   */
  void blockersInto(std::vector<Hit>& out) const;

  /**
   * About how many bytes its arrays hold.
   * @return the bytes
   */
  std::size_t bytes() const;

  /**
   * Whether a point is in its area.
   * @param p the point
   * @return true inside
   */
  inline bool contains(glm::vec2 p) const { return m_grid.indexOf(p) >= 0; }

  /**
   * Sets the search up afresh for a plan, its arrays reused, or keeps what
   * it has settled when it was set up for the same rig, area, goals, costmap
   * and costs, only aimed at a new start: Smac's cached obstacle heuristic.
   * @param rig the plan's rig, its costmap, overlay and costs; kept by
   *   reference until the next reset()
   * @param area the plan's bounds
   * @param cell metres across a cell
   * @param goals the goals' poses
   * @param start where the way starts, the search's aim
   * @param startTouching whether the rig stands touching something there:
   *   the cells within reach of a way out are then all open, and the search
   *   is never kept for another start
   */
  void reset(const RigCheck& rig,
             const Rect& area,
             float cell,
             std::span<const Pose2> goals,
             glm::vec2 start,
             bool startTouching);

  /**
   * The coarse route from a pose to the goal its field reaches it from, the
   * two-tier planner's tier 2: the field's descent, each settled cell to the
   * settled neighbour its cost came from, simplified to its corners by line
   * of sight over the same cells (Theta*'s test on a weighted grid, Nash,
   * Daniel, Koenig and Felner 2010): a corner's next cells are skipped while
   * the straight line to them crosses only open cells and costs no more, at
   * the cells' own prices, than the route between them. Each corner faces
   * the mean of its two legs' directions; the first is the start, the last
   * the goal's pose.
   * @param start where the way starts, its pose the first corner
   * @param goals the goals' poses, as reset() was given them
   * @param out given the corners, in place of what it held
   * @return the index in `goals` of the goal it ends at; -1 when no 2D way
   *   reaches the start
   */
  int routeInto(Pose2 start,
                std::span<const Pose2> goals,
                std::vector<RouteCorner>& out);

  /**
   * How many cells it has settled since it was set up afresh.
   * @return the count
   */
  inline uint32_t settled() const
  {
    return static_cast<uint32_t>(m_closed.size());
  }

  /**
   * The widest a rig's cells may be with a thin solid, a fence's rail, still
   * shutting the cells along it: a cell is shut only where the rig touches
   * from anywhere in it, so past this a way steps over the fence.
   * @param rig the rig
   * @return metres across a cell
   */
  static float widestCell(const RigCheck& rig);

  /** The most blockers blockersInto() hands back. */
  static constexpr std::size_t BLOCKER_MOST = 8;

private:
  /** What the search has made of a cell. */
  enum class CellState : uint8_t
  {
    /** Not reached. */
    Fresh,
    /** Reached, its cost not yet known to be the least. */
    Open,
    /** Its cost is the least. */
    Settled,
  };

  /** A cell the search has come to. */
  struct Cell
  {
    /** Its cost so far, once it's reached. */
    float g = 0.0f;
    /** Its price per metre; infinite where shut. */
    float price = 0.0f;
    /** What the search has made of it. */
    CellState state = CellState::Fresh;
  };

  /** What a field was set up for, to know one that may be kept. */
  struct Made
  {
    bool operator==(const Made&) const = default;

    /** The plan's bounds. */
    Rect area;
    /** Metres across a cell, as asked. */
    float cell = 0.0f;
    /** The cost layer the prices were laid from. */
    const CostLayer* cost = nullptr;
    /** The rig's cost penalty. */
    float costPenalty = 0.0f;
    /** The inflation's fall-off. */
    float costScaling = 0.0f;
    /** The least the ground costs. */
    float floor = 0.0f;
    /** The rig's inscribed radius. */
    float inscribed = 0.0f;
    /** The costmap the prices were laid from. */
    const CostmapSnapshot* map = nullptr;
    /** The costmap's revision. */
    uint64_t mapRevision = 0;
    /** The mode the rig is driven in. */
    int mode = 0;
    /** The overlay the prices were laid from. */
    const Overlay* overlay = nullptr;
    /** The room the inflation reaches. */
    float room = 0.0f;
    /** The rig's top. */
    float top = 0.0f;
  };

  /** An open cell: its f, its cost and its index. */
  struct Open
  {
    /**
     * Whether this one pops after another: the larger f, then the smaller
     * cost, then the larger index, so pops are total.
     * @param o the other
     * @return true when it does
     */
    inline bool operator>(const Open& o) const
    {
      if (f != o.f)
        return f > o.f;

      if (g != o.g)
        return g < o.g;

      return cell > o.cell;
    }

    /** Its index. */
    uint32_t cell = 0;
    /** Its cost plus the least from it to the start. */
    float f = 0.0f;
    /** Its cost so far. */
    float g = 0.0f;
  };

  /** Cells across a block, whose prices are laid at once. */
  static constexpr int BLOCK = 32;

  /** A block's cells, row by row. */
  using Page = std::array<Cell, static_cast<std::size_t>(BLOCK) * BLOCK>;

  /**
   * The block a cell is in.
   * @param x its column
   * @param y its row
   * @return the block's index
   */
  inline std::size_t blockOf(int x, int y) const
  {
    return static_cast<std::size_t>(y / BLOCK) *
               static_cast<std::size_t>(m_blocksW) +
           static_cast<std::size_t>(x / BLOCK);
  }

  /**
   * A cell, its block laid if it isn't yet.
   * @param index its index
   * @return the cell; it stays where it is until the next reset()
   */
  inline Cell& cellAt(uint32_t index)
  {
    const auto w = static_cast<uint32_t>(m_grid.w);
    return cellAt(static_cast<int>(index % w), static_cast<int>(index / w));
  }

  /**
   * A cell, its block laid if it isn't yet.
   * @param x its column
   * @param y its row
   * @return the cell; it stays where it is until the next reset()
   */
  inline Cell& cellAt(int x, int y)
  {
    const std::size_t block = blockOf(x, y);

    if (m_blockStamp[block] != m_stamp)
      layBlock(block);

    return (*m_pages[m_blockPage[block]])[inPage(x, y)];
  }

  /**
   * Where a cell is in its block's page.
   * @param x its column
   * @param y its row
   * @return the index there
   */
  static inline std::size_t inPage(int x, int y)
  {
    return static_cast<std::size_t>(y % BLOCK) * BLOCK +
           static_cast<std::size_t>(x % BLOCK);
  }

  /**
   * A cell whose block may not be laid.
   * @param x its column
   * @param y its row
   * @return the cell; null where its block isn't laid
   */
  inline const Cell* laidAt(int x, int y) const
  {
    const std::size_t block = blockOf(x, y);
    return m_blockStamp[block] == m_stamp
               ? &(*m_pages[m_blockPage[block]])[inPage(x, y)]
               : nullptr;
  }

  /**
   * A cell's price per metre: the least the ground costs anywhere in it
   * times one and the cost penalty times the least the inflation is there,
   * at the most clearance the rig's inscribed disc round its reference point
   * can have in it; infinite where the reference point anywhere in it surely
   * touches, but within a way out's reach of a start it stands touching at.
   * @param x its column
   * @param y its row
   * @param ground the least the ground costs in it (RigCheck::groundBounds())
   * @return the price
   */
  float cellPrice(int x, int y, float ground) const;

  /**
   * Gives a block of cells a page, their prices laid and none of them reached.
   * @param block its index
   */
  void layBlock(std::size_t block);

  /**
   * Whether the start's cells, laid again for a new start, open any the
   * kept field shut: the escape rule's reach round the start differs.
   * @param start the new start
   * @return true when the kept field can't serve it
   */
  bool opensNearStart(glm::vec2 start);

  /**
   * Resumes the search until a cell is settled or nothing is left to settle.
   * @param target the cell's index
   */
  void settle(uint32_t target);

  /**
   * Whether the straight line between two points crosses only open cells and
   * costs, at their prices, no more than `most`: the route's line of sight.
   * @param a where from
   * @param b where to
   * @param most the route's own cost between them
   * @return true when it does
   */
  bool sight(glm::vec2 a, glm::vec2 b, float most);

  /**
   * The least cost from a cell to the start, the search's aim: its octile
   * distance on the cheapest ground.
   * @param cell its index
   * @return cost
   */
  float toStart(uint32_t cell) const;

  /**
   * The most cells its area may span: past it the cells are made coarser. Only
   * the blocks a search comes to are stored.
   */
  static constexpr std::size_t MOST_CELLS = std::size_t{1} << 28;

  /** Each block's page, valid where its stamp is current. */
  std::vector<uint32_t> m_blockPage;
  /** Each block's stamp: the current one once its cells are laid. */
  std::vector<uint32_t> m_blockStamp;
  /** Blocks across. */
  int m_blocksW = 0;
  /** The cells settled, in the order they were. */
  std::vector<uint32_t> m_closed;
  /** The goals' cells. */
  std::vector<uint32_t> m_goals;
  /** The cells' grid over its area. */
  Grid2 m_grid;
  /** A block's ground bounds, laid by the rig. */
  std::vector<float> m_ground;
  /** Whether it may be kept for a new start. */
  bool m_keepable = false;
  /** What it was set up for. */
  Made m_made;
  /** The cost layer it was set up from, to know its address is still its own.
   */
  std::weak_ptr<const void> m_madeCost;
  /** The costmap it was set up from, likewise. */
  std::weak_ptr<const void> m_madeMap;
  /** The overlay it was set up from, likewise. */
  std::weak_ptr<const void> m_madeOverlay;
  /** The open heap's storage. */
  std::vector<Open> m_open;
  /** The pages laid, and those of earlier searches to be used again. */
  std::vector<std::unique_ptr<Page>> m_pages;
  /** How many of the pages this search has laid. */
  uint32_t m_pagesUsed = 0;
  /** routeInto()'s scratch: the descent's cells, the start's first. */
  std::vector<uint32_t> m_path;
  /** The rig of the plan it serves. */
  const RigCheck* m_rig = nullptr;
  /** The search's generation: a block's stamp below it is stale. */
  uint32_t m_stamp = 0;
  /** The start's cell, the search's aim. */
  glm::ivec2 m_start{0};
  /** Where the start is. */
  glm::vec2 m_startAt{0.0f};
  /** Whether the rig stands touching something at the start. */
  bool m_startTouching = false;
};

/**
 * A plan's obstacle heuristic kept between plans of one agent
 * (PlanRequest::heuristicKeep): a plan takes it while it runs, when no other
 * holds it, and leaves its own field there.
 */
struct HeuristicKeep
{
  /** The field, set up by the last plan that held it; null for none yet. */
  std::unique_ptr<ObstacleHeuristic> field;
  /** Held while a plan uses it. */
  std::mutex mutex;
};

} // namespace sfs::nav::vehicle
