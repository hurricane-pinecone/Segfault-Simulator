#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <memory>
#include <span>
#include <tuple>
#include <vector>

namespace sfs::nav
{

/**
 * The coarse picture of where agents can go, for long trips: the ground of
 * an area on a grid, each cell knowing how far it is from the nearest solid
 * (its clearance), so the gateways and aisles an agent of a given width fits
 * through are known at a glance. route() lays a corridor, a polyline down
 * the middle of the open ground through gaps wide enough, that a kind's fine
 * search then keeps to; it's a guide, never proof: a fine search that finds
 * no way along it searches on without it.
 *
 * Built on a worker from the static Space when it changes (NavigationSystem
 * does that); immutable after, so any number of plans may use it at once.
 * Games may add edges of their own, such as a dirt path or a road, with
 * addEdge() before handing it out: cells along them cost less to route
 * through. As they change, withEdges() makes the graph again from this one:
 * its clearance shared, only the cells round the edges that came or went
 * priced again (NavigationSystem::setCoarseEdges()).
 *
 * Memory: two floats a cell (the clearance, shared by the graphs withEdges()
 * makes from one another, and the routing cost factor), row by row.
 */
class CoarseGraph
{
public:
  /** How the grid is laid out and priced. */
  struct Options
  {
    /** Metres across a cell: gaps are told to about this. */
    float cell = 0.25f;
    /** How much dearer a cell right at a solid is to route through, a factor.
     */
    float openCost = 0.1f;
    /** Metres from a solid within which cells cost more to route through. */
    float preferOpen = 1.0f;
    /** Metres more round solids, besides the cells they touch. */
    float rasterInflate = 0.0f;
  };

  /**
   * Ground a route is kept off for one ask: the cells whose middles are
   * within `radius` of `centre`, as a planner bars a stretch its fine search
   * found no way along and routes again round it.
   */
  struct Bar
  {
    /** Its middle. */
    glm::vec2 centre{0.0f};
    /** Metres round its middle. */
    float radius = 0.0f;
  };

  /**
   * A game's own edge, such as a dirt path: routing along it, within `width`
   * of its middle line (the cells whose middles are), costs `factor` (< 1) a
   * metre; where edges cross, the least.
   */
  struct Edge
  {
    /**
     * Every field, in order, for comparing edges.
     * @return the fields, tied
     */
    inline auto key() const
    {
      return std::tie(a.x, a.y, b.x, b.y, factor, width);
    }

    /**
     * Orders edges by every field, for sorting.
     * @param other the other edge
     * @return true when this one comes first
     */
    inline bool operator<(const Edge& other) const
    {
      return key() < other.key();
    }

    /**
     * Whether two edges are the same, every field.
     * @param other the other edge
     * @return true when they are
     */
    inline bool operator==(const Edge& other) const
    {
      return key() == other.key();
    }

    /** Where its middle line starts. */
    glm::vec2 a{0.0f};
    /** Where its middle line ends. */
    glm::vec2 b{0.0f};
    /** What a metre along it costs, against 1 off it. */
    float factor = 0.85f;
    /** Metres across it. */
    float width = 3.0f;
  };

