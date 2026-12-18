#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <vector>

/**
 * The window search's free-space heuristic (hybridAStar.cpp): the time of the
 * quickest way to a goal with nothing in the way, by the pose and, towing,
 * the trailer's angle relative to the goal, worked out once for a rig and
 * goal kind and kept. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

class Motions;
struct Goal;

/**
 * Turning radii from a goal within which a pose is near it: the window
 * search's shots at it lay words with cusps there, and its free-space table
 * reaches at least this far, and at least as far as a window's turning room
 * round its goal (the rig's 2R + L and the plan's margin).
 */
inline constexpr float NEAR_GOAL_RADII = 4.0f;

/**
 * How a rig is to come to a goal, as far as its free-space table goes: the
 * gear of its last stretch and, towing, whether its trailer is to stand
 * straight there. A car's goals differ only by their gear.
 */
struct GoalKind
{
  /**
   * The kind a goal is laid as. A trailer asked to stand at an angle other
   * than straight takes the kind that lets it stand at any: a table with more
   * ways in is never dearer, so it stays a lower bound.
   * @param goal the goal
   * @param towing whether the rig tows a trailer
   * @return the kind
   */
  static GoalKind of(const Goal& goal, bool towing);

  /**
   * The kinds of a plan's goals.
   * @param goals the goals
   * @param towing whether the rig tows a trailer
   * @return a kind for each goal, in their order
   */
  static std::vector<GoalKind> ofAll(std::span<const Goal> goals, bool towing);

  bool operator==(const GoalKind&) const = default;

  /** The gear the last stretch into it is driven in: 0 either, 1 or -1. */
  int arriveGear = 0;
  /** Whether the trailer is to stand straight there, within `tolerance`. */
  bool straight = false;
  /** Radians the trailer may be off straight, when `straight`. */
  float tolerance = 0.0f;
};

/**
 * The cells of a free-space table, relative to its goal: a window either side
 * of it, its position cells twice the search's (Tunables::cell), the search's
 * heading bins (Tunables::headingBin) and, towing, the trailer's angle in
 * halves of the search's hitch bins (Tunables::hitchBin) out to the larger of
 * its limits; one trailer bin without a trailer. Only the half left of the
 * goal's heading is laid: a pose to its right, its heading and its trailer's
 * angle mirrored, takes the same time, as mirroring a way swaps its left turns
 * for right ones (Nav2 Smac's distance_heuristic, Dolgov et al. 2010).
 */
struct FreeSpaceLayout
{
  /**
   * The cell a pose and trailer angle are in, relative to a goal.
   * @param p the pose
   * @param hitch the trailer's angle on its hitch
   * @param goal the goal
   * @return its index; -1 outside the window
   */
  int64_t indexOf(Pose2 p, float hitch, Pose2 goal) const;

  /**
   * The cell a pose and trailer angle relative to the goal are in, the goal
   * at the origin facing +x, on its left.
   * @param x metres along the goal's heading
   * @param y metres left of it, 0 and up
   * @param heading radians off the goal's heading
   * @param hitch the trailer's angle on its hitch
   * @return its index; -1 outside the window
   */
  int64_t indexOfLocal(float x, float y, float heading, float hitch) const;

  /**
   * The layout for a rig: a window of NEAR_GOAL_RADII tightest turns, or
   * the room to turn round twice and the rig's length, whichever is wider.
   * @param rig the vehicle
   * @return the layout
   */
  static FreeSpaceLayout of(const Motions& rig);

  bool operator==(const FreeSpaceLayout&) const = default;

  /**
   * How many cells it has.
   * @return the count
   */
  inline std::size_t size() const
  {
    return static_cast<std::size_t>(across) * static_cast<std::size_t>(left) *
           static_cast<std::size_t>(headings) *
           static_cast<std::size_t>(hitches);
  }

  /** Cells along the goal's heading, the window's whole length. */
  int across = 0;
  /** Metres across a cell. */
  float cell = 0.0f;
  /** Heading bins round the circle. */
  int headings = 0;
  /** Radians across a trailer angle's bin. */
  float hitchCell = 0.0f;
  /** Radians the trailer may stand at either way, the larger of its limits. */
  float hitchMost = 0.0f;
  /** Trailer angle bins, from -hitchMost to hitchMost. */
  int hitches = 0;
  /** Cells left of the goal's heading, the window's half width. */
  int left = 0;
  /** Metres from the goal to the window's edge, either way. */
  float window = 0.0f;
};

