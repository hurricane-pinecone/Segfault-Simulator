#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>

namespace sfs
{

/** Where a character stands, as of the last physics update. */
enum class [[sfs::reflect]] CharacterGround : uint8_t
{
  /** On ground it can walk on. */
  OnGround,
  /** On ground too steep to walk up (past its maxSlope): it slides off. */
  OnSteepGround,
  /** Touching something that doesn't hold it up: it falls. */
  Falling,
  /** Touching nothing: in the air. */
  InAir,
};

/**
 * Makes the entity a character that walks: a player, a companion, an enemy
 * (Unity's CharacterController, Unreal's CharacterMovementComponent, Godot's
 * CharacterBody3D). Its shape is the entity's CapsuleCollider3DComponent,
 * standing with its bottom at the entity's origin. It isn't simulated:
 * PhysicsSystem3D sweeps it along the way it's asked to walk, so it slides
 * along walls, steps up onto ledges up to `stepHeight` and no higher, won't
 * walk up ground steeper than `maxSlope`, follows the ground down steps and
 * slopes, falls under gravity off edges, and pushes loose dynamic bodies out
 * of its way. Nothing it touches pushes it up or about: a crowd pressing it
 * into a car's wheel can't lift it.
 *
 * Game code writes `velocity` each update, as it would a rigid body's; a jump
 * or a throw is physics().launch(). It moves with the scene's physics update
 * and writes its position into the entity's transform (its rotation is left
 * as code sets it). Writing the transform from code teleports it.
 *
 * Raycasts, overlaps, triggers, contact events and other characters see it
 * as a solid capsule. An entity is a rigid body or a character, not both
 * (with both, it's a character, with one warning). With `enabled` off it
 * leaves the world, e.g. while a ragdoll takes over its body.
 */
struct [[sfs::component]] CharacterController3DComponent
{
  /** How fast code asks it to walk, m/s along the ground (world x, y). */
  glm::vec2 velocity{0.0f};
  /** How much of the scene's gravity it falls with. */
  [[sfs::range(0, 4)]] float gravityScale = 1.0f;
  /** The steepest ground it walks up, in degrees. */
  [[sfs::range(0, 89)]] float maxSlope = 45.0f;
  /** The highest ledge it steps up onto, metres (kerbs, stairs). */
  [[sfs::range(0, 2)]] float stepHeight = 0.35f;
  /** How far down it follows the ground off a step or a slope, metres,
   *  rather than flying off it. */
  [[sfs::range(0, 2)]] float stickDown = 0.5f;
  /** Its mass, kilograms: how hard it pushes into the bodies it shoves. */
  [[sfs::range(1, 1000)]] float mass = 80.0f;
  /** The most force it pushes loose bodies with, newtons. */
  [[sfs::range(0, 10000)]] float pushStrength = 200.0f;
  /** Whether it's in the world (off: no moving, nothing sees it). */
  bool enabled = true;
  /** Whether its contacts are sent as news about it (ContactBegunEvent and
   *  the rest), as RigidBody3DComponent::sendsContacts. */
  bool sendsContacts = false;

  /** Where it stands, as of the last physics update. */
  [[sfs::hide]] CharacterGround ground = CharacterGround::InAir;
  /** The ground's normal under it (up when in the air). */
  [[sfs::hide]] glm::vec3 groundNormal{0.0f, 0.0f, 1.0f};
  /** The body it stands on (invalid: none, or in the air). */
  [[sfs::hide]] Entity groundEntity;
};

} // namespace sfs
