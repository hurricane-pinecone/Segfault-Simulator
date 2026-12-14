#pragma once

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * Makes the entity a moving physics body. It needs at least one collider
 * (BoxCollider3DComponent, SphereCollider3DComponent or
 * CapsuleCollider3DComponent) for its shape. An entity with colliders but no
 * rigid body is static: other bodies hit it, but it never moves.
 *
 * While the scene plays, PhysicsSystem3D moves a dynamic body and writes its
 * position and rotation into the entity's transform. A kinematic body is the
 * other way round: game code moves its transform, and it pushes dynamic bodies
 * out of the way without being pushed back (a door, a platform, a character
 * driven by script).
 *
 * @param float mass - in kilograms (dynamic bodies)
 * @param bool kinematic - moved by its transform instead of by physics
 * @param float friction - 0 = ice, 1 = rubber
 * @param float bounciness - 0 = no bounce, 1 = bounces back fully
 * @param float linearDamping - how quickly it slows down by itself
 * @param float angularDamping - how quickly it stops spinning by itself
 * @param float gravityScale - 1 = normal gravity, 0 = floats
 * @param bool lockRotation - never tips over or spins (e.g. a character)
 * @param bool touchStatic - kinematic: its contacts with static and other
 *                          kinematic bodies are reported too (a machine
 *                          driven by script that must know what it touches)
 * @param glm::vec3 velocity - dynamic: how fast code asks it to move, m/s
 * @param glm::vec3 angularVelocity - dynamic: how fast code asks it to spin,
 *                                    radians/s
 * @param float maxSpeed - dynamic: the fastest physics lets it go, m/s
 *                         (Unity's maxLinearVelocity): a body thrown hard
 *                         isn't flung off the map
 * @param bool sendsContacts - its contacts are sent as news about it
 *                             (ContactBegunEvent and the rest), for a system
 *                             that reacts to what it hits (Unreal's
 *                             "Simulation Generates Hit Events"); off, they
 *                             cost nothing beyond what physics does anyway
 *
 * velocity and angularVelocity are what game code asks a dynamic body to
 * move at: a value written is given to the body at the next physics update
 * (as it's made, for a new body: a thrown object's speed is set as it's
 * spawned), and from there physics moves it (gravity, collisions, damping).
 * They aren't written back: physics().velocity() reads what the body is
 * doing. A character is moved by writing its velocity each update.
 */
struct [[sfs::component]] RigidBody3DComponent
{
  [[sfs::range(0.01, 1000)]] float mass = 1.0f;
  bool kinematic = false;
  [[sfs::range(0, 1)]] float friction = 0.5f;
  [[sfs::range(0, 1)]] float bounciness = 0.0f;
  [[sfs::range(0, 1)]] float linearDamping = 0.05f;
  [[sfs::range(0, 1)]] float angularDamping = 0.05f;
  [[sfs::range(-2, 2)]] float gravityScale = 1.0f;
  bool lockRotation = false;
  bool touchStatic = false;
  /** Dynamic: how fast code asks it to move, in m/s (see above). */
  glm::vec3 velocity{0.0f};
  /** Dynamic: how fast code asks it to spin, radians a second an axis. */
  glm::vec3 angularVelocity{0.0f};
  /** Dynamic: the fastest physics lets it go, in m/s. */
  [[sfs::range(0.1, 500)]] float maxSpeed = 500.0f;
  /** Whether its contacts are sent as news about it (see above). */
  bool sendsContacts = false;
};

} // namespace sfs