  /**
   * Adds a game's edge: the cells along it cost its factor to route through.
   * @param a where its middle line starts
   * @param b where its middle line ends
   * @param factor what a metre along it costs, against 1 off it
   * @param width metres across it
   */
  void addEdge(glm::vec2 a, glm::vec2 b, float factor, float width = 3.0f);
  /** The area the grid covers. */
  inline Rect area() const { return m_area; }
  /**
   * The clearance grid of `area` of `space`, worker-safe: every cell a solid
   * touches rasterised, then each cell's distance to the nearest of them.
   * @param space the static space
   * @param area the area to cover
   * @param options how the grid is laid out and priced
   * @return the graph, with no edges
   */
  static std::shared_ptr<CoarseGraph>
  build(const Space& space, Rect area, Options options);
  /**
   * build() with the default options.
   * @param space the static space
   * @param area the area to cover
   * @return the graph, with no edges
   */
  static std::shared_ptr<CoarseGraph> build(const Space& space, Rect area);
  /** Metres across a cell. */
  inline float cell() const { return m_options.cell; }
  /**
   * How far a point is from the nearest solid.
   * @param p the point
   * @return metres; 0 in a solid or outside the area
   */
  float clearance(glm::vec2 p) const;
  /** The game's edges it was given. */
  inline const std::vector<Edge>& edges() const { return m_edges; }
  /**
   * A corridor from `from` to `to` for an agent `halfWidth` either side of
   * its middle line: the cells it passes keep at least that from every
   * solid (to about a cell). Empty when there's none (or either end lies
   * outside the area): no corridor known, plan without one. `narrows`, if
   * given, gets the tight places on the way (where there's less than
   * `tight` to spare either side): poses in the middle of the gap, facing
   * along it, a few metres apart through a long one: where a fine search
   * should aim to thread it.
   * @param from where it starts
   * @param to where it ends
   * @param halfWidth metres the agent takes either side of its middle line
   * @param narrows if given, filled with the tight places on the way
   * @param tight metres to spare either side under which a place is tight
   * @param barred ground kept off for this route; none by default
   * @return the corridor's polyline, `from` to `to`; empty for none
   */
  std::vector<glm::vec2> route(glm::vec2 from,
                               glm::vec2 to,
                               float halfWidth,
                               std::vector<Pose2>* narrows = nullptr,
                               float tight = 0.6f,
                               std::span<const Bar> barred = {}) const;
  /**
   * This graph with `edges` as its game's edges instead of those it has: a
   * new graph sharing this one's clearance grid, only the cells round the
   * edges that came or went priced again. This one's left as it is (plans
   * using it go on). Worker-safe.
   * @param edges the game's edges now
   * @return the new graph
   */
  std::shared_ptr<CoarseGraph> withEdges(const std::vector<Edge>& edges) const;

private:
  /**
   * The box of ground an edge's cells lie in.
   * @param e the edge
   * @return the box
   */
  static Rect boxOf(const Edge& e);
  /**
   * The middle of a cell.
   * @param i the cell's index
   * @return the point
   */
  glm::vec2 centreOf(int i) const;
  /**
   * The tight places along a way: at each tight stretch's tightest cell,
   * then every few metres out from there both ways; the way's ends left out,
   * as the start and goal are the fine search's own.
   * @param cells the way's cells, in order
   * @param halfWidth metres the agent takes either side of its middle line
   * @param tight metres to spare either side under which a place is tight
   * @param out given a pose in the middle of each gap, facing along it
   */
  void findNarrows(const std::vector<int>& cells,
                   float halfWidth,
                   float tight,
                   std::vector<Pose2>& out) const;
  /**
   * The cell a point is in.
   * @param p the point
   * @return its index; -1 outside the area
   */
  int index(glm::vec2 p) const;
  /**
   * Whether a cell is barred for a route.
   * @param i the cell's index
   * @param barred ground kept off
   * @return true when its middle is within a bar
   */
  bool isBarred(int i, std::span<const Bar> barred) const;

  /**
   * Whether a cell is open to an agent: at least `need` from every solid.
   * @param i the cell's index
   * @param need metres it must keep
   * @return true when it's open
   */
  bool isOpen(int i, float need) const;
  /**
   * Prices the cells along an edge at its factor, where that's the least.
   * @param e the edge
   */
  void paint(const Edge& e);
  /**
   * A pose in the middle of the gap at a way's cell: along the way's normal
   * there to where the clearance peaks, facing along the way. None when the
   * gap there is too narrow for the agent.
   * @param cells the way's cells, in order
   * @param k the cell's place along them
   * @param span cells either side the way's direction is taken over
   * @param halfWidth metres the agent takes either side of its middle line
   * @param out given the pose
   */
  void placeNarrow(const std::vector<int>& cells,
                   std::size_t k,
                   std::size_t span,
                   float halfWidth,
                   std::vector<Pose2>& out) const;
  /**
   * The corridor along a way's cells, pulled straight where the ground in
   * between is open and of one price, so it has fewer corners.
   * @param cells the way's cells, in order
   * @param from where it starts
   * @param to where it ends
   * @param need metres the corridor's cells keep from every solid
   * @param barred ground kept off
   * @return the polyline, `from` to `to`
   */
  std::vector<glm::vec2> pullStraight(const std::vector<int>& cells,
                                      glm::vec2 from,
                                      glm::vec2 to,
                                      float need,
                                      std::span<const Bar> barred) const;
  /**
   * The cheapest way between two open cells by A* over the grid, keeping off
   * solids where there's room: only the cells it reaches are looked at, as a
   * town and its outskirts at a quarter metre are millions of cells.
   * @param s the start cell's index
   * @param t the goal cell's index
   * @param halfWidth metres the agent takes either side of its middle line
   * @param need metres the way's cells keep from every solid
   * @param barred ground kept off
   * @return the way's cells, `s` to `t`; empty when there's none
   */
  std::vector<int> search(int s,
                          int t,
                          float halfWidth,
                          float need,
                          std::span<const Bar> barred) const;
  /**
   * The open cell nearest a point within a few metres, as for a start beside
   * a wall or in a garage.
   * @param p the point
   * @param need metres an open cell keeps from every solid
   * @return its index; -1 when there's none or the point is outside the area
   */
  int snap(glm::vec2 p, float need) const;

  /** The area the grid covers. */
  Rect m_area;
  /**
   * Metres from each cell to the nearest solid, row by row: shared by the
   * graphs withEdges() makes from one another.
   */
  std::shared_ptr<const std::vector<float>> m_clear;
  /** The game's edges. */
  std::vector<Edge> m_edges;
  /** Each cell's routing cost factor, from the edges; 1 off them. */
  std::vector<float> m_factor;
  /** Its cells, from the area's low corner. */
  Grid2 m_grid;
  /** The least cost factor of any cell. */
  float m_least = 1.0f;
  /** How the grid is laid out and priced. */
  Options m_options;
};

} // namespace sfs::nav
