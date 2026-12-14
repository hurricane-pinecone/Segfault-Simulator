#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float3.hpp>

namespace sfs
{

/**
 * A contact between two physics bodies that began, went deeper or ended during
 * a step.
 */
struct Contact3D
{
  /** One of the two bodies' entities (in a contact event: the one it's about).
   */
  Entity a;
  /** The other body's entity. */
  Entity b;
  /** One of them is a trigger (nothing was blocked). */
  bool trigger = false;
  /** Where they first touched (began contacts). */
  glm::vec3 point{0.0f};
  /**
   * How far they overlap, in world units: as they began touching (began), or
   * the deepest since then (deepened, ended). 0 for triggers.
   */
  float depth = 0.0f;
  /**
   * How fast `b` was moving against `a` where they first touched, in world
   * units a second (began contacts; zero otherwise): Unity's
   * Collision.relativeVelocity, for how hard they hit.
   */
  glm::vec3 relativeVelocity{0.0f};
};

/**
 * News from PhysicsSystem3D that a body began touching another (or entered a
 * trigger), sent with the body's entity during the system's update. It's sent
 * about each body of the two that sends contacts (RigidBody3DComponent::
 * sendsContacts) or is a trigger, with `contact.a` that body, as Unreal's hit
 * events come only from bodies that generate them. A system reads it with a
 * consumer and finds what the body belongs to itself:
 *
 *   for (const auto& [body, news] : m_contacts.read())
 *     if (const sfs::Entity enemy =
 * sfs::hierarchy::findAncestor<Enemy>(news.contact.b); enemy.isValid()) ...
 */
struct [[sfs::event_entity_news]] ContactBegunEvent
{
  /** The contact, `a` being the body it's about. */
  Contact3D contact;
};

/**
 * News from PhysicsSystem3D that a contact went deeper than it began, or than
 * it last went deeper to, once a step, with its deepest depth (to tell a graze
 * from a real hit): sent as ContactBegunEvent is. Not triggers.
 */
struct [[sfs::event_entity_news]] ContactDeepenedEvent
{
  /** The contact, `a` being the body it's about. */
  Contact3D contact;
};

/**
 * News from PhysicsSystem3D that a body stopped touching another (or left a
 * trigger): sent as ContactBegunEvent is, and not about a body that's gone.
 */
struct [[sfs::event_entity_news]] ContactEndedEvent
{
  /** The contact, `a` being the body it's about. */
  Contact3D contact;
};

} // namespace sfs
