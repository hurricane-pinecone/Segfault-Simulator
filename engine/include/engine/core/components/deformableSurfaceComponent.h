#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/rendering/deformation.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>

#include <cstdint>
#include <functional>
#include <memory>

namespace sfs
{

/**
 * Where one of a deformer's meshes touched a deformable surface as it
 * pressed: for a game to tell, say, a wheel bogging down in mud.
 */
struct DeformerContact
{
  /** The entity with the DeformerComponent. */
  Entity deformer;
  /** Its mesh that touched (a wheel, a blade). */
  Entity mesh;
  /** The low corner of its underside's rectangle (world XY). */
  glm::vec2 low{0.0f};
  /** The high corner of its underside's rectangle (world XY). */
  glm::vec2 high{0.0f};
  /** How far it moved since it last pressed (world XY; zero the first time). */
  glm::vec2 motion{0.0f};
  /** The deformer's sink depth (DeformerComponent::sinkDepth). */
  float sinkDepth = 0.0f;
  /**
   * How much it pressed in (DeformationMap::press()'s; 0 on ground too hard
   * to mark, though it still went over it).
   */
  float pressed = 0.0f;
  /**
   * How deep it pressed the surface: its deepest, metres below the surface's
   * own height (as deep as it's sat down, plus its sink).
   */
  float depth = 0.0f;
  /** How soft the surface under it is on average (0 hard to 1 softest). */
  float softness = 0.0f;
};

/** Told of each DeformerContact with a surface, as it's pressed. */
using DeformerContacts = std::function<void(const DeformerContact& contact)>;

/**
 * How soft a surface is at a world XY point, 0 (hard: deformers barely mark
 * it) to 1 (the softest: they sink their full depth).
 */
using SurfaceSoftness = std::function<float(glm::vec2 point)>;

/**
 * A deformable surface's state: an entity drawn with a terrain material that's
 * TerrainMaterial::deformable, or one a game asked the deformation of. The
 * DeformationSystem adds it, presses deformers into its map each step and
 * keeps what it needs to; game code reads and changes it through the
 * `deformation()` facility, and DeformationModule draws it. Like
 * WorldTransformComponent it's not reflected: never saved, shown, hashed or
 * added by hand (a game saves its map itself: facility::Deformation::save()).
 */
struct [[sfs::component]] DeformableSurfaceComponent
{
  /** Told of each deformer's contact with it as it's pressed; empty: none. */
  [[sfs::hide]] DeformerContacts contacts;
  /**
   * Whether it's drawn with a deformable terrain material, as last looked at
   * (once a frame): only then do deformers press it.
   */
  [[sfs::hide]] bool deformable = false;
  /**
   * How far its ground is pressed in or pushed up, a few centimetres a texel,
   * in world space.
   */
  [[sfs::hide]] DeformationMap map;
  /** The id of the mesh its surface was laid from. */
  [[sfs::hide]] uint32_t mesh = 0;
  /** Its world matrix as its surface was laid. */
  [[sfs::hide]] glm::mat4 model{1.0f};
  /** How soft it is everywhere, where softnessAt is empty (1 until set). */
  [[sfs::hide]] float softness = 1.0f;
  /** How soft it is at each point; empty: `softness` everywhere. */
  [[sfs::hide]] SurfaceSoftness softnessAt;
  /** Its mesh's top surface as placed (null until its mesh has loaded). */
  [[sfs::hide]] std::shared_ptr<const GroundSurface> surface;
};

} // namespace sfs
