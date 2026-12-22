#pragma once

#include "engine/runtime/navigation/geometry.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

/**
 * The search's distance heuristic (hybridAStar.cpp), Nav2 Smac's
 * distance_heuristic: the length of the shortest Dubins or Reeds-Shepp path
 * to a goal with nothing in the way, by the pose relative to the goal, laid
 * once for a turning radius and kept. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * The shortest-path lengths of one turning radius and motion model to a goal
 * at the origin facing +X, over a square round it: Dubins (forward only) or
 * Reeds-Shepp (either gear), in closed form (dubinsLength(),
 * reedsSheppLength()). The square is twice the larger of 20 m and six turning
 * radii across, laid at the search's cells and heading bins. Only the half
 * left of the goal's heading is laid: a pose to its right, its heading
 * mirrored, has the same length. Each cell holds the least length of its own
 * pose and its neighbours' (in position and heading), in centimetres rounded
 * down, so a pose anywhere in it reads close to a lower bound; past the
 * square it says nothing (0), and the obstacle heuristic guides.
 */
class DistanceTable
{
public:
  /** Everything a table is made from, which tables are matched by. */
  struct Key
  {
    bool operator==(const Key&) const = default;

    /** Metres across a cell. */
    float cell = 0.5f;
    /** Heading bins round the circle. */
    int headings = 72;
    /** The turning radius, metres. */
    float radius = 5.0f;
    /** Whether the paths may back (Reeds-Shepp) or not (Dubins). */
    bool reverse = true;
  };

  /**
   * Makes the table of a key, whole: up to a few seconds for a wide-turning
   * rig, which is why tables are kept (shared()).
   * @param key what it's made from
   */
  explicit DistanceTable(const Key& key);

  /**
   * The length of the shortest path from a pose to a goal with nothing in
   * the way.
   * @param p the pose
   * @param goal the goal
   * @return metres; 0 outside the table
   */
  float at(Pose2 p, Pose2 goal) const;

  /**
   * The key of a rig's table.
   * @param minRadius its tightest turn, metres
   * @param reverse whether it may back
   * @param cell the search's cell, metres
   * @param headingBin the search's heading bin, radians
   * @return the key
   */
  static Key keyOf(float minRadius, bool reverse, float cell, float headingBin);

  /**
   * The table of a key, kept for the whole process and shared: matched by
   * its key, never by the scene or the plan. With a cache folder, it's read
   * from there, a file a table, checked against its key and checksum; only
   * one missing or that doesn't match is made, once, by the first plan that
   * asks for it, the rest waiting, and written there for every run after.
   * @param key what it's made from
   * @param folder the cache folder (PlanningState::Settings::tableCache);
   *   empty for none
   * @return the table
   */
  static std::shared_ptr<const DistanceTable>
  shared(const Key& key, const std::filesystem::path& folder);

private:
  /** A table read from its file, its cells still to be laid. */
  DistanceTable() = default;

  /** Lays every cell's length, then the least of each one's neighbours'. */
  void build();

  /**
   * The key as bytes, the same each run, so a file is matched to it exactly.
   * @param key what it's made from
   * @return the bytes
   */
  static std::vector<uint8_t> bytesOf(const Key& key);

  /**
   * Gives each cell the least of its own and its neighbours' lengths, one
   * cell along each axis and one heading bin either way, the mirror line
   * taken across.
   */
  void erode();

  /**
   * A cell's index.
   * @param ix its cell along the goal's heading, from the square's back edge
   * @param iy its cell left of the goal's heading, from 0
   * @param ih its heading bin
   * @return the index
   */
  inline std::size_t indexOf(int ix, int iy, int ih) const
  {
    return (static_cast<std::size_t>(ih) * static_cast<std::size_t>(m_left) +
            static_cast<std::size_t>(iy)) *
               static_cast<std::size_t>(m_across) +
           static_cast<std::size_t>(ix);
  }

  /**
   * Lays out the cells for the key: the square's size and the cells' count.
   */
  void layOut();

  /**
   * A table read from its file: only one whole, of the same format, made
   * from the same key and with its checksum right.
   * @param file the file
   * @param key the table's key
   * @param bytes the key's bytes (bytesOf())
   * @return the table; null when the file is missing or isn't one of it
   */
  static std::shared_ptr<const DistanceTable>
  load(const std::filesystem::path& file,
       const Key& key,
       std::span<const uint8_t> bytes);

  /**
   * The table of a key from a cache folder, else made and written there.
   * @param key what it's made from
   * @param folder the folder; empty to make it with no file
   * @return the table
   */
  static std::shared_ptr<const DistanceTable>
  readOrMake(const Key& key, const std::filesystem::path& folder);

  /**
   * Writes the table to its file, whole or not at all: written beside it
   * first, then moved over it, so a run reading it never sees half of one.
   * @param file the file
   * @param bytes its key's bytes (bytesOf())
   */
  void save(const std::filesystem::path& file,
            std::span<const uint8_t> bytes) const;

  /** Cells along the goal's heading, the square's whole side. */
  int m_across = 0;
  /** Each cell's length, centimetres rounded down. */
  std::vector<uint16_t> m_centimetres;
  /** Metres from the goal to the square's edge, either way. */
  float m_half = 0.0f;
  /** What it's made from. */
  Key m_key;
  /** Cells left of the goal's heading, the square's half side and one. */
  int m_left = 0;
};

} // namespace sfs::nav::vehicle
