#pragma once

// What the compiler knows of relationship types (docs/core/relationships):
// components marked `struct [[sfs::relationship(...)]] MemberOf`, whose
// source links to a target the engine keeps both ways. sfs-codegen reads the
// attribute and writes a RelationTraits specialisation for each marked type
// into the traits header every file of the type's target includes first, as
// it does for scene data (sceneData.h), and its names follow the same pattern
// (MARKED, IS_RELATION as SceneDataTraits::MARKED, IS_SCENE_DATA).

#include "engine/core/ecs/traitsMade.h"

#include <cstdint>
#include <type_traits>

namespace sfs
{

/** What a relationship's sources do when its target is destroyed. */
enum class OnDeleteTarget : uint8_t
{
  /** Each source loses the relationship, with its removal hooks (default). */
  Remove,
  /** Each source is destroyed too, in the same flush. */
  Delete,
};

namespace detail
{

/**
 * The tag the engine keeps on every entity that is the target of at least one
 * relationship R. Engine-internal: the flush finds targets by it.
 */
template <typename R>
struct Targeted
{
};

/**
 * The tag the engine keeps on every entity at either end of relationship R:
 * a source of R, a target of R, or both. It's the bit the query term R
 * tests. Engine-internal.
 */
template <typename R>
struct InRelation
{
};

/**
 * An engine-internal query term: R's sources alone, the entities holding R's
 * data (reflection's holders of R, which the serializer saves). It binds
 * nothing.
 */
template <typename R>
struct SourceEnd;

/**
 * What the compiler knows of a type as a relationship. This is a type that
 * isn't marked; sfs-codegen specialises it for each marked type.
 */
template <typename T>
struct RelationTraits
{
  /** Whether it's marked `[[sfs::relationship]]`. */
  static constexpr bool MARKED = false;
  /** Its `on_delete_target` (default: remove). */
  static constexpr OnDeleteTarget ON_DELETE_TARGET = OnDeleteTarget::Remove;
  /** Whether it's marked `one_to_one`: a target takes one source. */
  static constexpr bool ONE_TO_ONE = false;
  /** Whether it's marked `hidden`: runtime only, never saved. */
  static constexpr bool HIDDEN = false;
};

/** Whether a type is marked `[[sfs::relationship]]`, const or not. */
template <typename T>
inline constexpr bool IS_RELATION = RelationTraits<std::remove_cv_t<T>>::MARKED;

/** Whether a type is one of the tags the engine keeps for relationships. */
template <typename T>
inline constexpr bool IS_RELATION_TAG = false;
template <typename R>
inline constexpr bool IS_RELATION_TAG<Targeted<R>> = true;
template <typename R>
inline constexpr bool IS_RELATION_TAG<const Targeted<R>> = true;
template <typename R>
inline constexpr bool IS_RELATION_TAG<InRelation<R>> = true;
template <typename R>
inline constexpr bool IS_RELATION_TAG<const InRelation<R>> = true;

/**
 * Fails to compile, naming a type used as a relationship that isn't marked
 * (RequireRelation<Type>), or passes for one that is. Passes for any type in a
 * build without sfs-codegen, which has no traits to tell them apart.
 */
template <typename T>
struct RequireRelation
{
  static_assert(!TRAITS_MADE || IS_RELATION<T>,
                "addRelation<R>(), removeRelation<R>(), relation<R>(), "
                "relations<R>(), target<R>(), source<R>(), hasRelation<R>() "
                "and clearRelations<R>() take a type marked "
                "[[sfs::relationship]] (struct [[sfs::relationship]] MemberOf "
                "{...}): a link the engine keeps both ways. Mark the type, or "
                "use a component");
};

/**
 * Fails to compile, naming a relationship type added or removed as a plain
 * component (NotARelation<Type>), or passes for a type that isn't one.
 */
template <typename T>
struct NotARelation
{
  static_assert(!IS_RELATION<T>,
                "This type (NotARelation<Type>) is a relationship, marked "
                "[[sfs::relationship]]: it needs a target. Add it with "
                "addRelation<R>(target) and remove it with "
                "removeRelation<R>()");
};

/**
 * Fails to compile, naming a relationship type asked for with
 * hasComponent<R>() (NotARelationHas<Type>), or passes for a type that isn't
 * one.
 */
template <typename T>
struct NotARelationHas
{
  static_assert(!IS_RELATION<T>,
                "This type (NotARelationHas<Type>) is a relationship, marked "
                "[[sfs::relationship]]: ask hasRelation<R>() (at either end) "
                "or hasRelation<R>(other), and read its data with "
                "getComponent<R>()");
};

/**
 * Fails to compile, naming a relationship tag of the engine's added or
 * removed by hand (NotARelationTag<Type>), or passes for any other type.
 */
template <typename T>
struct NotARelationTag
{
  static_assert(!IS_RELATION_TAG<T>,
                "The engine keeps this tag (NotARelationTag<Type>) on a "
                "relationship's ends: add or remove the relationship on its "
                "source instead (addRelation<R>, removeRelation<R>)");
};

} // namespace detail

} // namespace sfs
