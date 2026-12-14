#pragma once

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float4.hpp>

namespace sfs
{

/**
 * A decal projected this frame onto whatever surfaces its box covers (a wall,
 * a car, a body), as Unity's Decal Projector and Godot's Decal node draw
 * theirs: a render module hands the frame's to the renderer
 * (RenderContext::decals), which lays each on the surfaces inside its box
 * before they're lit, so a mark is lit, shadowed and wetted as the surface
 * under it is.
 *
 * The box is a unit cube round its origin in its own space, `boxToWorld`
 * placing, turning and sizing it. It projects along its -Z: its +Z faces out
 * of the surfaces it marks. Its image runs along its +X (u) and down its -Y
 * (v), and fades out toward the box's front and back faces and on surfaces
 * turned away from its projection.
 */
struct ProjectedDecal
{
  /** Places the box: its middle, turn and size (each axis's scale is its
   *  full extent along it). */
  glm::mat4 boxToWorld{1.0f};
  /** Where its image lies in the decal atlas, 0 to 1: xy its corner, zw its
   *  size. */
  glm::vec4 rect{0.0f, 0.0f, 1.0f, 1.0f};
  /** Multiplies its image's colour; alpha, how much it shows. */
  glm::vec4 color{1.0f};
  /** How rough the marked surface becomes where the mark is solid: 1 matte,
   *  low wet and glossy. */
  float roughness = 1.0f;
  /** The cosine of the angle between a surface and the projection past which
   *  the mark fades out (0: it reaches surfaces side on). */
  float angleFade = 0.2f;
  /** Whether its normal map is in the atlas's second layer, at `rect`. */
  bool normalMap = false;
};

} // namespace sfs
