#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/relationTraits.h"
#include "engine/core/util/typeKey.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace sfs::reflect
{

/** The value types a reflected field can hold. */
enum class FieldKind : uint8_t
{
  Bool,
  Int,  // int / int32_t
  UInt, // unsigned / uint32_t
  Float,
  String,   // std::string
  Vec2,     // glm::vec2
  Vec3,     // glm::vec3
  Vec4,     // glm::vec4
  Quat,     // glm::quat
  Mesh,     // MeshHandle (saved by mesh name)
  Json,     // nlohmann::json: free-form data, saved as-is; not edited directly
  AssetRef, // sfs::AssetRef<T>: a scriptable object of type T (saved as
            // "asset:<id>"; see scriptableObject.h)
  AssetRefList, // sfs::AssetRefList<T>: a list of them (saved as an array)
  Prefab,       // sfs::PrefabRef: a prefab asset (saved as "asset:<id>"; see
                // prefabRef.h)
  Entity,       // sfs::Entity: another entity, resolved at load (saved as a
                // path; see sceneSerializer.h)
  EntityList,   // std::vector<sfs::Entity>: a list of them (saved as an array)
  Enum,         // an enum marked [[sfs::reflect]] (FieldInfo::enumType; saved
                // by the value's name)
  EnumSet,      // sfs::EnumSet<E> (FieldInfo::enumType; saved as an array of
                // names)
  Struct,       // a struct marked [[sfs::reflect]] (FieldInfo::structType;
                // saved as an object of its fields)
  List,         // std::vector<T> or std::array<T, N> of any kind above but
                // Json, AssetRef, AssetRefList, the entity kinds and List
                // (FieldInfo::list, FieldInfo::element; saved as an array)
};

/** Editor hints for a field, from its [[sfs::...]] attributes. */
struct FieldAttributes
{
  bool color = false;  // [[sfs::color]]: edit a vec3/vec4 as a colour
  bool script = false; // [[sfs::script]]: a string naming a game object script
  bool texture =
      false; // [[sfs::texture]]: a string naming a texture ("asset:<id>")
  bool materials =
      false; // [[sfs::materials]]: a string list of a mesh's material slots
  bool material = false; // [[sfs::material]]: a string naming a material
                         // asset ("asset:<id>")
  // [[sfs::emissionLight]]: a setting of the light the component's glowing
  // materials give off; the editor shows it only while one of them can glow
  bool emissionLight = false;
  // [[sfs::showIf(field)]]: the editor shows it only while that bool field
  // (of the same object) is on, e.g. a camera's bloom settings while it
  // blooms; "!field": only while it's off
  std::string showIf;
  bool hasRange = false; // [[sfs::range(min, max)]]
  // AssetRef, AssetRefList: the key of the scriptable object type it refers
  // to, e.g. "game::ItemDef"
  std::string assetType;
  // [[sfs::part("name")]]: on an Entity or EntityList field, the model node
  // name (a glob pattern for a list, e.g. "blade-*") the editor fills it from
  std::string part;
  // [[sfs::part(Component)]]: on an Entity or EntityList field, the component
  // (its key, e.g. "game::AxleComponent") every node the editor fills it from
  // has; with a name too, a node needs both
  std::string partType;
  float min = 0.0f;
  float max = 0.0f;
};

struct TypeInfo;

/** One value of a reflected enum. */
struct EnumValue
{
  /** Its enumerator's name, as declared, e.g. "FrontDoor". */
  std::string name;
  /** Its name in the editor, e.g. "Front Door". */
  std::string displayName;
  /** Its value. */
  int64_t value = 0;
};

/**
 * A reflected enum (one marked [[sfs::reflect]]): its values, and how to read
 * and write a field of it. An alias (`Open = Outward`, a value's old name
 * kept while files still use it) is listed after the name it stands for, so
 * byValue() gives the first name, which is what's saved.
 */
struct EnumInfo
{
  /**
   * The value named `name` exactly.
   * @param name an enumerator's name
   * @return it, or null when no enumerator is called that
   */
  const EnumValue* byName(std::string_view name) const;

  /**
   * The first value declared with `value`.
   * @param value a number the enum may hold
   * @return it, or null when no enumerator has that value
   */
  const EnumValue* byValue(int64_t value) const;

  /** Its C++ name, the class scopes it's nested in included, e.g.
   * "Door::Swing". */
  std::string name;
  /** Every enumerator, in declaration order, aliases included. */
  std::vector<EnumValue> values;
  /** The value of a field of the enum at `field`. */
  int64_t (*read)(const void* field) = nullptr;
  /** Sets a field of the enum at `field` to `value`. */
  void (*write)(void* field, int64_t value) = nullptr;
};

/**
 * Type-erased access to a std::vector<T> or std::array<T, N> field, whatever
 * T: the serializer and the editor go through it, and through the field's
 * `element` for each item. An array's length never changes: its resize,
 * insert, duplicate and erase do nothing.
 */
struct ListOps
{
  /** A std::array's length, N; 0 for a std::vector, which grows and shrinks. */
  std::size_t fixedSize = 0;
  /** How many items the list at `list` holds. */
  std::size_t (*size)(const void* list) = nullptr;
  /** The address of item `i` (below size()). */
  void* (*item)(void* list, std::size_t i) = nullptr;
  /** Gives the list `count` items, default-made ones added at its end. */
  void (*resize)(void* list, std::size_t count) = nullptr;
  /** Puts a default-made item at `at` (up to size()). */
  void (*insert)(void* list, std::size_t at) = nullptr;
  /** Puts a copy of item `i` after it. */
  void (*duplicate)(void* list, std::size_t i) = nullptr;
  /** Takes item `i` out. */
  void (*erase)(void* list, std::size_t i) = nullptr;
  /** Moves item `from` to `to`, the items between shifting over one. */
  void (*move)(void* list, std::size_t from, std::size_t to) = nullptr;
};

/** One reflected field of a type. */
struct FieldInfo
{
  template <typename T>
  T& in(void* object) const
  {
    return *static_cast<T*>(address(object));
  }

  std::string name;        // as declared, e.g. "castsShadow"
  std::string displayName; // for the editor, e.g. "Casts Shadow"
  // The key of the type that declares it: the owning type's own, or a
  // reflected base's for a field it inherits (filled in by
  // TypeRegistry::add).
  std::string owner;
  FieldKind kind = FieldKind::Float;
  FieldAttributes attributes;

  // The field's address inside an object of the owning type.
  void* (*address)(void* object) = nullptr;

  /** Enum, EnumSet: the enum. */
  const EnumInfo* enumType = nullptr;
  /** Struct: the struct, whose fields are at this field's address. */
  const TypeInfo* structType = nullptr;
  /** List: how to reach and change its items. */
  const ListOps* list = nullptr;
  /**
   * List: one item, as a field at the item's own address (its `address`
   * gives the item back), with the list's attributes.
   */
  const FieldInfo* element = nullptr;
};

/** What a reflected type is, which decides how the editor uses it. */
enum class TypeKind : uint8_t
{
  Component,
  System,
  Service, // runs only when its events bring it something (sfs::Service)
  GameObject,
  MeshSource,       // provides procedural meshes (sfs::MeshSource)
  ScriptableObject, // shared data in an .asset file (sfs::ScriptableObject)
  SceneData,        // data the scene holds one of, apart from entities
  Struct, // a plain struct marked [[sfs::reflect]], held by others' fields
};

/** Type-erased access to component T on an entity. */
struct ComponentOps
{
  /** Whether the entity has a T itself, not one derived from it. */
  bool (*has)(const Entity& entity) = nullptr;
  /** Whether the entity has a T or a component derived from it. */
  bool (*holds)(const Entity& entity) = nullptr;
  /** The entity's T itself; null if it has none, or one derived from it. */
  void* (*get)(const Entity& entity) = nullptr;
  /**
   * Gives the entity a default-made T; null for a relationship, which needs
   * a target (RelationOps::relate).
   */
  void (*add)(const Entity& entity) = nullptr;
  /** Takes the entity's T away; for a relationship, RelationOps::unrelate. */
  void (*remove)(const Entity& entity) = nullptr;
  /**
   * The registry's entities with T or a component derived from it, as of its
   * last flush (its query list).
   */
  const std::vector<Entity>& (*holders)(Registry& registry) = nullptr;
};

struct TypeInfo;
class TypeRegistry;

/**
 * Whether an entity has a component of a type's family: the type, one it
 * derives from, or one derived from the same root. It holds one at most, so
 * a tool offers no other to add.
 * @param entity the entity
 * @param type a component type
 * @param registry where the types are registered
 * @return whether it has one
 */
bool holdsFamily(const Entity& entity,
                 const TypeInfo& type,
                 const TypeRegistry& registry);

/**
 * What a relationship type R (a component marked [[sfs::relationship]]) is,
 * and type-erased access to its links, for the serializer and the editor.
 * What they reach comes as read-only views, as everywhere: a tool holding the
 * scene takes a handle with `scene.getEntity(view)`.
 */
struct RelationOps
{
  /** What its sources do when a target is destroyed. */
  OnDeleteTarget onDeleteTarget = OnDeleteTarget::Remove;
  /** Whether a target takes one source. */
  bool oneToOne = false;
  /** Runtime only: never saved, read-only in the editor. */
  bool hidden = false;
  /** The source's target, read-only; invalid when it has none. */
  EntityView (*target)(const EntityView& source) = nullptr;
  /**
   * Gives the source R to `target` (addRelation<R>()), keeping R's data when
   * it had R, else a default-made R.
   * @return false when it's refused (logged)
   */
  bool (*relate)(const Entity& source, const EntityView& target) = nullptr;
  /** Takes R from the source (removeRelation<R>()). */
  void (*unrelate)(const Entity& source) = nullptr;
  /** Whether any source of R points at the entity (it's linked from). */
  bool (*hasSources)(const EntityView& target) = nullptr;
  /**
   * The target's sources of R, in id order, read-only, into `out` (cleared
   * first).
   */
  void (*sources)(const EntityView& target,
                  std::vector<EntityView>& out) = nullptr;
};

/**
 * Type-erased access to a registry's scene data T (a type marked
 * [[sfs::scene_data]]).
 */
struct SceneDataOps
{
  /** Its T: Registry::requireSceneData<T>(). */
  void* (*get)(Registry& registry) = nullptr;
  /**
   * Makes its T at its defaults unless it has one, as the registry does for
   * every registered type (Registry::Registry()); returns its T.
   */
  void* (*make)(Registry& registry) = nullptr;
};

/** Making and freeing objects of a scriptable object type
 * (sfs::ScriptableObject). */
struct ScriptableOps
{
  void* (*create)() =
      nullptr; // a new, default object, as an sfs::ScriptableObject*
  void (*destroy)(void* object) = nullptr;
  /**
   * Sets an object (as an sfs::ScriptableObject*) back to the type's
   * defaults, in place, so pointers to it stay good.
   */
  void (*reset)(void* object) = nullptr;
  /** The C++ type, typeid(T): which registered type a T is. */
  const std::type_info* cppType = nullptr;
};

/**
 * A reflected type: its names, kind, fields and (for components) ops.
 *
 * A type may derive from another reflected type (for now a scriptable object
 * from another one: `struct TruckSpec : sfs::VehicleSpec`), the engine's or
 * a game's. `base` names it, and `fields` holds every level's fields, the
 * base's first (each FieldInfo::owner says which level declares it); the
 * registry fills the inherited ones in, whichever of the two is added first,
 * and drops them again when the base goes (its module unloaded).
 */
struct TypeInfo
{
  /**
   * Its key: its qualified C++ name, e.g. "sfs::TransformComponent", or
   * "Door" for a type in no namespace. What saved files name it by, and the
   * same in every module, so two types of one name in different namespaces
   * are kept apart.
   */
  std::string key;
  /** Its name in the editor, e.g. "Transform". */
  std::string displayName;
  /** The module that registered it, e.g. "engine". */
  std::string module;
  /** What it is, which decides how the editor uses it. */
  TypeKind kind = TypeKind::Component;
  /**
   * A component with no data (an empty struct): it marks an entity; the
   * editor lists it under Tags.
   */
  bool tag = false;
  /**
   * A component marked [[sfs::relationship]]: its source points at a target
   * (`relationOps` holds the rest). The editor lists it under Relationships.
   */
  bool relation = false;
  /** The key of the reflected type it derives from; empty for none. */
  std::string base;
  /** Its fields, a base's first (FieldInfo::owner says whose). */
  std::vector<FieldInfo> fields;
  /** Its component calls; valid when kind == Component. */
  ComponentOps component;
  /** Its relationship's facts and calls; valid when relation is set. */
  RelationOps relationOps;
  /** Making and freeing it; valid when kind == ScriptableObject. */
  ScriptableOps scriptable;
  /** Its scene data calls; valid when kind == SceneData. */
  SceneDataOps sceneData;
};

/**
 * Every reflected type, from the engine and from any game module. One instance
 * per process (it lives in engine-core), so a module loaded at runtime
 * registers into the same registry the editor reads.
 */
class TypeRegistry
{
public:
  /** Add a type (replacing any with the same key). */
  void add(TypeInfo type);

  /**
   * The keys of `type` and the reflected types it derives from, nearest
   * first.
   */
  std::vector<std::string> chain(std::string_view type) const;

  /**
   * The type registered under `key`.
   * @param key its qualified C++ name, e.g. "sfs::TransformComponent"
   * @return it (valid until the registry next changes), or null
   */
  const TypeInfo* find(std::string_view key) const;

  /**
   * Whether `type` is `base` or derives from it through reflected types
   * (false if either isn't registered, or the chain is broken).
   */
  bool isA(std::string_view type, std::string_view base) const;

  /**
   * The component types with an Entity or EntityList field, in registration
   * order, so what handles references visits only them. Like find()'s, the
   * pointers last until the registry next changes.
   */
  const std::vector<const TypeInfo*>& referencingTypes() const
  {
    return m_referencing;
  }

  /** Drop every type a module registered, e.g. before unloading it. */
  void removeModule(std::string_view module);

  /** Every registered type, in registration order. */
  const std::vector<TypeInfo>& types() const { return m_types; }

private:
  // Looks a string up in a map keyed by std::string without copying it.
  struct KeyHash
  {
    using is_transparent = void;

    std::size_t operator()(std::string_view text) const
    {
      return std::hash<std::string_view>{}(text);
    }
  };
  using Index =
      std::unordered_map<std::string, std::size_t, KeyHash, std::equal_to<>>;

  void inheritFields();
  // Index the types by key again, fill every derived type's inherited fields in
  // (inheritFields), and list the referencing types.
  void resolve();

  // Each type's place in m_types, by key.
  Index m_byKey;
  std::vector<const TypeInfo*> m_referencing;
  std::vector<TypeInfo> m_types;
};

/**
 * T's key (TypeInfo::key), from the compiler: its qualified name, whatever
 * alias or using-declaration it's spelled through.
 * @return it, made once for each T
 */
template <typename T>
const std::string& keyOf()
{
  static const std::string key =
      detail::readableTypeName(detail::componentTypeKey<T>());
  return key;
}

/** Whether a field holds entity references (FieldKind Entity or EntityList). */
inline bool isEntityField(const FieldInfo& field)
{
  return field.kind == FieldKind::Entity || field.kind == FieldKind::EntityList;
}

/** Whether a field is a std::vector<std::string> (a List of String). */
inline bool isStringList(const FieldInfo& field)
{
  return field.kind == FieldKind::List && field.element &&
         field.element->kind == FieldKind::String;
}

/** How an entity fits a [[sfs::part]] field: by its name and its component. */
struct PartFit
{
  /** @return whether both do: it's the field's part */
  bool fits() const { return name && component; }

  /** Its name matches the field's pattern (or the field names none). */
  bool name = true;
  /** It has the field's component (or the field names none). */
  bool component = true;
};

/**
 * Whether an entity is a [[sfs::part]] field's part: its name (its
 * NameComponent's) is the part the field's pattern names (matchesPart()), and
 * it has the component the field names, registered in `registry`. The editor's
 * part filling and the development check as a prefab loads both ask this.
 *
 * @param target   the entity
 * @param field    the part field
 * @param registry where the field's component is registered
 * @return how it fits; a component the registry doesn't have as a component
 *         fits nothing
 */
PartFit partFit(const Entity& target,
                const FieldInfo& field,
                const TypeRegistry& registry);

/**
 * The process-wide registry, with the engine's own types already registered.
 */
TypeRegistry& types();

/**
 * Registers the engine's components. Generated by sfs-codegen from the
 * engine's component headers; called by types() on first use.
 */
void registerEngineTypes(TypeRegistry& registry);

} // namespace sfs::reflect
