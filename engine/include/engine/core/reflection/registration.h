#pragma once

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/reflection/reflection.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

// Helpers used by sfs-codegen's generated registration code. Not intended for
// hand-written use: the generator emits these calls from your declarations.
namespace sfs::reflect
{

/**
 * Type-erased component operations for T. A relationship can't be added
 * without a target, so its `add` is null and its `remove` unrelates.
 */
template <typename T>
ComponentOps componentOps()
{
  ComponentOps ops;
  ops.get = [](const Entity& entity) -> void*
  { return entity.getComponent<T>(); };

  // A relationship's holders are its sources, which hold its data.
  if constexpr (detail::IS_RELATION<T>)
  {
    ops.has = [](const Entity& entity)
    { return entity.matches<detail::SourceEnd<T>>(); };
    ops.remove = [](const Entity& entity) { entity.removeRelation<T>(); };
    ops.holders = [](Registry& registry) -> const std::vector<Entity>&
    { return registry.query<detail::SourceEnd<T>>(); };
  }
  else
  {
    ops.has = [](const Entity& entity) { return entity.hasComponent<T>(); };
    ops.add = [](const Entity& entity) { entity.addComponent<T>(); };
    ops.remove = [](const Entity& entity) { entity.removeComponent<T>(); };
    ops.holders = [](Registry& registry) -> const std::vector<Entity>&
    { return registry.query<T>(); };
  }

  return ops;
}

/** Type-erased relationship operations for R, a [[sfs::relationship]]. */
template <typename R>
RelationOps relationOps()
{
  using Traits = detail::RelationTraits<R>;
  RelationOps ops;
  ops.onDeleteTarget = Traits::ON_DELETE_TARGET;
  ops.oneToOne = Traits::ONE_TO_ONE;
  ops.hidden = Traits::HIDDEN;
  ops.target = [](const EntityView& source) { return source.target<R>(); };
  ops.relate = [](const Entity& source, const EntityView& target)
  {
    if (const R* had = source.getComponent<const R>())
    {
      R kept = *had;
      return source.addRelation<R>(target, std::move(kept));
    }

    return source.addRelation<R>(target);
  };
  ops.unrelate = [](const Entity& source) { source.removeRelation<R>(); };
  ops.hasSources = [](const EntityView& target)
  { return target.matches<detail::Targeted<R>>(); };
  ops.sources = [](const EntityView& target, std::vector<EntityView>& out)
  {
    out.clear();
    // The walk gives the entity's own target first, when it has one.
    bool ownTarget = target.target<R>().isValid();

    for (const EntityView& other : target.relations<R>())
    {
      if (ownTarget)
      {
        ownTarget = false;
        continue;
      }

      out.push_back(other);
    }
  };
  return ops;
}

/** A TypeInfo for component T, ready for fields to be appended. An empty T
 * is a tag (TypeInfo::tag). */
template <typename T>
TypeInfo
componentType(std::string name, std::string displayName, std::string module)
{
  TypeInfo type;
  type.name = std::move(name);
  type.displayName = std::move(displayName);
  type.module = std::move(module);
  type.kind = TypeKind::Component;
  type.tag = std::is_empty_v<T> && !detail::IS_RELATION<T>;
  type.component = componentOps<T>();

  if constexpr (detail::IS_RELATION<T>)
  {
    type.relation = true;
    type.relationOps = relationOps<T>();
  }

  return type;
}

/** A TypeInfo for scriptable object type T (an sfs::ScriptableObject), ready
 * for fields to be appended. */
template <typename T>
TypeInfo scriptableObjectType(std::string name,
                              std::string displayName,
                              std::string module)
{
  TypeInfo type;
  type.name = std::move(name);
  type.displayName = std::move(displayName);
  type.module = std::move(module);
  type.kind = TypeKind::ScriptableObject;
  type.scriptable.create = []() -> void*
  { return static_cast<sfs::ScriptableObject*>(new T()); };
  type.scriptable.destroy = [](void* object)
  { delete static_cast<sfs::ScriptableObject*>(object); };
  static_assert(std::is_move_assignable_v<T>,
                "a scriptable object is set back to its defaults in place, by "
                "assigning it a default-made one: give the type no const or "
                "reference fields, and keep its assignment operator");
  type.scriptable.reset = [](void* object)
  { *static_cast<T*>(static_cast<sfs::ScriptableObject*>(object)) = T{}; };
  type.scriptable.cppType = &typeid(T);
  return type;
}

/** A TypeInfo for scene data type T (marked [[sfs::scene_data]]), ready for
 * fields to be appended. */
template <typename T>
TypeInfo
sceneDataType(std::string name, std::string displayName, std::string module)
{
  TypeInfo type;
  type.name = std::move(name);
  type.displayName = std::move(displayName);
  type.module = std::move(module);
  type.kind = TypeKind::SceneData;
  type.sceneData.get = [](Registry& registry) -> void*
  { return registry.sceneData<T>(); };
  type.sceneData.add = [](Registry& registry) -> void*
  { return &registry.addSceneData<T>(); };
  type.sceneData.remove = [](Registry& registry)
  { registry.removeSceneData<T>(); };
  return type;
}

/** One enumerator, as enumInfo() takes it. */
template <typename E>
struct EnumEntry
{
  /** Its name, as declared. */
  const char* name;
  /** Its name in the editor. */
  const char* displayName;
  /** Its value. */
  E value;
};

/**
 * An EnumInfo for E (an enum marked [[sfs::reflect]]), from its enumerators
 * in declaration order, aliases included.
 */
template <typename E>
EnumInfo enumInfo(std::string name, std::initializer_list<EnumEntry<E>> values)
{
  static_assert(std::is_enum_v<E>, "enumInfo describes an enum");
  EnumInfo info;
  info.name = std::move(name);
  info.values.reserve(values.size());

  for (const EnumEntry<E>& entry : values)
    info.values.push_back(
        {entry.name, entry.displayName, static_cast<int64_t>(entry.value)});

  info.read = [](const void* field)
  { return static_cast<int64_t>(*static_cast<const E*>(field)); };
  // A number the enum's type can't hold leaves the field as it was, rather
  // than truncating (or, for an enum with no fixed type, being undefined).
  info.write = [](void* field, int64_t value)
  {
    using Underlying = std::underlying_type_t<E>;

    if (!std::in_range<Underlying>(value))
      return;

    *static_cast<E*>(field) = static_cast<E>(value);
  };
  return info;
}

/**
 * A TypeInfo for T, a plain struct marked [[sfs::reflect]] that fields and
 * lists hold by value, ready for fields to be appended.
 */
template <typename T>
TypeInfo
structType(std::string name, std::string displayName, std::string module)
{
  static_assert(
      std::is_default_constructible_v<T> && std::is_copy_constructible_v<T>,
      "a reflected struct is made default and copied, so it needs a "
      "default constructor and a copy constructor");
  TypeInfo type;
  type.name = std::move(name);
  type.displayName = std::move(displayName);
  type.module = std::move(module);
  type.kind = TypeKind::Struct;
  return type;
}

/** Whether a list type is a std::array, whose length never changes. */
template <typename V>
inline constexpr bool IS_FIXED_LIST = false;

template <typename T, std::size_t N>
inline constexpr bool IS_FIXED_LIST<std::array<T, N>> = true;

/**
 * The ListOps of a std::vector<T> or std::array<T, N> field: one static per
 * list type. Each call checks its indexes, and does nothing for one out of
 * range; an array's resize, insert, duplicate and erase do nothing at all.
 */
template <typename V>
const ListOps& listOps()
{
  using T = typename V::value_type;
  static_assert(
      std::is_default_constructible_v<T> && std::is_copy_constructible_v<T>,
      "a list's items are made default and copied, so they need a "
      "default constructor and a copy constructor");
  static const ListOps ops = []
  {
    ListOps made;
    made.size = [](const void* list)
    { return static_cast<const V*>(list)->size(); };
    made.item = [](void* list, std::size_t i) -> void*
    { return static_cast<V*>(list)->data() + i; };
    made.move = [](void* list, std::size_t from, std::size_t to)
    {
      V& items = *static_cast<V*>(list);

      if (from >= items.size() || to >= items.size() || from == to)
        return;

      const auto at = [&](std::size_t i)
      { return items.begin() + static_cast<std::ptrdiff_t>(i); };

      if (from < to)
        std::rotate(at(from), at(from + 1), at(to + 1));
      else
        std::rotate(at(to), at(from), at(from + 1));
    };

    if constexpr (IS_FIXED_LIST<V>)
    {
      made.fixedSize = std::tuple_size_v<V>;
      made.resize = [](void*, std::size_t) {};
      made.insert = [](void*, std::size_t) {};
      made.duplicate = [](void*, std::size_t) {};
      made.erase = [](void*, std::size_t) {};
      return made;
    }
    else
    {
      made.resize = [](void* list, std::size_t count)
      { static_cast<V*>(list)->resize(count); };
      made.insert = [](void* list, std::size_t at)
      {
        V& items = *static_cast<V*>(list);

        if (at <= items.size())
          items.insert(items.begin() + static_cast<std::ptrdiff_t>(at), T{});
      };
      made.duplicate = [](void* list, std::size_t i)
      {
        V& items = *static_cast<V*>(list);

        if (i >= items.size())
          return;

        T copy = items[i];
        items.insert(items.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                     std::move(copy));
      };
      made.erase = [](void* list, std::size_t i)
      {
        V& items = *static_cast<V*>(list);

        if (i < items.size())
          items.erase(items.begin() + static_cast<std::ptrdiff_t>(i));
      };
      return made;
    }
  }();
  return ops;
}

/**
 * A T from the pointer the editor and serializer hand a field's address
 * function: a scriptable object as its sfs::ScriptableObject (what its
 * ScriptableOps::create gives), anything else as itself. Going through the
 * common base makes a base type's fields work on a derived object.
 */
template <typename T>
T* objectAs(void* object)
{
  if constexpr (std::is_base_of_v<sfs::ScriptableObject, T>)
    return static_cast<T*>(static_cast<sfs::ScriptableObject*>(object));
  else
    return static_cast<T*>(object);
}

/**
 * A TypeInfo for T, which derives from the reflected type `base` (a game's
 * TruckSpec from the engine's VehicleSpec, say): its kind is its base's.
 * For now only scriptable objects may derive from a reflected type.
 */
template <typename T>
TypeInfo derivedType(std::string name,
                     std::string displayName,
                     std::string module,
                     std::string base)
{
  static_assert(std::is_base_of_v<sfs::ScriptableObject, T>,
                "only scriptable objects may derive from another reflected "
                "type for now; derive a component or a script from nothing, "
                "sfs::GameObject, sfs::System or sfs::MeshSource");
  TypeInfo type = scriptableObjectType<T>(
      std::move(name), std::move(displayName), std::move(module));
  type.base = std::move(base);
  return type;
}

/**
 * Access to a member regardless of its access level, for [[sfs::show]] on a
 * private field. An explicit instantiation may name a private member (the
 * standard exempts it from access checking); instantiating MemberAccess there
 * defines the tag's friend accessor, which hands the member pointer back:
 *
 *   struct Tag { using type = int Player::*; friend type memberOf(Tag); };
 *   template struct MemberAccess<Tag, &Player::hitPoints>;
 *   int Player::* pointer = memberOf(Tag{});
 */
template <typename Tag, typename Tag::type Member>
struct MemberAccess
{
  friend typename Tag::type memberOf(Tag) { return Member; }
};

} // namespace sfs::reflect
