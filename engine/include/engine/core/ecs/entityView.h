#pragma once

// A read-only handle to an entity: what the engine hands out for an entity
// that code reached rather than was given (a relationship's other side, a
// raycast's hit, the other agent of a navigation event). It reads the
// entity's components and relationships and can't change them, so a Service
// (docs/core/services) reads what it reaches and changes only what its events
// hand it, checked by the compiler.
// IWYU pragma: private, include "engine/core/ecs/entity.h"

#include "engine/core/ecs/entityDeclaration.h"

#include <cstdint>
#include <source_location>
#include <type_traits>

namespace sfs
{

/**
 * A read-only handle to an entity: its id, generation, components and
 * relationships, read and never changed. An Entity converts to one at no
 * cost (the same 24 bytes); nothing converts one back. A System that means to
 * change an entity it reached takes its handle from the registry
 * (`registry->getEntity(view)`), as it holds the registry and a Service
 * doesn't.
 */
class EntityView
{
public:
  /** Whether two handles are of the same entity (id and generation). */
  friend bool operator==(const EntityView& a, const EntityView& b)
  {
    return a.m_entity == b.m_entity;
  }

  /** Orders handles by id, then generation, as Entity does. */
  friend bool operator<(const EntityView& a, const EntityView& b)
  {
    return a.m_entity < b.m_entity;
  }

  /** A view of no entity: not valid. */
  EntityView() = default;
  /** A view of `entity`. Implicit: wherever a view is taken, an Entity is. */
  EntityView(const Entity& entity) : m_entity(entity) {}

  /**
   * Its TComponent, read-only, in one inline lookup (Entity::getComponent()).
   * @return the component as const (`getComponent<Health>()` and
   *         `getComponent<const Health>()` alike), or null when it has none
   *         or the view isn't valid
   */
  template <typename TComponent>
  const std::remove_cv_t<TComponent>* getComponent() const
  {
    return m_entity.template getComponent<const std::remove_cv_t<TComponent>>();
  }

  /** Its debug id, which stays the same for the entity's life. */
  Entity::DebugId getDebugId() const { return m_entity.getDebugId(); }
  /** Which use of its id it is. */
  uint32_t getGeneration() const { return m_entity.getGeneration(); }
  /** Its id. */
  Entity::EntityId getId() const { return m_entity.getId(); }
  /** Its key (Entity::getKey()): its generation and id in one number. */
  inline uint64_t getKey() const { return m_entity.getKey(); }

  /** Whether it's a living entity with a TComponent. */
  template <typename TComponent>
  bool hasComponent() const
  {
    return m_entity.template hasComponent<TComponent>();
  }

  /**
   * Whether it takes part in relationship R at either end
   * (Entity::hasRelation()).
   * @return false for a view that isn't valid
   */
  template <typename R>
  bool hasRelation() const;

  /**
   * Whether it's linked by R to exactly `other`, at either end
   * (Entity::hasRelation()).
   * @param other the other entity
   * @return false when either isn't valid
   */
  template <typename R>
  bool hasRelation(const EntityView& other) const;

  /** Whether it refers to a living entity (Entity::isValid()). */
  bool isValid() const { return m_entity.isValid(); }

  /** Whether it's a living entity matching the terms (Entity::matches()). */
  template <typename... TTerms>
  bool matches() const
  {
    return m_entity.template matches<TTerms...>();
  }

  /** isValid(): whether it refers to a living entity. */
  explicit operator bool() const { return isValid(); }

  /**
   * The one entity at the other end of its relationship R
   * (Entity::relation()).
   * @param where the call site, for an ambiguous read's error (leave it out)
   * @return it, or an invalid view when it has none or isn't one entity
   */
  template <typename R>
  EntityView
  relation(std::source_location where = std::source_location::current()) const;

  /**
   * Every entity at the other end of its relationship R
   * (Entity::relations()).
   * @return them, as a forward range of EntityView
   */
  template <typename R>
  RelationRange relations() const;

  /**
   * Its one source of a `one_to_one` relationship R (Entity::source()).
   * @param where the call site, for a many-to-one type's error (leave it out)
   * @return it, or an invalid view when it has none
   */
  template <typename R>
  EntityView
  source(std::source_location where = std::source_location::current()) const;

  /**
   * The target of its relationship R (Entity::target()), as a view.
   * @return it, or an invalid view when it has none
   */
  template <typename R>
  EntityView target() const;

private:
  friend struct detail::EntityAccess;

  Entity m_entity;
};

namespace detail
{
inline Registry* EntityAccess::registry(const EntityView& view)
{
  return view.m_entity.registryOf();
}

inline Entity EntityAccess::entity(const EntityView& view)
{
  return view.m_entity;
}
} // namespace detail

} // namespace sfs
