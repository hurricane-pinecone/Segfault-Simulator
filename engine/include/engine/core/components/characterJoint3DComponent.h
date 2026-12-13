#pragma once

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * Holds its entity's physics body to its target's (a relationship, set with
 * `bone.addRelation<CharacterJoint3DComponent>(parentBone, joint)`) at a
 * pivot, letting it turn there only so far, as a shoulder, a hip or a neck
 * does: Unity's CharacterJoint. Both entities need bodies (a collider each;
 * the target's may be static, to hang a body from the world); while either
 * has none (a RagdollComponent's bones before it simulates) the joint waits.
 * It goes with its target: a bone whose parent is shot off falls free.
 *
 * The limits are about the joint's axes as the bodies were when the joint
 * was made: `twistAxis` runs along the bone (it turns about it between
 * `twistMin` and `twistMax`), `bendAxis` across it (it swings about it up to
 * `bendLimit` either way), and the third axis, at right angles to both,
 * takes `sideLimit`. A limit of 0 locks that way.
 */
struct [[sfs::relationship]] CharacterJoint3DComponent
{
  /** Where the pivot is, in its entity's own space (a node's origin: 0). */
  glm::vec3 anchor{0.0f};
  /** The axis along the bone, in its entity's own space. */
  glm::vec3 twistAxis{0.0f, 0.0f, 1.0f};
  /** An axis across the bone, in its entity's own space. */
  glm::vec3 bendAxis{1.0f, 0.0f, 0.0f};
  /** How far it turns about the twist axis one way, in degrees. */
  [[sfs::range(-180, 0)]] float twistMin = -20.0f;
  /** How far it turns about the twist axis the other way, in degrees. */
  [[sfs::range(0, 180)]] float twistMax = 20.0f;
  /** How far it swings about the bend axis either way, in degrees. */
  [[sfs::range(0, 180)]] float bendLimit = 45.0f;
  /** How far it swings about the third axis either way, in degrees. */
  [[sfs::range(0, 180)]] float sideLimit = 45.0f;
  /** Torque it turns against, in newton metres: a stiffer, slower limb. */
  [[sfs::range(0, 1000)]] float friction = 0.0f;
};

} // namespace sfs
