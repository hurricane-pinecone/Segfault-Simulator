#pragma once

#include "engine/core/ecs/component.h"
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/util/typeKey.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <string_view>
#include <type_traits>

namespace sfs
{

namespace detail
{

/**
 * Component inheritance by component id: one table per process, filled by
 * declareComponent(). A family is a root component and every type derived from
 * it; an entity holds one member of a family at most, and a member has its
 * bases' signature bits set beside its own, so queries, hooks and
 * hasComponent() on a base see it with no code of their own.
 */
struct ComponentFamilies
{
  /** What a type is in its family; 0 for a component outside any. */
  enum Flag : uint8_t
  {
    Derived = 1,  // it has a base
    Extended = 2, // types derive from it
  };

  /** No component: the base of a type that has none. */
  static constexpr uint16_t NO_BASE = 0xFFFF;
  /** The most types in a chain, its root included. */
  static constexpr int MAX_CHAIN = 4;
  /** Each type's base, or NO_BASE. */
  std::array<uint16_t, MAX_COMPONENTS> base;
  /** Each type's root: itself for one with no base. */
  std::array<uint16_t, MAX_COMPONENTS> root;
  /** Each type's Flags. */
  std::array<uint8_t, MAX_COMPONENTS> flags;
  /** Each type's own bit and its bases': what an entity holding one has. */
  std::array<Signature, MAX_COMPONENTS> lineage;
  /** Every type derived from each, at any depth, its own bit left out. */
  std::array<Signature, MAX_COMPONENTS> derived;
};

/**
 * The process's table of component families.
 * @return the table, valid for the program's lifetime
 */
const ComponentFamilies& componentFamilies();

/**
 * Counts the live registries that store a component type, so that a type in
 * use can't be given another base.
 * @param component the component's id
 * @param change 1 as a registry makes its storage, -1 as it goes
 */
void countComponentPools(std::size_t component, int change);

/**
 * declareComponent()'s work, once the types are ids.
 * @param component the component's id
 * @param base its base's id, or NO_BASE
 * @param typeKey its type key, for messages
 * @return whether it was applied
 */
bool declareFamily(std::size_t component,
                   uint16_t base,
                   std::string_view typeKey);

/**
 * The T of a family member at `member`: the member itself or its base part,
 * which starts at the same address (declareComponent() checks it).
 * @param member the member's address
 * @return it as a T
 */
template <typename T>
T* memberAs(void* member)
{
  return std::launder(static_cast<T*>(member));
}

/** Whether a TBase* converts back to a T*: false for a virtual base. */
template <typename T, typename TBase>
concept BasePartFixed = requires(TBase* base) { static_cast<T*>(base); };

} // namespace detail

/**
 * Declares that component T derives from component TBase, or from none.
 * Generated registration calls it for every reflected component. Call it by
 * hand only for a type codegen doesn't read, such as a test's, before any
 * registry holds one.
 * @return whether it was applied; false when refused, which is logged: a chain
 *         too long, a base that holds itself, or a new base for a type that a
 *         living registry stores
 */
template <typename T, typename TBase = void>
bool declareComponent()
{
  static_assert(!std::is_polymorphic_v<T>,
                "a component is plain data: it has no virtual functions");
  const auto id = static_cast<std::size_t>(Component<T>::getId());
  const std::string_view key = detail::componentTypeKey<T>();

  if constexpr (std::is_void_v<TBase>)
    return detail::declareFamily(id, detail::ComponentFamilies::NO_BASE, key);
  else
  {
    static_assert(std::is_base_of_v<TBase, T> && !std::is_same_v<TBase, T>,
                  "a component is declared with the type it derives from");
    static_assert(std::is_convertible_v<T*, TBase*>,
                  "a component derives from its base publicly");
    static_assert(
        detail::BasePartFixed<T, TBase>, "a component's base isn't virtual");
    return detail::declareFamily(
        id, static_cast<uint16_t>(Component<TBase>::getId()), key);
  }
}

} // namespace sfs
