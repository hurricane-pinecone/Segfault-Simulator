#pragma once

#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <string>

namespace sfs
{

/**
 * Projects an image onto whatever surfaces its box covers, as Unity's Decal
 * Projector and Godot's Decal node do: a painted sign on a wall, a scorch on
 * a car, a puddle of oil draped over a curb. The box sits on its entity,
 * turns and moves with it, and projects along the entity's -Z (down, as
 * placed unturned): turn the entity to aim it. The DecalModule draws it in a
 * 3D scene, lit as the surface under it is.
 */
struct [[sfs::component]] DecalProjectorComponent
{
  /** Its image ("asset:<id>" of a texture): its alpha, where it shows. */
  std::string texture;
  /** Its normal map ("asset:<id>" of a texture, read as data); empty: flat. */
  std::string normalTexture;
  /** The box: how wide (x) and long (y) the image is, and how deep (z) it
   *  reaches, in metres before the entity's scale. */
  glm::vec3 size{1.0f, 1.0f, 0.5f};
  /** Multiplies its image's colour; alpha, how much it shows. */
  [[sfs::color]] glm::vec4 color{1.0f};
  /** How rough the surface becomes under it: 1 matte, low wet and glossy. */
  [[sfs::range(0, 1)]] float roughness = 1.0f;
  /** The cosine of the angle between a surface and the projection past
   *  which it fades out (0: it reaches surfaces side on). */
  [[sfs::range(0, 1)]] float angleFade = 0.2f;
  /** Whether it's drawn. */
  bool enabled = true;
  /** Its images' place among the decal atlas's (the DecalModule's cache);
   *  -1: not found yet. */
  [[sfs::hide]] int32_t atlasImage = -1;
};

} // namespace sfs