/**
 * The free-space heuristic of one rig and goal kind, kept and shared: for each
 * cell of FreeSpaceLayout, the seconds of the quickest way to the goal with
 * nothing in the way, a trailer swung on its hitch and kept within its
 * limits, on ground of factor 1. That's the textbook heuristic look-up table
 * (Dolgov et al. 2010's non-holonomic heuristic without obstacles, laid as a
 * table as Knepper and Kelly 2006 and Ljungqvist et al. 2019 do for a truck
 * and trailer): it knows the turns and cusps the 2D heuristic leaves out and,
 * towing, the trailer's angle, so a pose whose trailer must be swung straight
 * before it backs into its goal is priced for it. One table for every rig, a
 * car's with no trailer bins.
 *
 * It's made whole at once, by Dijkstra's search back from the goal over
 * short straights and arcs held at each steering level's lock in either
 * gear the rig may drive, as Dolgov's own heuristic relaxes a continuous-
 * curvature vehicle to one turning at once (Reeds and Shepp): a way the
 * rig drives is never quicker than one of those. Each is priced at the most
 * the rig goes on its curve, leaving out speed changes, cusps' stands and
 * room cost, which only add to a way's time, and rounded down. Each cell
 * holds the quickest of the poses in it the search came to, the way hybrid
 * A* keeps a pose per bin, then the least of its own and its neighbours',
 * so a pose anywhere in it reads no more than the poses about it. A cell no
 * way within the window reaches holds nothing, read as 0.
 */
class FreeSpaceTable
{
public:
  /**
   * Makes the table of a rig and goal kind, whole: seconds for a towing rig
   * with a big turn, milliseconds for a car.
   * @param rig the vehicle
   * @param goal how it's to come to the goal
   */
  FreeSpaceTable(const Motions& rig, const GoalKind& goal);

  /**
   * The seconds of the quickest way from a pose and trailer angle to a goal,
   * nothing in the way. Outside the table it says nothing: there the window
   * search is guided by its obstacle heuristic alone, which knows what's
   * solid, never by a guess that doesn't.
   * @param p the pose
   * @param hitch the trailer's angle on its hitch
   * @param goal the goal
   * @param scale what the table's seconds, on ground of factor 1, are
   * multiplied by
   * @return seconds; 0 outside the table, or where no way was found in it
   */
  float at(Pose2 p, float hitch, Pose2 goal, float scale) const;

  /**
   * Its cells.
   * @return the layout
   */
  inline const FreeSpaceLayout& layout() const { return m_layout; }

  /**
   * The table of a rig and goal kind from a cache folder, its file there
   * checked against everything it's made from and its checksum, else made
   * and written there, whole or not at all, for the runs after.
   * @param rig the vehicle
   * @param goal how it's to come to the goal
   * @param folder the folder; empty to make it with no file
   * @return the table
   */
  static std::shared_ptr<const FreeSpaceTable>
  readOrMake(const Motions& rig,
             const GoalKind& goal,
             const std::filesystem::path& folder);

  /**
   * The table of a rig and goal kind, kept for the whole process and
   * shared. It's matched by what it's made from, the rig's steering, speeds
   * and hitch, the search's cells and the goal, never by the scene or the
   * plan, so every scene's plans of rigs alike share one. A plan with a
   * planning state whose PlanningState::Settings::tableCache names a folder
   * reads it from there, a file a table, checked against everything it's
   * made from; only one missing there, or that doesn't match, is made, once,
   * by the first plan that asks for it, on its own thread, the rest waiting
   * for it, and written there for every run after.
   * @param rig the vehicle
   * @param goal how it's to come to the goal
   * @return the table
   */
  static std::shared_ptr<const FreeSpaceTable> shared(const Motions& rig,
                                                      const GoalKind& goal);

private:
  /** A pose the search back from the goal has come to. */
  struct Open
  {
    /** Its cell. */
    uint32_t cell = 0;
    /** Radians off the goal's heading. */
    float heading = 0.0f;
    /** The trailer's angle on its hitch. */
    float hitch = 0.0f;
    /**
     * Metres it has come in the goal's arrival gear, unbroken; at least the
     * rig's length once it's free to drive in either.
     */
    float run = 0.0f;
    /** Seconds from it to the goal. */
    float secs = 0.0f;
    /** Metres along the goal's heading. */
    float x = 0.0f;
    /** Metres left of the goal's heading, 0 and up. */
    float y = 0.0f;
  };

  /** A motion, as the search back from the goal takes it. */
  struct Motion
  {
    bool operator==(const Motion&) const = default;

    /**
     * How far its end is from its start, turned into its end's frame: its
     * start is its end less this, along the end's heading and to its left.
     */
    glm::vec2 back{0.0f};
    /** Its gear. */
    int gear = 1;
    /**
     * The trailer's angle at its start for each at its end, every HITCH_SPACING
     * radians from the layout's -hitchMost; not a number where the trailer
     * would pass its limit on the way.
     */
    std::vector<float> hitchFrom;
    /** Its curvature, + turning left. */
    float k = 0.0f;
    /** Its metres. */
    float length = 0.0f;
    /**
     * Its seconds at the most the rig goes on its curve, priced in its gear
     * (Motions::gearCost()).
     */
    float secs = 0.0f;
    /** Radians it turns through. */
    float turn = 0.0f;
  };

