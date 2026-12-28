# Scene data internals

How scene data works inside the engine. What it's for and how a game uses it:
[Scene data](../../../../docs/core/ecs/index.md#scene-data).

The code is `engine/include/engine/core/ecs/sceneData.h` (traits, ids and the
compile checks), `engine/src/core/ecs/sceneData.cpp` (the id table), the
storage and calls in `registry.h`, `registry.inl` and `registry.cpp`, the
Service's call in `service.inl`, and `Scene`'s in `scene.h` and `scene.cpp`.

## Marking

`struct [[sfs::scene_data]] Scoreboard` is read by sfs-codegen
(`AttributeId::SceneData`, `TypeKind::SceneData`). It's an error
(`scene-data-declaration`) on a component, an event, a type with a base, or an
unnamed, nested or template type. For each marked type codegen writes, into the
target's traits header (the one with the event traits, which every file of the
target includes first; the engine's own is `engineEventTraits.gen.h`, included
at the end of `sceneData.h` and `eventTraits.h`), a declaration of the type and

```cpp
template <>
struct SceneDataTraits<::game::Scoreboard>
{
  static constexpr bool MARKED = true;
};
```

Files scanned for traits alone (`--events-only`, `EVENT_SOURCES`) get them too,
so a test's `.cpp` or an engine header outside the reflected components can
declare scene data. A type in the reflected headers is also registered for
reflection, `sceneDataType<T>()` (registration.h), as `TypeKind::SceneData`
with `SceneDataOps` (get and make, each given a Registry&).

## The compile checks

- `requireSceneData<T>()` instantiates `detail::RequireSceneData<T>`, whose
  static_assert fails for an unmarked T.
- Making scene data is private to the engine (`Registry::addSceneData()`,
  reached through `detail::SceneDataAccess`), so a game that calls it doesn't
  compile (ecsCompileFail case 14).
- `Component<T>::getId()` instantiates `detail::NotAComponent<T>`, which fails
  for a marked T. Every component call (add, get, has, remove, query terms,
  registerComponent, observe, reflection's ComponentOps) asks for the id, so a
  marked type can't be used as a component anywhere.

## Storage and cost

- Each scene data type gets a slot id from its own table
  (`detail::sceneDataTypeId()`, engine-core, shared by every module as the
  component ids are), cached per module in a function-local static
  (`detail::sceneDataId<T>()`).
- `Registry::m_sceneData` is a dense vector of
  `std::unique_ptr<void, void (*)(void*)>`, indexed by slot id: the object on
  the heap and its deleter.
- The registry's constructor calls `makeSceneData()`: one of every registered
  scene data type, at its defaults, through each type's `SceneDataOps::make`.
  So a game module's types are registered before its scene is made.
- `requireSceneData<T>()` is a bounds check and an index: no hashing, no
  search, no allocation. The object stays where it is until
  `resetSceneData()`.
- A type the registry hasn't got (one sfs-codegen didn't register) is logged as
  an error and made at its defaults, so the game carries on.
- `requireSceneData<const T>()` reads the same slot as a `const T&` (the id is
  `const`-stripped): what every reader but the owner takes. Writing through
  it doesn't compile (ecsCompileFail case 18).
- `resetSceneData()` destroys all of it and makes it afresh at its defaults
  (the editor's `EditorScene::clear()`, before a snapshot is restored).
  `Scene::resetSceneData()` also forgets the file data that didn't load
  (`Scene::unresolvedSceneData()`). The registry's destructor destroys it after its services and systems.

## Scene files

`SceneSerializer::save()` writes `"sceneData": { "Type": { fields } }` (never
for a prefab's content): every reflected scene data type
(`Scene::sceneDataOf()`), each as `saveObject()` writes a component's fields.
`load()` reads it after the entities, each type's fields into the scene's own:

- An unregistered type is kept, verbatim, in the scene's record
  (`Scene::unresolvedSceneData()`) and written back by the next save, as
  `UnresolvedComponents` keeps an entity's.
- A registered type that isn't scene data is logged and kept the same way.
- A scene data type found as a component in an entity's entry is logged and
  kept on the entity's `UnresolvedComponents`, as the file had it.

A JSON object can't hold a key twice (the parser keeps the last), so a
duplicate key in a file isn't seen.

## The editor

Scene Settings > Scene Data lists every registered scene data type, the
engine's first, with the inspector's field widgets (in a prefab's tab, only a
note that a prefab holds none). Add Component lists components only, so scene
data never shows there. Edits go through the history like any scene
edit: a snapshot is a scene save, so it holds the scene data.
