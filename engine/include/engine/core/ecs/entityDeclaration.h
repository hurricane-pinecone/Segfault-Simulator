#pragma once

// The Entity class alone, for the ECS's own headers that registry.h is built
// from: everything else includes entity.h, which brings its templates'
// definitions too.
// IWYU pragma: private, include "engine/core/ecs/entity.h"

#include <bitset>
#include <cstdint>
#include <limits>
#include <source_location>

namespace sfs
{

// Width of the per-entity component Signature bitset, and therefore the maximum
// number of distinct component types the ECS can register. Each component type
// claims one id (Component<T>::getId), used as a bit index here; registering
// more types than this is a hard misconfiguration (see component.h guard).
const unsigned int MAX_COMPONENTS = 256;
typedef std::bitset<MAX_COMPONENTS> Signature;

class Registry;
class Entity;
class EntityView;
class RelationRange;

namespace detail
{
/**
 * The engine's own way from an entity to its registry, for its walks over
 * entities (the hierarchy, relationships, the scene serializer's id scan).
 * Engine-internal: game code never uses it (the engine-internal lint).
 */
struct EntityAccess
{
  /**
   * The handle a view holds, for the engine's own code that writes what it
   * was given to read (the registry's checked getEntity(view)).
   * @param view the view
   * @return its handle
   */
  static Entity entity(const EntityView& view);

  /**
   * The living entity with this id in `registry` (Registry::getEntity()),
   * for the engine's walks declared before the registry is.
   * @param registry the registry
   * @param id an entity id (an Entity::EntityId, not yet declared here)
   * @return its handle, or an invalid one when no living entity has it
   */
  static Entity entityAt(Registry& registry, uint32_t id);

  /**
   * The registry an entity belongs to.
   * @param entity the handle
   * @return its registry, or null for a default-made handle
   */
  static Registry* registry(const Entity& entity);

  /**
   * The registry a view's entity belongs to.
   * @param view the view
   * @return its registry, or null for a default-made view
   */
  static Registry* registry(const EntityView& view);
};
} // namespace detail

/**
 * A handle to an entity: its id, generation and component API. It doesn't
 * lead to its registry: code that searches takes the list it searches from
 * its system or scene.
 */
class Entity
{
public:
  using EntityId = uint32_t;
  using DebugId = uint64_t;

  Entity() : id(INVALID_ID), generation(0), debugId(INVALID_DEBUG_ID){};
  Entity(EntityId id, uint32_t generation, DebugId debugId)
      : id(id), generation(generation), debugId(debugId)
  {
  }
  ~Entity() = default;

  /**
   * Gives the entity a TComponent made from `args`, replacing one it has. On
   * a handle that isn't valid it logs an error and adds nothing. Const: a
   * handle's constness is the handle's, not the entity's.
   * @return this handle, so calls chain
   */
  template <typename TComponent, typename... TArgs>
  const Entity& addComponent(TArgs&&... args) const;

  /**
   * Gives the entity relationship R to `target` (docs/core/relationships),
   * R made from `args` (the pair's data). An entity has at most one target
   * of each relationship type: one it has to another target is removed first,
   * with its hooks, then this one added; the same target again replaces the
   * data. The link shows at once, both ways, before R is added, so R's hooks
   * read the new target. Refused (false, logged, nothing changed) for a
   * handle or target that isn't valid, a target in another registry, the
   * entity itself, or a `one_to_one` target that has a source already.
   * Compiles only for a type marked [[sfs::relationship]].
   * @param target the target; a view will do
   * @return whether the entity now has (R, target)
   */
  template <typename R, typename... TArgs>
  bool addRelation(const EntityView& target, TArgs&&... args) const;

  /** addComponent(), for a tag (an empty component): it reads better. */
  template <typename TComponent, typename... TArgs>
  const Entity& addTag(TArgs&&... args) const;

  /**
   * Its TComponent, in one inline lookup.
   * @return the component, or null when it has none or the handle isn't
   *         valid
   */
  template <typename TComponent>
  TComponent* getComponent() const;

  DebugId getDebugId() const { return debugId; }
  uint32_t getGeneration() const { return generation; }

  EntityId getId() const { return id; };

  /**
   * One number for the entity, never shared with another that had its id:
   * its generation and id packed together, for maps and hashes by entity.
   * @return the generation in the high 32 bits, the id in the low
   */
  inline uint64_t getKey() const { return (uint64_t(generation) << 32) | id; }

  /**
   * Whether it's a living entity with a TComponent. A relationship type
   * doesn't compile here: ask hasRelation<R>().
   */
  template <typename TComponent>
  bool hasComponent() const;

  /**
   * Whether it takes part in relationship R at either end: as a source (it
   * has a target) or as a target (it has a source). Two signature bits.
   * @return false for a handle that isn't valid
   */
  template <typename R>
  bool hasRelation() const;

