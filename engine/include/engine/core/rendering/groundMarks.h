#pragma once

#include "engine/core/ground/groundMark.h"
#include "engine/core/rendering/deformationMap.h"
#include "engine/core/rendering/markPresser.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace sfs
{

class GroundSurface;

/** What's done to the marks: a deformer's mesh pressed in, or a game's ask. */
using MarkStep =
    std::variant<MarkPress, GroundImprint, GroundLevelling, GroundWeathering>;

/**
 * The marks in a ground (tracks, furrows, footprints) and what's drawn of
 * them: a DeformationMap with all of them in full, and round the view LEVELS
 * nested windows of it for the GPU, each WINDOW texels square and coarser and
 * wider than the last (SCALES), so near marks are fine and far ones cost no
 * more memory for all the ground they cover.
 *
 * One worker's job at a time works it (work()), given all it needs, and hands
 * back what the GPU is missing: nothing of it is ever read by the game.
 */
class GroundMarks
{
public:
  /** The windows, each coarser and wider than the last. */
  static constexpr int LEVELS = 4;
  /**
   * How many times coarser each window is than the finest: drill rows and
   * treads show in the second, ruts as far as the widest.
   */
  static constexpr std::array<int, LEVELS> SCALES{1, 2, 4, 16};
  /** A window's texels each way (31, 61, 123 and 492 m at 3 cm). */
  static constexpr int WINDOW = 1024;
  /** The texels each way a window's written in at once. */
  static constexpr int BLOCK = DeformationMap::TILE;

  /** Where each window's valid from: a texel of its own level. */
  using Windows = std::array<glm::ivec2, LEVELS>;

  /** A block of a window's texels to write to the GPU. */
  struct Block
  {
    /** Its first texel, of its level over the world (a multiple of BLOCK). */
    glm::ivec2 from{0};
    /** Which window's. */
    int level = 0;
  };

  /** What a job's given to do. */
  struct Work
  {
    /** Whether the GPU's windows are new, flat all over: all of them's sent. */
    bool fresh = false;
    /** The most imprints kept: past that the oldest are smoothed back out. */
    std::size_t mostImprints = 0;
    /** What's done to the marks, in order. */
    std::vector<MarkStep> steps;
    /** The ground's own surface; null: nothing's pressed. */
    std::shared_ptr<const GroundSurface> surface;
    /** Where the windows are to be. */
    Windows windows{};
  };

  /** What a job hands back to draw. */
  struct Shown
  {
    /** Whether there's no mark anywhere, in or out of the windows. */
    bool bare = true;
    /** The blocks of the windows the GPU's missing. */
    std::vector<Block> blocks;
    /** Whether any mark changed. */
    bool changed = false;
    /** The marks' lowest offset (metres, 0 or below). */
    float deepest = 0.0f;
    /** The blocks' texels as half floats, BLOCK x BLOCK each, in order. */
    std::vector<uint16_t> halves;
    /** Whether there's any mark in the finest window. */
    bool near = false;
    /** Whether there's any mark in the widest window. */
    bool marked = false;
    /** Whether there's more to weather: it's asked for work again. */
    bool more = false;
    /** Where the windows are. */
    Windows windows{};
  };

  /** Every mark in full. */
  const DeformationMap& map() const { return m_map; }

  /**
   * How far apart a window's texels are.
   * @param level which window, 0 the finest
   * @return metres
   */
  static float texelOf(int level);

  /**
   * The windows round a point, in whole blocks.
   * @param centre the point (world XY)
   * @return where each is valid from
   */
  static Windows windowsRound(glm::vec2 centre);

  /**
   * Does a job's work.
   * @param work what's to be done
   * @return what the GPU is missing after it
   */
  Shown work(const Work& work);

private:
  // A tile's marks as each coarser window has them: averaged over as many
  // texels square as its scale.
  using Coarse = std::array<std::vector<float>, LEVELS - 1>;

  // An imprint and the ground it's in, before and after, to smooth it out.
  struct Kept
  {
    std::vector<float> after;
    std::vector<float> before;
    glm::ivec2 from{0};
    glm::ivec2 size{0};
  };

  // How many tiles a job weathers at most, so it stays a short one.
  static constexpr std::size_t MOST_WEATHERED = 32;

  // A block of a window worked out onto `halves`; false if it's all flat.
  bool block(const Block& block, std::vector<uint16_t>& halves) const;
  // The changed tiles (m_changed) averaged again for the coarser windows.
  void coarsen();
  void imprint(const GroundImprint& mark, std::size_t most);
  void level(const GroundLevelling& mark);
  // The oldest imprint smoothed back out, where nothing's changed since.
  void smoothOldest();
  // The next few tiles of the weathering under way.
  void weatherSome();
  void weather(const GroundWeathering& mark);
  // The blocks of a window the GPU's missing, onto `shown`.
  void window(const Work& work, int level, Shown& shown);

  std::vector<glm::ivec2> m_changed;
  std::unordered_map<int64_t, Coarse> m_coarse;
  // For each window, which of its blocks (where they wrap to) aren't flat on
  // the GPU.
  std::array<std::vector<bool>, LEVELS> m_drawn;
  std::deque<Kept> m_imprints;
  DeformationMap m_map;
  MarkPresser m_presser;
  // Scratch: the tiles weathered in a job, and how much at their corners.
  std::vector<glm::vec4> m_corners;
  std::vector<glm::ivec2> m_tiles;
  // Under way: the weather, and the tiles it's still to reach.
  GroundWeathering m_weather;
  std::vector<glm::ivec2> m_weathering;
  // Where the windows were last sent; none yet.
  std::optional<Windows> m_windows;
};

} // namespace sfs
