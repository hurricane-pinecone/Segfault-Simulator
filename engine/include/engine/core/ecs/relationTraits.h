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

/**
 * The tag the engine keeps on every entity that is the target of at least one
 * relationship R: a component, so `Excluding<Targeted<R>>`, `Any<...>` and
 * observe() see it, but game code never adds or removes it. A query's rows
 * bind nothing for it.
 */
template <typename R>
struct Targeted
{
};

/**
 * A query term: the entities that have relationship R (as R does), whose
 * rows bind each one's target where the term is written, as an Entity:
 * `for (auto [rider, horse] : registry->query<sfs::Target<MountedOn>>())`.
 */
template <typename R>
struct Target;

namespace detail
{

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

/** Whether a type is a Targeted<R>, const or not. */
template <typename T>
inline constexpr bool IS_TARGETED = false;
template <typename R>
inline constexpr bool IS_TARGETED<Targeted<R>> = true;
template <typename R>
inline constexpr bool IS_TARGETED<const Targeted<R>> = true;

/**
 * Fails to compile, naming a type used as a relationship that isn't marked
 * (RequireRelation<Type>), or passes for one that is. Passes for any type in a
 * build without sfs-codegen, which has no traits to tell them apart.
 */
template <typename T>
struct RequireRelation
{
  static_assert(!TRAITS_MADE || IS_RELATION<T>,
                "addRelation<R>(), removeRelation<R>(), target<R>() and the "
                "relations:: walks take a type marked [[sfs::relationship]] "
                "(struct [[sfs::relationship]] MemberOf {...}): a link the "
                "engine keeps both ways. Mark the type, or use a component");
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
 * Fails to compile, naming a Targeted<R> added or removed by hand
 * (NotTargeted<Type>), or passes for any other type.
 */
template <typename T>
struct NotTargeted
{
  static_assert(!IS_TARGETED<T>,
                "Targeted<R> (NotTargeted<Type>) is kept by the engine on "
                "every target of R: add or remove the relationship on its "
                "source instead (addRelation<R>, removeRelation<R>)");
};

} // namespace detail

} // namespace sfs
