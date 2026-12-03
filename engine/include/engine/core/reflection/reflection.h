#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/relationTraits.h"

#include <cstdint>
#include <string>
#include <string_view>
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
  String, // std::string
  Vec2,   // glm::vec2
  Vec3,   // glm::vec3
  Vec4,   // glm::vec4
  Quat,   // glm::quat
  Mesh,   // MeshHandle (saved by mesh name)
  Json,   // nlohmann::json: free-form data, saved as-is; not edited directly
  StringList,   // std::vector<std::string>
  AssetRef,     // sfs::AssetRef<T>: a scriptable object of type T (saved as
                // "asset:<id>"; see scriptableObject.h)
  AssetRefList, // sfs::AssetRefList<T>: a list of them (saved as an array)
  Entity,       // sfs::Entity: another entity, resolved at load (saved as a
                // path; see sceneSerializer.h)
  EntityList,   // std::vector<sfs::Entity>: a list of them (saved as an array)
  ShaderParameters, // std::vector<sfs::ShaderParameter>: named values (saved
                    // as an array of {"name", "value"})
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
  // AssetRef, AssetRefList: the scriptable object type it refers to, e.g.
  // "ItemDef"
  std::string assetType;
  // [[sfs::part("name")]]: on an Entity or EntityList field, the model node
  // name (a glob pattern for a list, e.g. "blade-*") the editor fills it from
  std::string part;
  float min = 0.0f;
  float max = 0.0f;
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
  // The type that declares it: the owning type's own name, or a reflected
  // base's for a field it inherits (filled in by TypeRegistry::add).
  std::string owner;
  FieldKind kind = FieldKind::Float;
  FieldAttributes attributes;

  // The field's address inside an object of the owning type.
  void* (*address)(void* object) = nullptr;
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
};

/** Type-erased access to component T on an entity. */
struct ComponentOps
{
  /** Whether the entity has a T. */
  bool (*has)(const Entity& entity) = nullptr;
  /** The entity's T; null if it has none. */
  void* (*get)(const Entity& entity) = nullptr;
  /**
   * Gives the entity a default-made T; null for a relationship, which needs
   * a target (RelationOps::relate).
   */
  void (*add)(const Entity& entity) = nullptr;
  /** Takes the entity's T away; for a relationship, RelationOps::unrelate. */
  void (*remove)(const Entity& entity) = nullptr;
  /** The registry's entities with T, as of its last flush (its query list). */
  const std::vector<Entity>& (*holders)(Registry& registry) = nullptr;
};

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
  /** Whether any source of R points at the entity. */
  bool (*targeted)(const EntityView& target) = nullptr;
  /**
   * The target's sources of R, in id order, read-only, into `out` (cleared
   * first).
   */
  void (*sources)(const EntityView& target,
                  std::vector<EntityView>& out) = nullptr;
};

/**
 * Type-erased access to a registry's scene data T (a type marked
 * [[sfs::scene_data]]): Registry::sceneData<T>() and the rest.
 */
struct SceneDataOps
{
  void* (*get)(Registry& registry) = nullptr; // nullptr if it has none
  /** Default-made; when it has one, that one, with an error logged. */
  void* (*add)(Registry& registry) = nullptr;
  void (*remove)(Registry& registry) = nullptr;
};

/** Making and freeing objects of a scriptable object type
 * (sfs::ScriptableObject). */
struct ScriptableOps
{
  void* (*create)() =
      nullptr; // a new, default object, as an sfs::ScriptableObject*
  void (*destroy)(void* object) = nullptr;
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
  /** Its C++ name, e.g. "TransformComponent". */
  std::string name;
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
  /** The reflected type it derives from; empty for none. */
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
  /** Add a type (replacing any with the same name). */
  void add(TypeInfo type);

  /** `type` and the reflected types it derives from, nearest first. */
  std::vector<std::string> chain(std::string_view type) const;

  /**
   * The type registered as `name`.
   * @param name its C++ name, e.g. "TransformComponent"
   * @return it (valid until the registry next changes), or null
   */
  const TypeInfo* find(std::string_view name) const;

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
  void inheritFields();
  // Fill every derived type's inherited fields in again (inheritFields), and
  // list the referencing types.
  void resolve();

  std::vector<TypeInfo> m_types;
  std::vector<const TypeInfo*> m_referencing;
};

/** Whether a field holds entity references (FieldKind Entity or EntityList). */
inline bool isEntityField(const FieldInfo& field)
{
  return field.kind == FieldKind::Entity || field.kind == FieldKind::EntityList;
}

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
