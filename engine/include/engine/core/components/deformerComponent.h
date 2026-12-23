#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace sfs
{

/**
 * Where one of a deformer's meshes last pressed the ground: what's kept to
 * press again only once it's gone far enough, and along the way it went since.
 */
struct DeformerPress
{
  /** The game time it last pressed (seconds). */
  double at = 0.0;
  /** The mesh. */
  Entity mesh;
  /** Its world matrix as it last pressed. */
  glm::mat4 model{1.0f};
  /** Whether it rolled there (a wheel) rather than slid (a blade). */
  bool rolled = false;
  /** Whether it was looked at this frame: one that wasn't is forgotten. */
  bool seen = false;
  /** Its presses waiting for a worker, of those in `waitingIn`. */
  uint32_t waiting = 0;
  /** Which of the worker's jobs `waiting` counts. */
  uint64_t waitingIn = 0;
};

/**
 * Presses into deformable ground (a terrain with TerrainMaterial::
 * deformable) wherever its meshes touch it: tyres leave tracks with their
 * lugs in them, a dozer blade cuts a groove, a roller flattens. It covers
 * the entity's own mesh (its MeshRendererComponent's) and, with `children`,
 * its children's: put one on a bulldozer prefab's root and its tracks and
 * blade all deform the ground (its body never reaches it).
 *
 * Each frame it has moved, its meshes' undersides (seen from below the ground)
 * press marks into the ground under them, down to `sinkDepth` below where they
 * are: the ground never rises back by itself, so its tracks stay. Soil
 * pressed aside is pushed up in a low ridge along them. A wheel with a load on
 * it (WheelComponent::load) already stands as deep as it sinks, so it presses
 * just where it is.
 *
 * The marks are only seen (DeformationModule presses them on a worker and
 * draws them; a run that shows nothing makes none). What a game plays by is the
 * ground's own state (GroundComponent).
 */
struct [[sfs::component]] DeformerComponent
{
  /** Whether its children's meshes deform too. */
  bool children = true;
  /** Whether it deforms the ground now (e.g. off while a blade's raised). */
  bool enabled = true;
  /** Where each of its meshes last pressed (the DeformationModule's). */
  [[sfs::hide]] std::vector<DeformerPress> presses;
  /** How much of the soil it presses out is pushed up alongside (0: none). */
  [[sfs::range(0, 1)]] float ridge = 0.5f;
  /**
   * How far it sinks into the softest ground (metres): about its weight on
   * its footprint.
   */
  [[sfs::range(0, 0.4)]] float sinkDepth = 0.05f;
  /**
   * How much the ground's softness (GroundComponent; wet mud soft, dry
   * ground hard) changes how far it sinks: 0 always sinkDepth,
   * 1 sinkDepth x the softness.
   */
  [[sfs::range(0, 1)]] float softnessResponse = 0.8f;
  /**
   * For smooth tyres: an image whose red is a pattern pressed in under it
   * (1 deepest), laid on the ground along its +x, `treadSize` across; empty:
   * none (lugs modelled on the tyre press in by themselves).
   */
  [[sfs::texture]] std::string tread;
  /** How deep the tread pattern presses (metres). */
  [[sfs::range(0, 0.1)]] float treadDepth = 0.02f;
  /** How far the tread pattern spans before it repeats (metres). */
  [[sfs::range(0.05, 4)]] float treadSize = 0.5f;
};

} // namespace sfs