  /**
   * Whether it's linked by relationship R to exactly `other`, at either end:
   * R from it to `other`, or from `other` to it. Two link reads.
   * @param other the other entity
   * @return false when either isn't valid
   */
  template <typename R>
  bool hasRelation(const EntityView& other) const;

  /**
   * Whether it refers to a living entity: false for a default-made handle,
   * and once its entity is destroyed (at the flush), even after a new entity
   * reuses the id. One inline check (Registry::isValid()). A handle must not
   * outlive its registry: this reads it.
   * @return whether the entity lives
   */
  bool isValid() const;

  /**
   * Whether it's a living entity whose components match a query's terms, as
   * Registry::query() reads them: components it must all have, one Any<...>
   * group it must have one of, With<...> groups it must have all of,
   * Excluding<...> groups it must have none of, and Query<...> lists of
   * these, e.g. `e.matches<Served>()` for a `using Served =
   * sfs::Query<...>`. It tests its components now, as hasComponent() does,
   * so an entity not yet flushed into the query's list can already match,
   * and a destroyed one still matches until its flush removes it. One
   * signature test, no allocation.
   * @return false for a handle that isn't valid
   */
  template <typename... TTerms>
  bool matches() const;

  /** isValid(): whether it refers to a living entity. */
  explicit operator bool() const { return isValid(); }

  bool operator!=(const Entity& other) const { return !(*this == other); }

  bool operator<(const Entity& other) const
  {
    if (id != other.id)
      return id < other.id;

    return generation < other.generation;
  }

  bool operator==(const Entity& other) const
  {
    return id == other.id && generation == other.generation;
  }

  bool operator>(const Entity& other) const
  {
    if (id != other.id)
      return id > other.id;

    return generation > other.generation;
  }

  /**
   * The one entity at the other end of its relationship R, read-only: its
   * target when it's a source, its one source when it's the target of a
   * `one_to_one` type. A link read, O(1). Where that isn't one entity it
   * logs an error (once per call site) and gives an invalid view: the
   * target of a many-to-one type (walk relations<R>()), and an entity at
   * both ends (read target<R>() or source<R>()).
   * @param where the call site, for the error (leave it out)
   * @return the entity, or an invalid view when it has none (and in a
   *         removal hook run because its target was destroyed)
   */
  template <typename R>
  EntityView
  relation(std::source_location where = std::source_location::current()) const;

  /**
   * Every entity at the other end of its relationship R, read-only: its
   * target (when it's a source), then its sources in id order (when it's a
   * target). A walk of the links as it goes, with no allocation: changing
   * R's links while walking isn't safe (walk a copy). Main thread only.
   * @return them, as a forward range of EntityView; empty for a handle that
   *         isn't valid
   */
  template <typename R>
  RelationRange relations() const;

  /** Takes its TComponent away; nothing happens if it has none. */
  template <typename TComponent>
  void removeComponent() const;

  /**
   * Takes its relationship R away, as removeComponent() takes a component:
   * the removal hooks still read R's data and its target. Nothing happens if
   * it has none.
   */
  template <typename R>
  void removeRelation() const;

  /**
   * Its one source of relationship R, read-only, as a target: for a
   * `one_to_one` type. For a many-to-one type it logs an error (once per call
   * site) and gives an invalid view: walk relations<R>().
   * @param where the call site, for the error (leave it out)
   * @return the source, or an invalid view when it has none
   */
  template <typename R>
  EntityView
  source(std::source_location where = std::source_location::current()) const;

  /**
   * The target of its relationship R, read-only, as a source: what it points
   * at is reached, not handed to it. For an entity at both ends of R, where
   * relation<R>() can't tell which end is meant. A link read, O(1).
   * @return the target, or an invalid view when it has none (and in a removal
   *         hook run because the target was destroyed)
   */
  template <typename R>
  EntityView target() const;

  static constexpr EntityId INVALID_ID = std::numeric_limits<EntityId>::max();
  static constexpr DebugId INVALID_DEBUG_ID =
      std::numeric_limits<DebugId>::max();

private:
  friend class Registry;
  friend struct detail::EntityAccess;

  /** The registry the entity belongs to; null for a default-made handle. */
  Registry* registryOf() const { return registry; }
  void setRegistry(Registry* registry) { this->registry = registry; }

  EntityId id;         // Id is reused when entities are destroyed, because ECS
                       // uses vector storage. This is to avoid infinite memory
                       // growth.
  uint32_t generation; // Which use of the id it is.
  DebugId debugId;     // Remains consistent.
  Registry* registry = nullptr;
};

namespace detail
{
inline Registry* EntityAccess::registry(const Entity& entity)
{
  return entity.registryOf();
}
} // namespace detail

} // namespace sfs
