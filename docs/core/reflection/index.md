# Reflection & codegen

Reflection gives the engine a runtime description of your types: their names,
their fields and the editor hints on those fields. The editor's inspector, scene
files and "Add Component" are all built on it, so a component you write shows up
everywhere without any extra code.

You never write reflection by hand. `sfs-codegen` reads your headers at build
time and generates it.

## Writing a reflected type

There are no macros and no registration calls. Every reflected type opts in
with a marker, so a struct you mean as private data never reaches the editor
or a file by accident. A component is marked `[[sfs::component]]`:

```cpp
// Enemy.h
#pragma once
#include <glm/glm/ext/vector_float3.hpp>
#include <string>

struct [[sfs::component]] Enemy
{
  [[sfs::range(0, 1)]] float health = 1.0f;
  [[sfs::color]] glm::vec3 tint{1.0f};
  std::string kind = "goblin";

  [[sfs::hide]] int debugCounter = 0;   // public, but not shown or saved

private:
  [[sfs::show]] float aggression = 0.5f; // private, but shown and saved
  float cache = 0.0f;                    // private: ignored
};
```

These rules decide what is reflected:

- **Components:** a class or struct at namespace scope marked
  `[[sfs::component]]`, wherever it's declared and however many share a
  header, so one header can declare a concern's small components together.
  One with no data at all is a [tag](#tags), marked `[[sfs::tag]]` instead. A
  marked type may [derive from another
  component](../ecs/index.md#component-inheritance), and from nothing else.
  One nested in a class or a function, or a template,
  is warned about and not registered. A type with no base and no marker is
  plain data: never registered, and its fields aren't read.
- **Scripts with an engine base:** a type deriving from `sfs::GameObject` is a
  game object, one deriving from `sfs::System` is a system, one deriving from
  `sfs::Service` a service, one deriving from `sfs::MeshSource` a mesh source,
  and one deriving from `sfs::ScriptableObject` a [scriptable object
  type](../../editor/scripting/index.md#scriptable-objects). These are the
  class named after the file; the match ignores case, so `spawnSystem.h`
  declares `SpawnSystem`. A type deriving from another reflected type
  (`struct TruckSpec : sfs::VehicleSpec`) is that type's kind with the base's
  fields first (`TypeInfo::base`, each `FieldInfo::owner`,
  `TypeRegistry::isA()` / `chain()`). Scriptable objects and components may;
  a field with the name of one of its base's is an error, and not reflected.
- **Fields:** public data members are reflected, in the same way Unity
  serializes public fields. Static, `const` and function members are ignored.
  A type's key, which saved files name it by, is its qualified name
  (`TypeInfo::key`: `"sfs::TransformComponent"`, `"game::Door"`, `"Door"` for
  one in no namespace; `reflect::keyOf<T>()` in code), so types of one name in
  different namespaces are kept apart, a game's and the engine's too. Two types
  with the same key, in one header or across a build's headers, are an error.
- **Events:** a struct marked `[[sfs::event_news]]`,
  `[[sfs::event_entity_news]]`, `[[sfs::event_request(...)]]` or
  `[[sfs::event_response]]` is an [event](../events/index.md) type: codegen
  writes its compile-time traits instead of registering it (it's neither a
  component nor reflected), and a header of only events needs no other type.
  Marked both an event and `[[sfs::component]]` or `[[sfs::tag]]` is warned
  about, and the type is taken as an event.
- **Scene data:** a struct marked `[[sfs::scene_data]]` is
  [scene data](../ecs/index.md#scene-data): reflected with its fields
  (`TypeKind::SceneData`, with `TypeInfo::sceneData`'s get, add and remove on
  a registry), never a component, and codegen writes its compile-time traits
  too. Marked on a component, a tag, an event, a type with a base, or an
  unnamed, nested or template type, it's an error.
- **Value types:** a struct marked `[[sfs::reflect]]` is plain data that
  fields hold by value (a nested struct, a list's items), and an enum marked
  `[[sfs::reflect]]` is one a field can hold. Neither is registered as a
  component. See [Value types](#value-types-enums-sets-structs-and-lists).
- **Relationships:** a struct marked `[[sfs::relationship(...)]]` is a
  component that's a [relationship](../relationships/index.md), with no
  `[[sfs::component]]` beside it: reflected with its fields (the pair's data)
  as a component, with `TypeInfo::relation` set and `TypeInfo::relationOps`
  holding its options and the calls tools use (`target`, `relate`,
  `unrelate`, `targeted`, `sources`). Its `ComponentOps::add` is null, as it
  can't exist without a target, and its `remove` unrelates. Codegen writes its
  compile-time traits too. An unknown or repeated option, or a relationship
  that's also scene data, a tag, an event or a type with a base, is an error.

```cpp
// DoorParts.h: the parts a door's model is made of.
namespace game
{
struct [[sfs::tag]] DoorPanel {};
struct [[sfs::component]] DoorHinge
{
  float maxAngle = 110.0f;
};
} // namespace game
```

A header that registers nothing is warned about (`no-script-type`), with a
fix marking its struct named after the file when it has one; a header of plain
helpers says so with `sfs-ignore-file(no-script-type)`. In a folder named
`components`, such a header's unmarked types are `unmarked-component`
instead, each with the fix that marks it. In a project,
[sfs-lsp](../../editor/sfs-lsp/index.md) also flags a plain struct used as a
component (`addComponent<T>()`, a query term), with the fix that marks it.

### Tags

A component with no data, such as `DoorPanel` above or the engine's
`sfs::SolidObject`, is a **tag**: it marks an entity, and is marked
`[[sfs::tag]]`. A tag has no data members at all, not even hidden ones, and
no base or other marker (each an error, `tag-declaration`); a
`[[sfs::component]]` with no data members is warned about
(`empty-component`), with the fix that makes it a tag. A tag is still a
component everywhere (saved as `"DoorPanel": {}`, queried and added like any
other, `addTag<T>()` reading more naturally than `addComponent<T>()`); only
the editor treats it differently, listing it as a chip under the Inspector's
Tags (`TypeInfo::tag`, from `std::is_empty_v`, which the marker's rules keep
true exactly for tags; an empty relationship isn't a tag, as its target is
its point). A component with only `[[sfs::hide]]` fields isn't empty, so it's
a component, not a tag.

### Attributes

Attributes are standard C++ `[[...]]` attributes in the `sfs::` namespace. The
compiler ignores them: the engine passes GCC `-Wno-attributes=sfs::`, which
silences unknown attributes in that namespace only, and Clang
`-Wno-unknown-attributes`, which silences every unknown attribute (Clang has no
switch for one namespace). sfs-codegen checks the `sfs::` ones, and
[sfs-lsp](../../editor/sfs-lsp/index.md) checks them and the standard ones as
you type.

This table is generated from sfs-codegen's attribute table, which sfs-lsp's
completion and hovers also read:

<!-- sfs-attributes:begin -->
| Attribute | On | Effect | Example |
| --- | --- | --- | --- |
| `[[sfs::range(min, max)]]` | `std::int32_t`, `std::uint32_t` and `float` fields | Edit as a slider between `min` and `max`. | `[[sfs::range(10, 120)]] float fieldOfView = 46.0f;` |
| `[[sfs::color]]` | `glm::vec3` and `glm::vec4` fields | Edit with a colour picker. | `[[sfs::color]] glm::vec3 color{1.0f, 0.85f, 0.6f};` |
| `[[sfs::hide]]` | Any field | Don't reflect this public field. | `[[sfs::hide]] int debugCounter = 0;` |
| `[[sfs::show]]` | Any field | Reflect this private or protected field. | `private:`<br>`[[sfs::show]] float aggression = 0.5f;` |
| `[[sfs::script]]` | `std::string` fields | Edit as a picker of game object scripts. | `[[sfs::script]] std::string script;` |
| `[[sfs::texture]]` | `std::string` fields | Edit as a picker of the project's texture assets, saved as `asset:<id>`. | `[[sfs::texture]] std::string normalMap;` |
| `[[sfs::materials]]` | `std::vector<std::string>` fields | Edit as a material picker for each section of the component's mesh field. | `[[sfs::materials]] std::vector<std::string> materials;` |
| `[[sfs::material]]` | `std::string` fields | Edit as a picker of the project's material assets, saved as `asset:<id>`. | `[[sfs::material]] std::string material;` |
| `[[sfs::emissionLight]]` | Any field | A setting of the light the component's glowing materials give off: the Inspector shows it only while one of its materials can glow. | `[[sfs::emissionLight]] bool lightCastsShadows = true;` |
| `[[sfs::showIf(field)]]` | Any field | The Inspector shows it only while the named `bool` field of the same object is on; `showIf(!field)` shows it only while that field is off. | `bool orthographic = false;`<br>`[[sfs::showIf(orthographic)]] float orthoHeight = 20.0f;`<br>`[[sfs::showIf(!orthographic)]] float fieldOfView = 46.0f;` |
| `[[sfs::part("node-name", Component)]]` | `sfs::Entity` and `std::vector<sfs::Entity>` fields | The model nodes the editor fills it from: by name (on a list, a glob pattern such as `"blade-*"`), by a component they have, or both, in either order. In development, a reference to a node not named so, or lacking the component, logs a warning. Never used at runtime. | `[[sfs::part("deck")]] sfs::Entity deck;`<br>`[[sfs::part("blade-*")]] std::vector<sfs::Entity> blades;`<br>`[[sfs::part(GunComponent)]] std::vector<sfs::Entity> guns;` |
| `[[sfs::component]]` | A type | Register the type as a component: entity data the editor shows, scene files save and queries find. Any number may share a header; a type with no base and no marker is plain data, never registered. | `struct [[sfs::component]] Health { float hp = 100.0f; };` |
| `[[sfs::tag]]` | A type | Register the type as a tag: a component with no data that marks an entity, added with `addTag<T>()` and listed under the Inspector's Tags. It has no data members at all. | `struct [[sfs::tag]] Frozen {};` |
| `[[sfs::reflect]]` | A type | Reflect a plain struct or an enum, so fields and lists can hold it: the Inspector shows it (a foldout, a dropdown) and files save it (an object, the value's name). A field of an unmarked struct or enum is an error. | `struct [[sfs::reflect]] Wave { float delay = 5.0f; };`<br>`enum class [[sfs::reflect]] Swing : uint8_t { Inward, Outward };` |
| `[[sfs::scene_data]]` | A type | Mark the type as scene data: data the scene holds one of, apart from every entity, which every scene holds at its defaults unless authored, read with `requireSceneData<const T>()`, never a component. | `struct [[sfs::scene_data]] Scoreboard { int home = 0; int away = 0; };` |
| `[[sfs::relationship(on_delete_target = delete, one_to_one, hidden)]]` | A type | Mark the component as a relationship: its source points at one target per type, added with `addRelation<R>(target)`, and the engine keeps the link both ways. `on_delete_target = delete` destroys the sources with their target (default: `remove`, they lose it), `one_to_one` lets a target take one source, and `hidden` keeps it out of files. | `struct [[sfs::relationship(one_to_one)]] MountedOn {};` |
| `[[sfs::event_news]]` | A type | Mark the type as news, an event sent with `send(event)` and read by every consumer of it or of its news bases: never a component or reflected. | `struct [[sfs::event_news]] EnemyDiedEvent { sfs::Entity enemy; };` |
| `[[sfs::event_entity_news]]` | A type | Mark the type as news about one entity, sent with `send(entity, event)`: rows give the entity, and `readLatest()` its newest. | `struct [[sfs::event_entity_news]] AlertedEvent { float level; };` |
| `[[sfs::event_request(Success, progress = Progress, failure = Failure)]]` | A type | Mark the type as a request about one entity, asked with a requester and answered (through a `Responder`, or later by entity) with its success response, and with progress and failure responses where it names them (each type `[[sfs::event_response]]`, in one role). | `struct [[sfs::event_request(PathFoundResponse,`<br>`failure = PathFailedResponse)]]`<br>`PathRequest { glm::vec3 goal; };` |
| `[[sfs::event_response]]` | A type | Mark the type as a response, which plays a role in a request (success, progress or failure) and is sent with `respond()`, `progress()` or `fail()`; others may watch it with a consumer, keyed by the request's entity. | `struct [[sfs::event_response]] PathFoundResponse`<br>`{`<br>`std::vector<glm::vec3> points;`<br>`};` |
<!-- sfs-attributes:end -->

An attribute is checked where it's written. One sfs-codegen doesn't know, one
on the wrong target (a field attribute on a type, or the reverse), one whose
arguments don't fit it (`[[sfs::range(1)]]`), and one on a field type it
doesn't apply to (`[[sfs::color]]` on a `float`) are warnings, and the attribute
is ignored. Two warnings keep the attribute: arguments given to one that takes
none (`[[sfs::hide(1)]]` still hides), and a `showIf` naming no reflected `bool`
field of the same type (the Inspector then shows the field).

`[[sfs::show]]` works on private fields without making your class `friend` the
engine. The generated code reaches the member through an explicit template
instantiation, which the C++ standard exempts from access checks.

### Field types

| C++ type | Inspector widget |
| --- | --- |
| `bool` | Checkbox |
| `int` / `int32_t` | Integer drag (or slider with a range) |
| `unsigned` / `uint32_t` | Unsigned drag |
| `float` | Drag (or slider with a range) |
| `std::string` | Text field |
| `glm::vec2` / `vec3` / `vec4` | Vector drags (or a colour picker) |
| `glm::quat` | Euler angles in degrees |
| `sfs::MeshHandle` | Mesh picker; saved by mesh name |
| `sfs::AssetRef<T>` | Picker of the project's [scriptable objects](../../editor/scripting/index.md#scriptable-objects) of type `T`; saved as `asset:<id>` |
| `sfs::AssetRefList<T>` | List editor: a scriptable object picker of type `T` per row, with add, remove, drag to reorder and a row menu (Duplicate, Insert Above, Move Up, Move Down, Remove); saved as a JSON array of `asset:<id>` |
| `sfs::PrefabRef` | Picker of the project's prefabs and models, or one dropped from the Assets panel; saved as `asset:<id>`. See [Prefab system](../../runtime/systems/prefab-system/index.md#naming-the-prefab-in-data) |
| `sfs::Entity` | Another entity (a component only); saved as a path and resolved when the scene or prefab loads (see [Entity references](../../runtime/serialization/index.md#entity-references)) |
| `std::vector<sfs::Entity>` | A list of them (a component only) |
| `nlohmann::json` | Not shown; saved as-is (free-form data, such as a script component's per-entity field values) |
| An enum marked `[[sfs::reflect]]` | A dropdown of its values, each once; saved as the value's name |
| `sfs::EnumSet<E>`, E an enum marked `[[sfs::reflect]]` | A dropdown with a checkbox per value; saved as an array of the values' names |
| A struct marked `[[sfs::reflect]]` | A fold row with its fields nested below; saved as an object of them |
| `std::vector<T>`, T any type above but `bool`, `nlohmann::json`, `sfs::AssetRef<T>`, `sfs::AssetRefList<T>`, the entity references and a list | A list editor (add, remove, insert, duplicate, drag to reorder); saved as a JSON array. `std::vector<std::string>` with `[[sfs::materials]]` is a mesh's material slots |
| `std::array<T, N>`, T any type a `std::vector` holds, or `bool` | N rows, one widget each, with nothing to add, remove or move; saved as a JSON array of N |

The widgets are described in the editor's
[Enums, structs and lists](../../editor/index.md#enums-structs-and-lists).

A field of any other type, including pointers, references and other
containers, is skipped. The build prints a warning that names the field and
its type. A field of a struct or enum that isn't marked `[[sfs::reflect]]` is
an error (see below).

Entity fields are for components only: a scriptable object is shared by many
entities and can't point at one, and a script's field can't yet, so on those
the field is skipped with a warning. Inside `namespace sfs`, `Entity`,
`std::vector<Entity>` and `PrefabRef` are read as the `sfs::` types; elsewhere
spell them with `sfs::`. A `std::array` of entities isn't supported: use a
`std::vector<sfs::Entity>`.
`TypeRegistry::referencingTypes()` lists the component types with an entity
field, and `reflect::isEntityField(field)` tells one.

## Value types: enums, sets, structs and lists

A reflected field can hold more than one value: an enum, a set of an enum's
values, a plain struct of fields, or a list of any of them, growable
(`std::vector`) or fixed (`std::array`). They nest (a list
of structs that hold enums, sets and lists), and they work wherever reflected
fields are: components, scene data, scriptable objects and game object
scripts.

```cpp
// Door.h
#include "engine/core/reflection/enumSet.h"

namespace game
{

enum class [[sfs::reflect]] Swing : uint8_t
{
  Inward,
  Outward,
  Sliding,
};

struct [[sfs::component]] Door
{
  struct [[sfs::reflect]] Hinge
  {
    float angle = 90.0f;
    bool squeaks = false;
  };

  Swing swing = Swing::Inward;                                     // a dropdown
  sfs::EnumSet<Swing> allowed{Swing::Inward, Swing::Outward};      // checkboxes
  Hinge top;                                                       // a foldout
  std::vector<Hinge> extra;                                        // a list
  [[sfs::range(0, 1)]] std::vector<float> wear;                    // a list
  [[sfs::color]] std::array<glm::vec3, 2> faces{glm::vec3(1.0f), glm::vec3(0.6f)}; // two rows
};

} // namespace game
```

### Marking

Every value type opts in with `[[sfs::reflect]]`, as Unreal's `USTRUCT()` and
`UENUM()` and Unity's `[Serializable]` do, so a struct meant as private data
never reaches the editor or a file by accident:

- **A struct:** `struct [[sfs::reflect]] Wave { ... };`, at namespace scope or
  nested in a named class. It's plain data: no base, not a template, and not
  also a component, scene data, a relationship or an event (each an error,
  `value-type-declaration`). Its fields follow the usual rules: public ones
  are reflected, `[[sfs::hide]]` and `[[sfs::show]]` work, and so does every
  field attribute. A header of only value types needs nothing else.
- **An enum:** `enum class [[sfs::reflect]] Swing : uint8_t { ... };`, scoped
  or not, at namespace scope or nested in a named class, with any underlying
  type. The attribute goes after `enum` or `enum class`, where C++ puts an
  enum's attributes. (sfs-codegen and sfs-lsp read it there themselves: the
  C++ grammar they parse with can't, so they hide it from the parser and read
  the text.) Nothing marks a single enumerator, so a sentinel such as `Count`
  shows in the dropdown: keep counts as constants beside the enum.
- **A set:** `sfs::EnumSet<E>` (`engine/core/reflection/enumSet.h`) holds an
  ordinary enum's values as bits, bit *i* for the value *i*, so each value must
  be 0..63 (the generated code checks it at compile time). It has `contains`,
  `insert`, `erase`, `empty`, `==` and a list constructor; a value outside
  0..63 is never held. An enum whose values are already bits (`A = 1, B = 2,
  C = 4`) isn't a set: write the ordinary enum and use an `EnumSet` over it.
- **A list:** `std::vector<T>` of a plain kind (`bool` aside, below), an enum,
  a set, a struct or an `sfs::PrefabRef` needs no mark of its own. An
  attribute on a list applies to its items
  (`[[sfs::range(0, 1)]] std::vector<float> shares`), but for one that's about
  lists itself (`[[sfs::materials]]`).
- **An array:** `std::array<T, N>` holds anything a list does, and `bool`s
  too, always N of them: the Inspector shows N rows with nothing to add,
  remove or move, and it's saved as a JSON array of N. It's a `List` field
  whose `ListOps::fixedSize` is N (its `resize`, `insert`, `duplicate` and
  `erase` do nothing). A file saved with another length loads the items it
  has, keeps the field's defaults for the rest, ignores extras, and logs it
  once per field. N may be a number or a constant
  (`using Palette = std::array<glm::vec3, COLOURS>;`); on a private
  `[[sfs::show]]` field it must be a number.

### How a field's type is found

sfs-codegen looks a field's type up among the declarations of every header
its run reads (a game's whole `scripts/` folder), as C++ looks the name up:
from the type that declares the field, through the classes it's nested in,
then each enclosing namespace out to the global one. A qualified name
(`terrain::Surface`, `::game::terrain::Surface`) is matched the same way, and type
aliases (`using Surface = terrain::Surface;`, `typedef`) are followed, so an alias
of a plain type (`using Speed = float;`) works too. Two declarations of one
name at the level it's found are an error (`ambiguous-type`), unless one is an
alias of the other. A type no header of the run declares is a `field-type`
warning, and the field is skipped: a game's run doesn't read the engine's
headers, so a game field can't yet hold an engine enum or struct.

Value structs are registered too, as `TypeKind::Struct`, under their name
after the classes they're nested in (`Wave`; `Door::Hinge`; namespaces are
left out, as for components), for tools that list types.

### Limits

Each is a diagnostic, and the field is skipped (a warning) or the build stops
(an error):

- **A struct holding itself**, directly or through other structs and lists, is
  an error (`value-struct-cycle`), as is nesting structs more than 8 deep
  (`value-struct-depth`).
- **A component, scene data, an event, a system, a service, a game object or a
  scriptable object** held by value is an error (`component-as-value`): hold
  an `sfs::Entity`, or an `sfs::AssetRef<T>` for a scriptable object, or move
  the data into a `[[sfs::reflect]]` struct.
- **Entity references inside a struct** aren't supported yet: the field is
  skipped with a warning (`entity-in-struct`). Keep the reference on the
  component.
- **A list of lists** is an error (`list-of-list`), arrays included (a
  `std::vector` of `std::array`s, say): put the inner list in a struct.
  `std::vector<bool>` and `std::vector<sfs::AssetRef<T>>` are `field-type`
  warnings: use a struct holding a `bool` (or a `std::array<bool, N>`), or
  `sfs::AssetRefList<T>`. So are arrays of entities or asset references.
- C arrays (`float weights[3]`), `std::optional`, `std::map`, `double` and
  other integer widths aren't field types.
- **An engine enum or struct in a game's field** (`std::vector<sfs::ShaderParameter>`,
  say) is a `field-type` warning, and the field is skipped: a game's run doesn't
  read the engine's headers yet. The engine's own components hold them.

### Renaming a value

An enum is saved by its values' names, so reordering or adding enumerators
changes nothing in any file. To rename a value, keep the old name as an alias
for a while:

```cpp
enum class [[sfs::reflect]] Swing : uint8_t
{
  Inward,
  Outward,
  Sliding,
  Open = Outward, // Outward's old name: files saved with it still load
};
```

Files saved with the old name load, and saving writes the first name for the
value. How each kind is saved: [Scene files](../../runtime/serialization/index.md#enums-sets-structs-and-lists).

The editor also follows a rename it can see, as it does a renamed field: when
the game module is rebuilt, an enumerator that's gone while a new one with
its value appeared (or, failing that, one in its place) is renamed in every
saved name of it in the project's scenes, prefabs and assets, sets and lists
included. A value struct's renamed and removed fields are followed the same
way, wherever the struct is saved: a field, a list's items, nested in other
structs, prefab overrides.

### Performance

None at play: an enum is its underlying integer, an `EnumSet` 8 bytes, an
`sfs::PrefabRef` 16 (the prefab's id), and a struct, list or array is the
plain C++ you wrote, read directly by systems with no
reflection in the loop. Reflection keeps, per enum, its names; per struct, one
`TypeInfo`; per list field, one item description and one `ListOps` per vector or
array type, all built the first time they're needed and kept while the module is
loaded. Lists are configuration: a system iterating thousands of entities
every frame should hold flat data, not a vector per component.

## Diagnostics

`sfs-codegen` reports problems in `file:line: severity: message [rule]` form, so
editors and IDEs can jump to them:

```
scripts/Boss.h:3: error: Monster<int> isn't a base a script type can have. Derive from sfs::GameObject, sfs::ui::Layer, sfs::System, sfs::Service, sfs::MeshSource, sfs::ScriptableObject or another reflected type, or from nothing for a component. [script-base]
scripts/Enemy.h:9: warning: The editor can't edit fields of type std::map<int, int> yet, so the field table is skipped. Use a type the editor can edit. [field-type]
scripts/Enemy.h:10: error: The field mood holds Mood, which isn't marked [[sfs::reflect]], so the editor can't show it and files can't save it. Mark it (enum class [[sfs::reflect]] Mood), or hide the field with [[sfs::hide]]. [unmarked-value-type]
scripts/Enemy.h:12: warning: There is no attribute [[sfs::hdie]]. Use [[sfs::hide]] if that's what you meant. [unknown-sfs-attribute]
```

An error fails the build. A warning never does: the field or attribute it
names is skipped, or kept where the warning above says so.
In the editor's Code panel, sfs-lsp shows the same diagnostics as you type.

The rule at the end is what an `sfs-ignore` comment names to hide a warning:
`// sfs-ignore-file(no-script-type)` below `#pragma once` quietens a helper
header that declares no script type. Errors can't be hidden. See
[Code checks: sfs-lsp](../../editor/sfs-lsp/index.md#sfs-ignore) for the three
forms and every rule.

The generated code also checks each field's type at compile time. If the parser
ever misreads a type, for example through a typedef, the build fails with a
`static_assert` that names the field, rather than corrupting memory at runtime.

## Using reflection

`sfs::reflect::types()` returns the registry for the whole process. The engine's
components are already registered in it, and a game module adds its own types
when it loads.

```cpp
#include "engine/core/reflection/reflection.h"

for (const sfs::reflect::TypeInfo& type : sfs::reflect::types().types())
{
  if (type.kind != sfs::reflect::TypeKind::Component || !type.component.has(entity))
    continue;

  void* component = type.component.get(entity);
  for (const sfs::reflect::FieldInfo& field : type.fields)
    if (field.kind == sfs::reflect::FieldKind::Float)
      field.in<float>(component) *= 2.0f;
}
```

A field of a value type is described by what it holds: an `Enum` or
`EnumSet` field's `enumType` (an `EnumInfo`: the values in declaration order,
each a name, a display name and a number; `byName`, `byValue`, and `read` and
`write` of a field of the enum), a `Struct` field's `structType` (a `TypeInfo`
whose fields are at the field's own address), and a `List` field's `list`
(`ListOps`: `size`, `item`, `resize`, `insert`, `duplicate`, `erase`, `move`)
and `element` (an item, as a field at the item's own address); a
`std::array`'s `ListOps::fixedSize` is its length (0 for a `std::vector`). Code that walks
fields recurses through them:

```cpp
void visit(const sfs::reflect::FieldInfo& field, void* object)
{
  using sfs::reflect::FieldKind;
  void* value = field.address(object);

  if (field.kind == FieldKind::Struct)
    for (const sfs::reflect::FieldInfo& inner : field.structType->fields)
      visit(inner, value);
  else if (field.kind == FieldKind::List)
    for (std::size_t i = 0; i < field.list->size(value); ++i)
      visit(*field.element, field.list->item(value, i));
  else if (field.kind == FieldKind::Enum)
  {
    const int64_t number = field.enumType->read(value);

    if (const sfs::reflect::EnumValue* named = field.enumType->byValue(number))
      LOG_INFO(field.name + " is " + named->name);
  }
}
```

`reflect::isStringList(field)` tells a `std::vector<std::string>`.

Each component type also has type-erased operations: `has`, `get`, `add` and
`remove` on an entity. The entities that have a type, the type-erased
`scene.query<T>()` (as Unity's `FindObjectsOfType(Type)`), are
`scene.holdersOf(type)`: in id order, and empty for a type that isn't a
component. Systems, services and game objects are also registered with
`sfs::scripts()`, along with how to create them in a scene; see
[Game scripts](../../editor/scripting/index.md). A type also records the `module` that registered it, and
`removeModule()` drops a module's types before the module is unloaded.

## Generating reflection in CMake

The engine generates reflection for its own components with the same helper a
project uses:

```cmake
sfs_generate_reflection(myGame
    MODULE game                           # stored on each registered type
    FUNCTION game::registerTypes          # function the generated code defines
    FUNCTION_HEADER game/registration.h   # declares that function
    INCLUDE_ROOT "${CMAKE_SOURCE_DIR}/src"
    HEADERS src/Enemy.h src/Player.h)
```

`sfs-codegen` runs on the build machine. A native build builds it. A
cross-build, such as Windows binaries built from WSL, uses the native build's
copy instead:

```bash
cmake ... -DSFS_CODEGEN_EXECUTABLE=<native-build>/bin/sfs-codegen
```

The generated file is rewritten only when its contents change, so an
unchanged header doesn't trigger a rebuild.