  /**
   * Everything a table is made from, which tables are matched by: what
   * build() reads of its rig, its goal and layout.
   */
  struct Key
  {
    bool operator==(const Key&) const = default;

    /** The rig's Tunables::checkStep. */
    float checkStep = 0.0f;
    /** How it's to come to the goal. */
    GoalKind goal;
    /** Its cells. */
    FreeSpaceLayout layout;
    /** The rig's length. */
    float length = 0.0f;
    /** Its motions, their trailer angle maps not laid (motionsOf()). */
    std::vector<Motion> motions;
    /** The rig's trailer. */
    std::optional<Towed> trailer;
  };

  /** A table read from its file, laid as it was made. */
  FreeSpaceTable() = default;

  /**
   * Makes the table: Dijkstra's search back from the goal over the motions.
   * @param rig the vehicle
   */
  void build(const Motions& rig);

  /**
   * Everything a table is made from as bytes, the same each run, so a file
   * of one is matched to its key exactly.
   * @param key what it's made from
   * @return the bytes
   */
  static std::vector<uint8_t> bytesOf(const Key& key);

  /**
   * Gives each cell the least of its own seconds and its neighbours', one
   * cell along each axis, the goal's mirror line taken across: a pose
   * anywhere in a cell is priced no more than the quickest pose the search
   * came to in or beside it, so the cells' edges, where a pose nearly in the
   * next cell would take that cell's time, read low rather than high.
   */
  void erode();

  /**
   * Everything a rig and goal kind's table is made from.
   * @param rig the vehicle
   * @param goal how it's to come to the goal
   * @return the key
   */
  static Key keyOf(const Motions& rig, const GoalKind& goal);

  /**
   * Lays the trailer's angle at a motion's start for every angle at its
   * end, each walked back step by step and kept where the search would keep
   * it walking forward.
   * @param rig the vehicle
   * @param layout the table's cells
   * @param m the motion, its map laid
   */
  static void
  layHitches(const Motions& rig, const FreeSpaceLayout& layout, Motion& m);

  /**
   * A table read from its file: only one whole, of the same format, made
   * from the same key and with its checksum right.
   * @param file the file
   * @param key the bytes of what it's to be made from (bytesOf())
   * @param goal how it's to come to the goal
   * @param layout its cells
   * @return the table; null when the file is missing or isn't one of it
   */
  static std::shared_ptr<const FreeSpaceTable>
  load(const std::filesystem::path& file,
       std::span<const uint8_t> key,
       const GoalKind& goal,
       const FreeSpaceLayout& layout);

  /**
   * The motions the search back from the goal takes, their trailer angle
   * maps not yet laid (layHitches()): a straight and an arc at each steering
   * level's lock either way, a cell and a half long, in each gear the rig
   * may drive.
   * @param rig the vehicle
   * @param layout the table's cells
   * @return the motions
   */
  static std::vector<Motion> motionsOf(const Motions& rig,
                                       const FreeSpaceLayout& layout);

  /**
   * Writes the table to its file, whole or not at all: written beside it
   * first, then moved over it, so a run reading it never sees half of one.
   * @param file the file
   * @param key the bytes of what it's made from (bytesOf())
   */
  void save(const std::filesystem::path& file,
            std::span<const uint8_t> key) const;

  /**
   * The trailer's angle at a motion's start for an angle at its end,
   * between the laid ones.
   * @param m the motion
   * @param hitch the angle at its end
   * @return the angle at its start; not a number where the trailer passes
   * its limit, or the angle is past the table's
   */
  float startHitch(const Motion& m, float hitch) const;

  /** The goal it's laid for. */
  GoalKind m_goal;
  /** Its cells. */
  FreeSpaceLayout m_layout;
  /**
   * Each cell's seconds in units of SECONDS_UNIT, rounded down; the most a
   * uint16_t holds where no way was found.
   */
  std::vector<uint16_t> m_secs;
};

/**
 * What free-space tables say of a pose: the seconds of the quickest way from it
 * to the nearest goal with nothing in the way, its trailer's angle and all,
 * each goal's table read where the pose is (FreeSpaceTable::at()), on the
 * rig's cheapest ground; nothing beyond the tables.
 * @param rig the vehicle
 * @param tables a table for each goal, in the goals' order
 * @param goals the goals
 * @param p the pose
 * @param hitch the trailer's angle on its hitch
 * @return seconds; 0 with no tables
 */
float freeSpaceSeconds(
    const Motions& rig,
    std::span<const std::shared_ptr<const FreeSpaceTable>> tables,
    std::span<const Goal> goals,
    Pose2 p,
    float hitch);

} // namespace sfs::nav::vehicle
