#pragma once

#include "engine/core/reflection/reflection.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Saved data (scenes, prefabs, the editor's own snapshots) names fields: a
// component's (and a scene's scene data's) under its type's name, a game
// object script's in its ScriptComponent's "fields". When the game module is
// rebuilt with fields renamed, added or removed, these work out what changed by
// comparing the types before and after, and update saved data to match, so
// values follow a renamed field and removed ones don't linger.
//
// A rename is a field that's gone while a new one of the same kind appeared
// in its place (the same position among the type's fields, or the only such
// pair); anything else is a removal and an addition. Types are followed the
// same way: a script, component or system that's gone while a new one of the
// same kind appeared with the same fields (or the only such pair) was
// renamed, and its saved data follows it (with any field changes too).
//
// Value types are followed wherever they're saved: a value struct's fields
// renamed and removed in every struct of it (a field, a list's items, nested
// in other structs), and an enumerator renamed in place (gone while a new
// one with its value appeared, or at its position) in every saved name of it.
namespace fieldMigration
{

/** One field of a layout. */
struct Field
{
  /** Its name. */
  std::string name;
  /** What it holds. */
  sfs::reflect::FieldKind kind;
  /** A List's items' kind (else unused). */
  sfs::reflect::FieldKind element = sfs::reflect::FieldKind::Bool;
  /**
   * The value struct or enum it holds (a Struct, Enum or EnumSet field, or a
   * list of them), by its registered name; else empty.
   */
  std::string valueType;
};

// A type's fields, in declaration order.
struct Layout
{
  std::string type;
  sfs::reflect::TypeKind kind;
  std::vector<Field> fields;
};

/** One enumerator of an enum layout. */
struct Enumerator
{
  /** Its name. */
  std::string name;
  /** Its value. */
  int64_t value = 0;
};

/** A reflected enum's enumerators, in declaration order (aliases included). */
struct EnumLayout
{
  /** The enum's name (EnumInfo::name). */
  std::string name;
  /** Its enumerators. */
  std::vector<Enumerator> values;
};

/** A module's types' layouts, and the enums their fields hold. */
struct Layouts
{
  Layouts() = default;

  /** Just types, written as a list of them. */
  Layouts(std::initializer_list<Layout> types) : types(types) {}

  /** Its types, value structs included. */
  std::vector<Layout> types;
  /** The enums their fields (at any depth) hold. */
  std::vector<EnumLayout> enums;
};

/** The layouts of the types a module registered, and of the enums their
 * fields hold (copied: they outlive its unloading). */
Layouts layoutsOf(const sfs::reflect::TypeRegistry& registry,
                  std::string_view module);

struct TypeChanges
{
  std::map<std::string, std::string> renamed; // old name -> new
  std::set<std::string> removed;
};

struct Changes
{
  /** For the log, e.g. "Spin.degreesPerSecond -> Spin.speed; Spin.axis
   * removed". */
  std::string describe() const;
  bool empty() const
  {
    return components.empty() && scripts.empty() && renamedComponents.empty() &&
           renamedScripts.empty() && renamedSceneScripts.empty() &&
           scriptableObjects.empty() && renamedScriptableObjects.empty() &&
           structs.empty() && enums.empty();
  }

  // Types renamed (old name -> new), by what they are. Components and scene
  // data, both saved under their type's name, share one map.
  std::map<std::string, std::string> renamedComponents;
  std::map<std::string, std::string> renamedScripts;
  // Systems and services, as a scene file lists them by name.
  std::map<std::string, std::string> renamedSceneScripts;
  std::map<std::string, std::string> renamedScriptableObjects;
  // Field changes, by the type's (new) name.
  std::map<std::string, TypeChanges>
      components;                             // by component or scene data type
  std::map<std::string, TypeChanges> scripts; // by game object script
  std::map<std::string, TypeChanges>
      scriptableObjects; // by scriptable object type
  /** Field changes by value struct (its new name), wherever one is saved. */
  std::map<std::string, TypeChanges> structs;
  /** Enumerators renamed (old name -> new), by enum. */
  std::map<std::string, std::map<std::string, std::string>> enums;
  /**
   * Where saved data holds a changed value struct or enum: for each type and
   * value struct (by its new name), its fields that hold one, at any depth.
   * Types are by kind, as their saved data is found: components and scene
   * data, scripts, scriptable objects and value structs.
   */
  std::map<std::string, std::vector<Field>> componentValues;
  std::map<std::string, std::vector<Field>> scriptValues;
  std::map<std::string, std::vector<Field>> scriptableObjectValues;
  std::map<std::string, std::vector<Field>> structValues;
  // Field names still in use by some script after the change (so a saved
  // value that names no script isn't dropped when another script has it).
  std::set<std::string> scriptFieldsNow;
};

/** What changed between two builds of a module's types. */
Changes diff(const Layouts& before, const Layouts& after);

/**
 * Rename and drop fields in saved data: a scene, a prefab file or a snapshot,
 * prefab overrides included. @return whether it changed anything
 */
bool apply(const Changes& changes, nlohmann::json& data);

/**
 * The same for a scriptable object file's contents ({ "type", "fields" }): its
 * type renamed, its fields renamed and dropped. @return whether it changed
 * anything
 */
bool applyToScriptableObject(const Changes& changes, nlohmann::json& contents);

} // namespace fieldMigration
