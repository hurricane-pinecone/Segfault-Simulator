#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <memory>
#include <variant>
#include <vector>

namespace sfs
{

struct TextureData;

/**
 * What a game asks of the marks drawn in the ground (tracks, furrows,
 * footprints), through the `ground()` facility. They're only seen: the
 * ground's state (GroundGrid) is what a game plays by.
 */

/** A shape pressed in once: a footprint, a hoof, a dropped crate's corner. */
struct GroundImprint
{
  /** Where (world XY). */
  glm::vec2 centre{0.0f};
  /** How deep at its deepest (metres). */
  float depth = 0.0f;
  /** Its heading (radians from the world's +x). */
  float heading = 0.0f;
  /** The share of the soil it presses out pushed up round it, 0 to 1. */
  float ridge = 0.4f;
  /** The highest its rim gets (metres). */
  float ridgeMost = 0.01f;
  /** How far out its rim reaches (metres). */
  float ridgeWidth = 0.06f;
  /**
   * The imprint from above, its red the depth (1 deepest), its top along the
   * heading; null: a rounded oval.
   */
  std::shared_ptr<const TextureData> shape;
  /** Its size along its heading and across it (metres). */
  glm::vec2 size{0.3f, 0.12f};
};

/** Ground worked level: its ridges gone, its ruts so much shallower. */
struct GroundLevelling
{
  /** The area levelled: its corners in order (world XY). */
  std::vector<glm::vec2> area;
  /** How deep it's worked: a deeper rut is left that much shallower (metres).
   */
  float depth = 0.0f;
  /** Where the first of `share` is (world XY). */
  glm::vec2 origin{0.0f};
  /**
   * How much of it is done at each place, 0 to 1, blended between (row-major
   * from the lowest y); empty: all of it everywhere.
   */
  std::vector<float> share;
  /** The places in `share` in x and y. */
  glm::ivec2 size{0};
  /** How far apart the places in `share` are (metres). */
  float spacing = 1.0f;
};

/** Weather on the marks: ridges slump and edges round off. */
struct GroundWeathering
{
  /**
   * How far they're smoothed at each place, 0 to 1, blended between
   * (row-major from the lowest y).
   */
  std::vector<float> amount;
  /** Where the first of `amount` is (world XY). */
  glm::vec2 origin{0.0f};
  /** The places in `amount` in x and y. */
  glm::ivec2 size{0};
  /** How far apart the places in `amount` are (metres). */
  float spacing = 1.0f;
};

/** Anything asked of the marks. */
using GroundMark =
    std::variant<GroundImprint, GroundLevelling, GroundWeathering>;

} // namespace sfs
