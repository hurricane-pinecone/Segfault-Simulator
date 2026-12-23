#pragma once

#include "engine/core/rendering/deformationMap.h"
#include "engine/core/rendering/underside.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace sfs
{

class GroundSurface;
struct TextureData;

/**
 * How soft the ground is over a small area, copied from its cells
 * (GroundGrid) for a worker to press marks by.
 */
struct SoftnessPatch
{
  /**
   * How soft it is at a point, blended between its values.
   * @param point the point (world XY; off it, its nearest edge's)
   * @return 0 hard to 1 softest; 1 where it has no values
   */
  float at(glm::vec2 point) const;

  /** Where its first value is (world XY). */
  glm::vec2 origin{0.0f};
  /** Its values in x and y. */
  glm::ivec2 size{0};
  /** Its values (row-major from the lowest y). */
  std::vector<float> softness;
  /** How far apart its values are (metres). */
  float spacing = 1.0f;
};

/** A deformer's mesh to press into the ground, along the way it went. */
struct MarkPress
{
  /** The height its underside is looked for below (world Z). */
  float below = 0.0f;
  /** Its underside where that's found already (a posed mesh's); else empty. */
  Underside bottom;
  /**
   * The farthest it can have driven since it last pressed (metres): further,
   * it was put there.
   */
  float farthest = 0.0f;
  /** Its mesh, ready to find its underside; null where `bottom` is found. */
  std::shared_ptr<const UndersideMesh> mesh;
  /** Where it's placed. */
  glm::mat4 model{1.0f};
  /** How far it went since it last pressed (world XY). */
  glm::vec2 motion{0.0f};
  /** The share of the soil it presses out pushed up alongside, 0 to 1. */
  float ridge = 0.5f;
  /** Whether it rolled there (a wheel) rather than slid (a blade). */
  bool rolled = false;
  /** How far below its underside it sinks into the softest ground (metres). */
  float sink = 0.0f;
  /** How deep it's in the ground, which its ridge's size goes by (metres). */
  float sunk = 0.0f;
  /** How much the ground's softness changes how far it sinks, 0 to 1. */
  float softnessResponse = 0.0f;
  /** How soft the ground it went over is. */
  SoftnessPatch softness;
  /** How far it goes between presses (metres). */
  float stride = 0.0f;
  /** A pattern pressed in under it, its red the depth; null: none. */
  std::shared_ptr<const TextureData> tread;
  /** How deep the pattern presses (metres). */
  float treadDepth = 0.0f;
  /** How far the pattern spans before it repeats (metres). */
  float treadSize = 0.5f;
};

/**
 * Presses deformers' meshes into a DeformationMap: each mesh's underside, all
 * along the way it went. It holds only the room it works in, reused from
 * press to press, so one belongs to whatever presses one map at a time (a
 * worker's job).
 */
class MarkPresser
{
public:
  /**
   * Presses a mesh into the ground.
   * @param map the ground's marks, pressed
   * @param surface the ground's own surface, undeformed
   * @param press the mesh and the way it went
   */
  void press(DeformationMap& map,
             const GroundSurface& surface,
             const MarkPress& press);

private:
  // A corner of a block of texels under a press: whether it's been looked up,
  // whether it's on the surface, which of its triangles, and its softness.
  struct Corner
  {
    bool asked = false;
    bool on = false;
    float softness = 0.0f;
    uint32_t triangle = 0;
  };

  // The ground being pressed, and by what.
  struct Ground
  {
    DeformationMap& map;
    const GroundSurface& surface;
    const MarkPress& press;
  };

  // A corner of groundUnder()'s blocks (x, y of `across` a row), looked up
  // the first time it's asked for.
  const Corner& cornerAt(const Ground& ground,
                         const Underside& bottom,
                         int x,
                         int y,
                         int across);
  // m_footprint: `piece` (from `from`) pressed down to its sink below it,
  // over the ground under `over` (groundUnder()), with its tread. Its deepest
  // target.
  float footprintOf(const Ground& ground,
                    const Underside& piece,
                    glm::ivec2 from,
                    const Underside& over);
  // groundUnder() for one block's texels (`first` to `last`), from its four
  // corners.
  void groundInBlock(const Ground& ground,
                     const Underside& bottom,
                     glm::ivec2 first,
                     glm::ivec2 last,
                     const Corner* const (&corners)[4]);
  // The surface's height and softness under each texel of `bottom`
  // (m_groundHeight, NaN off it; m_groundSoftness).
  void groundUnder(const Ground& ground, const Underside& bottom);
  // Copies of `here` moved back by each of `shifts` (texels), as one: the
  // lowest of them over each texel.
  static void lowestOf(const Underside& here,
                       std::span<const glm::ivec2> shifts,
                       Underside& out);
  // The places along the way it went it's pressed at, as shifts back from
  // where it is (texels): m_shifts.
  void placesAlong(const MarkPress& press, float texel);
  // Presses `bottom` in at each of m_shifts, `over` all it goes over (with
  // the ground under it found).
  void pressAlong(const Ground& ground,
                  const Underside& bottom,
                  const Underside& over);

  std::vector<Corner> m_corners;
  Footprint m_footprint;
  std::vector<float> m_groundHeight;
  std::vector<float> m_groundSoftness;
  Underside m_piece;
  std::vector<glm::ivec2> m_shifts;
  Underside m_swept;
  Underside m_under;
};

} // namespace sfs
