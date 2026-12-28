# Reflection internals

How type keys, derived types and value types (enums, sets, structs and lists in
reflected fields) work inside the engine and sfs-codegen. What value types are
and how a game marks them:
[Value types](../../../../docs/core/reflection/index.md#value-types-enums-sets-structs-and-lists).

The code is `engine/include/engine/core/reflection/reflection.h` (`FieldKind`,
`EnumInfo`, `ListOps`, `FieldInfo`), `registration.h` (`enumInfo<E>`,
`structType<T>`, `listOps<V>`, `ScriptableOps::reset` and `cppType`),
`enumSet.h`, the serializer's recursion in
`engine/src/runtime/serialization/sceneSerializer.cpp`, and in sfs-codegen
`parser.cpp` (reading), `valueTypes.cpp` (the lookup pass) and
`generator.cpp` (the generated code).

## Type keys

A type's key (`TypeInfo::key`, `ScriptType::key`) is its qualified C++ name. It
is what scene files, prefabs, saves and scriptable object records store, so it
must be the same in every module. Codegen writes a type's own key as a literal
from the qualified name it parsed. Where a key refers to another type
(`FieldAttributes::assetType` and `partType`, `TypeInfo::base`), the generated
code calls `reflect::keyOf<T>()`, which takes the name from the compiler, so a
type spelled through an alias or a using-declaration still gets its real key.

`TypeRegistry` indexes its types by key in a hash map that looks up a
`std::string_view` without copying it. The index is rebuilt when types are
added or a module is removed. Files that name types another way aren't
upgraded: an unknown key is kept as an unresolved type.

## Derived types

A type deriving from another reflected type is `TypeKind::Derived` to the
parser, which sets `TypeModel::component` when it is marked
`[[sfs::component]]`. The generator emits `derivedType<T, Base>()`, which makes
a scriptable object type or a component type from what T is. A component goes
through `componentType<T, Base>()`, which also calls
`declareComponent<T, Base>()`, so registration is what builds the
[component families](../ecs/index.md#component-families). A marked component
deriving from a scriptable object fails a generated static_assert.

A component's `ComponentOps::has` and `get` act on the exact type, so the
serializer and the Inspector handle each component once. `holds` also counts
derived types, and `reflect::holdsFamily()` says whether an entity has any
member of a type's family, which tools check before offering to add one.

## Descriptors

| Kind | `FieldInfo` points at | Its memory |
| --- | --- | --- |
| `Enum`, `EnumSet` | `enumType`: an `EnumInfo` | a function-local static of the generated file, one per enum a field holds |
| `Struct` | `structType`: a `TypeInfo` of kind `Struct` | a function-local static, one per value struct |
| `List` | `list`: a `ListOps`; `element`: a `FieldInfo` for an item | `listOps<V>()`'s static, one per vector or array type and module; the element a static of the field's registration block |

Every descriptor lives in the module that registered it, so it lasts as long
as the module's types, which `TypeRegistry::removeModule` drops before the
module unloads. No pass resolves names at run time and no field looks anything
up: a field holds the pointers. The registry also gets a copy of each value
struct's `TypeInfo` (`registry.add(struct_X())`) for tools; fields never use
that copy.

`EnumInfo::read` and `write` convert a field of the enum to and from
`int64_t` (`static_cast` through the enum's own type, so 8-, 16-, 32- and
64-bit, signed or not, all work). `values` keeps declaration order, aliases
included; `byValue` gives the first name of a value, which is what's saved.

`EnumSet<E>` derives from `EnumSetBase { uint64_t bits; }`, which the
serializer and the Inspector read without knowing E, as `AssetRefBase` serves
`AssetRef<T>`.

`ListOps` reaches a `std::vector<T>` or a `std::array<T, N>` without knowing
T: `item(i)` is `data() + i`, and every call checks its indexes (one out of
range does nothing). `move` is a `std::rotate`. For an array
(`IS_FIXED_LIST<V>`), `fixedSize` is N and `resize`, `insert`, `duplicate`
and `erase` are no-ops, so code that only reads a list needn't know which it
has; code that edits one (the Inspector's `fieldEdits::applyListEdit`, the
serializer) checks `fixedSize` first. An array is a `List` rather than a kind
of its own so that every walk over fields (saving, overrides, migration,
copying between objects, the Inspector's rows) takes it unchanged.

## Generated code

Per codegen run, in an unnamed namespace (so two modules' functions never
meet):

```cpp
const EnumInfo& enum_game_Swing()
{
  static_assert(static_cast<long long>(game::Swing::Inward) >= 0 && ... <= 63,
                "Swing::Inward must be 0..63 for an sfs::EnumSet<Swing> to hold it");
  static const EnumInfo info = enumInfo<game::Swing>(
      "Swing",
      {{"Inward", "Inward", game::Swing::Inward},
       {"Outward", "Outward", game::Swing::Outward}});
  return info;
}

const TypeInfo& struct_game_Wave();   // every value struct declared first

const TypeInfo& struct_game_Wave()
{
  static const TypeInfo info = []
  {
    TypeInfo type = structType<game::Wave>("game::Wave", "Wave", "game");
    // fields as for a component, each with its static_assert
    return type;
  }();
  return info;
}
```

An enum gets its function only where a field (or a list's items) holds it, and
the 0..63 checks only where a set does. Enumerator values are never evaluated
by codegen: the compiler gives them. A list field adds

```cpp
static const FieldInfo element = [&field] { /* kind, attributes, enumType or
                                               structType; address: itself */ }();
field.list = &listOps<std::vector<game::Wave>>();
field.element = &element;
```

An array's type is spelled with its length as written when that's a number
(`std::array<glm::vec3, 3>`), and otherwise read from the field itself
(`std::array<glm::vec3, std::tuple_size_v<std::remove_cvref_t<decltype(
std::declval<game::Banner&>().stripes)>>>`), since a constant's name may not
resolve from the generated file. A private `[[sfs::show]]` field can't be
named that way, so its length must be a number (`field-type` otherwise).
`<array>` is included only when a field is one.

## sfs-codegen: reading and looking up

`parseHeader` records, besides script types:

- `ParseResult::valueStructs`: each struct marked `[[sfs::reflect]]`, with its
  fields, its namespaces (`scopes`) and enclosing classes (`classes`);
- `ParseResult::declarations`: every class, struct and enum with a body, and
  every type alias, outside functions and templates, by qualified name, with
  whether it's marked and, for a struct, what it is when it's more than plain
  data (`role`: "a component", "an event"...). Enums keep their enumerators'
  names.

A field whose spelling `fieldKindOf` doesn't know by itself (a built-in kind,
a list of one, an asset reference) is kept **pending**: kind empty, its
attributes waiting in `pendingAttributes`. After every header is parsed,
`resolveFields` looks each pending field up in a `TypeTable` (the run's
declarations by qualified name), from the declaring type's scopes outward
(`lookupCandidates`, with classes as scopes), following aliases up to 8 deep,
and through `std::vector<...>`, `std::array<..., N>` (`arrayArguments`, which
splits at the last top-level comma) and `sfs::EnumSet<...>`. It sets the kind
(and a list's `element`, an array's `arraySize`, the held type's registered `valueType` and C++
`valueCppType`), applies the waiting attributes (`applyFieldAttribute`, which
the parser uses for known kinds too), and drops a field it can't hold with its
diagnostic. Then `checkValueStructs` walks the value structs depth first for
cycles and depth. `main.cpp` runs the pass between parsing and generating,
applying each header's `sfs-ignore` comments to its findings.

sfs-lsp checks one file as it's typed: `analyse` builds a `TypeTable` from the
project index's declarations (`ProjectIndex::addTypes`, every header but the
one open) and the open header's own, resolves its pending fields, and checks
its own structs' cycles and depth (those across headers are the build's).

### Enum attributes

tree-sitter-cpp can't read an attribute after `enum` / `enum class` (it gives
ERROR nodes that can swallow the rest of a namespace). `enumAttributeRanges`
finds each `[[...]]` there in the text (skipping comments and literals), and
`parseCpp` parses through a `TSInput` that reads those bytes as spaces (line
breaks kept), so every node keeps its byte and row, and the tree is whole. The
parser then reads the attributes from the text between the enum's start and
its name. A file with none is parsed straight from its text, at no cost.
sfs-lsp's documents reparse through `parseCpp` too; a document whose text has
(or had) enum attributes reparses fully rather than incrementally, since an
edit next to one can turn it on or off (`Document::masked`). Every tool that
parses SFS headers should parse with `parseCpp`.

## Saving and loading

`fieldToJson` and `fieldFromJson` recurse: a `Struct` is its `structType`'s
fields at the field's address (`structToJson`, `structFromJson`), a `List`
its `element` at each `item(i)`. One path serves every depth. A list loads by
`resize(0)` then `resize(n)`, so every item starts default-made; an item that
fails is replaced by a default one (`erase`, `insert`). An array
(`arrayFromJson`) loads its first min(N, saved) items in place, leaving the
rest and any that fail as they were (the defaults of the object being
loaded), and logs another length once per type and field. Problems that repeat
per load (an unknown enum name, a number saved for an unnamed value) go
through `logOnce`, keyed by type, field and name, behind a mutex.

## Cost

- **Play:** none. The data is the plain C++ the game wrote.
- **Memory:** per enum a field holds, its names (tens of bytes a value); per
  value struct, one `TypeInfo` (and the registry's copy); per list field, one
  `FieldInfo`; per vector or array type, one `ListOps` (seven function
  pointers and its `fixedSize`). All made on first use. A `PrefabRef` is its
  16-byte `AssetId`.
- **Load, save, Inspector:** as for fields before, per value; one indirect
  call per list item reached. A list allocates once as it loads (its
  `resize`), an array not at all, and JSON as before.
