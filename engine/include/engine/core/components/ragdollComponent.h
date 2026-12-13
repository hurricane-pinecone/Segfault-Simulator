#pragma once

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * Makes the bodies below its entity a ragdoll: every descendant with a
 * collider and a dynamic RigidBody3DComponent is one of its bones, held to
 * the bone it hangs from by a CharacterJoint3DComponent. Put it on a model's
 * root, beside its AnimatorComponent, as Unity's ragdoll bones sit under its
 * Animator.
 *
 * While `simulating` is off (a character alive), its bones have no physics
 * bodies at all: the animator poses them and they cost nothing. Turn it on
 * (a character killed) and PhysicsSystem3D gives each bone its body and each
 * joint its constraint at the next update, where the animation left them;
 * the animator stops posing them, and physics moves them from there. Each
 * bone starts at the speed of the nearest moving body at or above the ragdoll
 * (the character's own, as it falls) plus its own RigidBody3DComponent's
 * `velocity`: write that on the bone a shot hit to throw it. Bones of one
 * ragdoll never collide with each other, nor with a body on the ragdoll's own
 * entity; a character's capsule above it should be taken away as it goes
 * limp. Turn it off again and the bones lose their bodies and go back to the
 * animator, which blends from where they lie into its clip over `blendTime`:
 * move the character's root to where the body lies first (under its hips)
 * and play a get-up clip, and it rises from where it fell.
 */
struct [[sfs::component]] RagdollComponent
{
  /** Whether physics moves its bones (on) or the animator poses them (off). */
  bool simulating = false;
  /**
   * Seconds its animator takes, once it stops simulating, to blend from
   * where its bones lie into its clip (a character getting up).
   */
  [[sfs::range(0, 2)]] float blendTime = 0.3f;
  /**
   * Whether its animator leaves its bones where they lie once it stops
   * simulating, rather than blending them into its clip: a body come to
   * rest, frozen as it fell, costing physics nothing (turn simulating on
   * again to throw it).
   */
  bool keepPose = false;
  /** Whether its bones have bodies now: what PhysicsSystem3D last did. */
  [[sfs::hide]] bool built = false;
  /** The speed its bones were given as it went limp (PhysicsSystem3D). */
  [[sfs::hide]] glm::vec3 inherited{0.0f};
};

} // namespace sfs
