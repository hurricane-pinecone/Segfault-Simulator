# Game scripts

Gameplay is native C++. You write game objects, systems and components as
ordinary classes. The editor compiles them into your project's **game module**
and runs them when you press **Play**. There are no macros, no registration
calls and no scripting language.

## Creating a script

Choose **Scripts → New ...**, pick what to make, and name it. The editor
writes `scripts/<Name>.h` from a template and opens it in the
[Code panel](../index.md#code-panel). To put it in a folder inside `scripts/`
(say `scripts/components/`), right-click that folder in the Assets panel and
choose it there. Type names must be unique across all of `scripts/`.

| New ... | Writes |
| --- | --- |
| GameObject Script | `class Name : public sfs::GameObject` with `onCreate` and `onUpdate` |
| System | `class Name : public sfs::System` registering a `using Entities = sfs::Query<...>` in `create()` and going through `getEntities<Entities>()` in `update()` |
| Service | `class Name : public sfs::Service` with the `create()` that makes its consumers |
| Component | `struct [[sfs::component]] Name { float value = 0.0f; };`, a first field to rename |
| Tag | `struct [[sfs::tag]] Name {};`: a [tag](../../core/reflection/index.md#tags), with no data |
| Relationship | `struct [[sfs::relationship]] Name {};` (see [Relationships](../../core/relationships/index.md)) |
| Scriptable Object Template | `struct Name : sfs::ScriptableObject {};` (see below) |
| Value Struct | `struct [[sfs::reflect]] Name {};`, for fields and lists to hold (see [Value types](../../core/reflection/index.md#value-types-enums-sets-structs-and-lists)) |
| Enum | `enum class [[sfs::reflect]] Name : uint8_t { First, Second };` |
| News Event | `struct [[sfs::event_news]] Name {};` (see [Events](../../core/events/index.md)) |
| Entity News Event | `struct [[sfs::event_entity_news]] Name {};` |
| Request and Response | `struct [[sfs::event_request(NameResponse)]] NameRequest {};` and its `struct [[sfs::event_response]] NameResponse {};` (a name ending in `Request` gives its response that name ending in `Response`; the dialog shows it) |

A GameObject script's template:

```cpp
#pragma once
#include <sfs/sfs.h>

// Behaviour on the entity it's attached to (Add Component > Script).
class Player : public sfs::GameObject
{
protected:
  void onCreate(sfs::Scene& scene) override
  {
  }

  void onUpdate(double deltaTime) override
  {
  }
};
```

A script with a base (a game object, system, service, mesh source or
scriptable object) must be named after its file: the engine finds it by that
name and by the class's base. A component or tag is found by its marker,
wherever it is. See
[Reflection & codegen](../../core/reflection/index.md). You can also add `.cpp`
files to `scripts/`; they're compiled into the module.

| Kind | Base | Runs |
| --- | --- | --- |
| GameObject script | `sfs::GameObject` | On the entity it's attached to: `onCreate`, then `onUpdate` every frame; `onProcessInput` gets the keyboard and mouse |
| System | `sfs::System` | Every frame, over each entity that has its registered components |
| Service | `sfs::Service` | Only when its events bring it something, at the start of a step, on the entities they hand it (see [Services](../../core/services/index.md)) |
| Component | none, marked `[[sfs::component]]` or `[[sfs::tag]]` | Nothing; plain data on an entity, edited in the inspector |
| Mesh source | `sfs::MeshSource` | When a scene is created: adds meshes built in code, by name (see below) |
| Scriptable object | `sfs::ScriptableObject` | Nothing; shared data in `.asset` files (see below) |

A type with no base and no marker (say a grid or a path planner your scripts
use) is just a helper: it's compiled in but isn't a component.

## Using scripts in a scene

- **Game object scripts:** select an entity, choose **Add Component → Script**,
  and pick the class from the dropdown. When the scene plays, an instance of
  that class is created bound to the entity, so its `entity()` is that entity.
  Beside the dropdown, the pencil opens the script's source in the Code panel,
  and the target shows it in the Assets panel.
- **Systems:** in **Scene Settings → Systems**, choose **Add System**. The
  list also offers the engine's optional systems, such as physics. The scene
  saves the list, and the systems are added when it plays.
- **Services:** in **Scene Settings → Services**, below Systems, choose **Add
  Service**. Their order doesn't matter. The scene saves the list, and the
  services are added when it plays, after the systems.
- **Components:** select an entity and choose **Add Component**. Your
  components are listed with the engine's.

Your scripts appear in these lists once they're built (**Ctrl+B** or **Play**).

### Script fields

A game object script's public fields, and private ones marked
`[[sfs::show]]`, are its settings. They appear in the Inspector under the
Script component and are saved **per entity**, so two entities running the
same script can be tuned differently:

```cpp
class Spinner : public sfs::GameObject
{
public:
  [[sfs::range(0, 10)]] float turnsPerSecond = 0.25f;
  glm::vec3 axis{0.0f, 0.0f, 1.0f};
  bool reverse = false;
  ...
};
```

The values in the class are the defaults. An entity's values are applied
before its `onCreate`, so `onCreate` already sees them. Edits are undoable,
like any other. The Inspector shows the fields once the scripts are built.

### Meshes built in code

A mesh source adds procedural models to every scene, under names the scene
refers to, exactly like the built-in `builtin:cube`:

```cpp
class GameModels : public sfs::MeshSource
{
public:
  void build(sfs::MeshLibrary& library) override
  {
    library.add(towerModel(), "mygame:tower");
  }
};
```

The names appear in the Inspector's mesh picker. Prefix them with your game's
name to avoid clashes. If a scene names a mesh that doesn't exist yet (for
example, before the scripts are built), the entity keeps the name and draws
nothing; the Inspector shows it as "(missing)". The mesh appears once it
exists, and saving meanwhile doesn't lose it.
A scene that uses a component that isn't built yet keeps that component's data
and loads it once the module exists. See
[Scene files](../../runtime/serialization/index.md).

### Scriptable objects

A scriptable object holds data many things share, kept in an asset file rather
than on an entity, like Unity's ScriptableObjects: item definitions, enemy
stats, spell types. Declare its type like a component, deriving from
`sfs::ScriptableObject` (or **Scripts → New Scriptable Object Template**):

```cpp
struct ItemDef : sfs::ScriptableObject
{
  std::string displayName;
  [[sfs::range(0, 1000)]] int value = 10;
  sfs::MeshHandle model;
  sfs::AssetRef<ItemDef> upgradesTo; // another item
};
```

Once it's built, right-click a folder in the Assets panel and choose **New
Scriptable Object → Item Def** to make `New Item Def.asset`. Selecting it edits its fields
in the Inspector, and each edit is saved to the file. Double-clicking it opens
its type's declaration in the Code panel. Rename and copy them like any file.

Refer to one from a component, script or another scriptable object with an
`sfs::AssetRef<T>` field. In the Inspector, pick it from the field's list of
the project's assets of that type, or drag one from the Assets panel onto the
field. It's saved as `"asset:<id>"`. In code, `get()` (or `->`) gives the
asset. It's loaded the first time anything asks for it, and every reference
shares that one object. The reference remembers it, so asking again costs
about as much as reading a pointer: call `get()` where you need the asset
rather than keeping the pointer.

```cpp
struct [[sfs::component]] Chest
{
  sfs::AssetRef<ItemDef> loot;
};
...
if (const ItemDef* item = chest.loot.get())
  LOG_INFO("A " + item->displayName);
```

Where a usable value is always wanted (a machine's tuning, say), `getOrDefault()`
gives the asset, or, when the field is unset or its asset is missing, one
default-constructed `T` shared by every caller. The first time that happens
for a type, it logs a warning naming the type:

```cpp
const int worth = chest.loot.getOrDefault().value;
```

The field holds the asset's `sfs::AssetId`: `asset()` reads it, `empty()` says
whether one is set, and `setAsset(id)` points the reference at another asset
(an `sfs::AssetId{}` for none).

An `sfs::AssetRefList<T>` field holds several, in an order that means
something (a crafting recipe's ingredients, a wave's enemy types). The
Inspector shows a row per entry, each a picker like `AssetRef<T>`'s, edited
as every list is: **+** adds a row, a row's **x** removes it, and its handle
is dragged to move it or clicked for Duplicate, Insert Above, Move Up, Move
Down and Remove (see [Enums, structs and lists](../index.md#enums-structs-and-lists)). In code, `get(i)` gives
one entry, `all()` every entry that's there (unset, missing or wrong-type
entries left out), and `contains(asset)` whether the list has one. Each entry
remembers its asset as an `AssetRef` does. `all()` is a range read straight
from the list, so it allocates nothing; copy it into a vector only if you keep
it (`std::vector<const ItemDef*>(range.begin(), range.end())`):

```cpp
struct [[sfs::component]] Recipe
{
  sfs::AssetRefList<ItemDef> ingredients;
};
...
for (const ItemDef* ingredient : recipe.ingredients.all())
  consume(*ingredient);

if (recipe.ingredients.contains(sword))
  LOG_INFO("It needs a sword");
```

A scriptable object holds tables of authored data with a list of
[`[[sfs::reflect]]` structs](../../core/reflection/index.md#value-types-enums-sets-structs-and-lists):
each row is a struct, edited as a list in the Inspector and saved as an array
in the `.asset` file.

```cpp
enum class [[sfs::reflect]] Rarity : uint8_t
{
  Common,
  Rare,
};

struct [[sfs::reflect]] LootRow
{
  sfs::AssetRef<ItemDef> item;
  [[sfs::range(0, 1)]] float chance = 0.5f;
  Rarity rarity = Rarity::Common;
};

struct LootTable : sfs::ScriptableObject
{
  std::vector<LootRow> rows;
};
```

#### Its name

Every scriptable object the engine loads knows its asset's name, the file's
name without the extension, as Unity's `ScriptableObject.name`:
`assetName()` gives "Goblin" for `Goblin.asset`. The engine sets it as it loads
the asset and keeps it current when the file is renamed or moved (at the start
of the next frame, as every catalogue change; after Play stops, in the editor).
It isn't a field: the Inspector doesn't show it and the file doesn't save it,
so a type needs no `name` field of its own to log or show which asset it is:

```cpp
if (const ItemDef* item = chest.loot.get())
  LOG_INFO("Found a " + item->assetName());
```

It's empty on an object the engine didn't load (one made in code). A copy
keeps the name of the asset it was copied from, and assigning another
object's values to one leaves its own name, as the engine's reload in place
does.

#### Deriving from another scriptable object type

A scriptable object type may derive from another reflected one, the engine's
or your own, to add fields to it: a game's trucks are vehicles with a hitch.

```cpp
#include "engine/runtime/navigation/vehicle/vehicleSpec.h"

struct TruckSpec : sfs::VehicleSpec
{
  float hitchHeight = 0.5f;
};
```

A `Truck Spec.asset` holds every level's fields; the Inspector shows the
base's first, each level under its type's name. An `sfs::AssetRef<sfs::VehicleSpec>`
field lists and takes `TruckSpec` assets too. `get()` gives one as a
`VehicleSpec`, and `get<TruckSpec>()` as a `TruckSpec` (null if it's another
kind of vehicle). `getOrDefault<TruckSpec>()` gives the asset as a `TruckSpec`
or, if it isn't one, `TruckSpec`'s shared defaults, warning once that it did:

```cpp
const TruckSpec& truck = vehicle.spec.getOrDefault<TruckSpec>();
```

The base must be
a reflected type with one plain name (no templates, one base only). If its
module isn't loaded the derived type keeps its own fields, and gets the
base's again when it comes back. Only scriptable objects may derive from a
reflected type for now; a component or script deriving from one fails to
compile with a message saying so.

#### Every asset of a type

The [`assets()` facility](../../runtime/facilities/index.md) lists every asset
of a type, for "every item in the game", and finds one by its file's name:

```cpp
void ShopSystem::update(double)
{
  // Every ItemDef asset, and those of types derived from it, by name.
  for (const auto item : assets().all<ItemDef>()) // asset, name, data
    stock(item.asset, item.name, *item.data);

  if (const ItemDef* sword = assets().find<ItemDef>("Sword"))
    feature(*sword);
}
```

`all<T>()` gives a view of the engine's own list (`sfs::AssetList<T>`):
`size()`, `empty()`, `[i]`, iteration and `find(name)`, each item a
`sfs::FoundAsset<T>` with the asset's id (`asset`), its file's name (`name`)
and the object (`data`). The list is made the first time it's asked for,
loading the type's assets, and kept: asking again costs two atomic loads and
a compare, and allocates nothing. It's sorted by name, then path. Two assets
of a type with one name log a warning, and `find()` gives the first by path.
Get the view where it's used, as with any facility, and hand it to a util that
needs it rather than keeping it.

The catalogue keeps itself current. An asset edited in the Inspector (or its
file changed on disk) is reloaded in place at the start of the next frame:
every pointer to it, a list's included, stays good and shows the new values.
One added, removed or renamed is in the next list asked for, and references to
a removed one give null. During Play in the editor, changes are taken in only
after Stop, so references and lists are always safe to read from jobs on
other threads.

Renaming a scriptable object type or its fields updates its `.asset` files, as
for components.

## Talking to the game

A script reaches its scene with `scene()`, and the game with
`scene().tryGame()` (null only for a scene no game runs, such as a test's):

```cpp
void Menu::onProcessInput(const sfs::Input& input)
{
  sfs::Game* game = scene().tryGame();

  if (!game)
    return;

  if (input.keyboard().keyPressed(sfs::Key::Escape))
    game->quit();

  if (input.keyboard().keyPressed(sfs::Key::Enter))
    game->loadScene("scenes/level1.scene");
}
```

| Call | Does |
| --- | --- |
| `game->quit()` | Ends the game once the frame is done. In the editor, it stops Play. |
| `game->loadScene(path)` | Once the frame is done, replaces the scene with another scene file, relative to the project (and to the export folder in a shipped game), and starts its scripts. In the editor, Stop still returns to the scene you were editing. |
| `game->setWindowTitle(text)`, `setFullscreen(on)`, `setWindowSize(w, h)` | Change the game's window. The editor's window isn't the game's, so it ignores these and logs that it did; they apply in the exported game. |
| `scene().findEntity("House")` | The first entity with that name, parents before children; invalid if none |
| `scene().findEntity("Town/House/Door")` | Follows names down from a root entity |
| `scene().findEntities("Lantern")` | Every entity with that name |
| `scene().view<A, B>()` | Every entity carrying all of the given components, for an ad-hoc query (a system tracks its own membership this way automatically) |
| `scene().destroyBranch(entity)` | Destroys an entity and everything below it. `destroyEntity` destroys only the entity; its children become roots. |

### The mouse

Mouse positions are in pixels from the top-left of the game's view: the
window in an exported game, the viewport image in the editor. They mean the same
thing in both. `inView()` says whether the cursor is over the view. To find what
the mouse is over, cast a ray through it:

```cpp
const sfs::Ray ray = cameras().screenRay(input.mouse().getPosition());
if (const auto hit = meshes().pickEntity(ray))
  select(hit->entity);
```

`screenRay` uses the size the scene was last drawn at, so it matches the view
the player is looking at. `pickEntity` hits a mesh where the ray meets its
triangles, so it already follows what the player sees; to hit by physics
shape instead (a collider bigger or smaller than the mesh), use
`physics().raycast` with the same ray; see
[3D physics](../../runtime/physics-3d/index.md), which also covers collision
callbacks. `cameras()`, `meshes()` and `physics()` are the engine's
[facilities](../../runtime/facilities/index.md).

## Play, Stop and Build

| Command | Effect |
| --- | --- |
| **Play** (Ctrl+P) | Builds the scripts and reloads the module, then runs the scene: systems are added and game object scripts attached |
| **Stop** (Ctrl+P) | Ends Play and restores the scene exactly as it was before Play |
| **Scripts → Build** (Ctrl+B) | Builds and reloads the module without playing, so new scripts appear in the editor |

Build output streams into the console, and errors are highlighted. A failed
build leaves the editor in edit mode with the previous module still loaded.
A build compiles three files at a time, so the editor (and WSL, building for
Windows) stays responsive. The **x** at the end of the build's progress bar,
in the status bar, stops it, compilers and all; it counts as a failed build.

Saving a script while a build is already running is safe: the editor notices
what changed since the build began and builds again once it finishes, so
nothing's left compiled from a header that moved on. If scripts keep changing
while it tries, it gives up after a few tries and asks you to build again once
they're saved.

Saving is disabled while playing, so a play session can't overwrite the
scene.

While playing, the viewport shows the game through its
[game camera](../index.md#the-game-camera), and the game owns the keyboard and
mouse **when the viewport has focus**: click the viewport to control the game (its border turns green).
Clicking elsewhere, such as the Code panel, hands the keyboard back to the
editor, so typing never moves the game. The viewport's own camera controls and
shortcuts are off during Play.

## The game module

Each project has a `CMakeLists.txt` (created with the project) that builds
`scripts/` into a shared library:

```cmake
find_package(engine REQUIRED)
sfs_add_game_module(MyGame)
```

`sfs_add_game_module` runs `sfs-codegen` over the scripts and compiles the
generated registration in. The module exports a single entry point,
`sfsRegisterModule`. Because the project is plain CMake, you can open the folder
in any CMake-aware IDE to work on scripts outside the editor.

The editor builds the module in `.sfs/build/<platform>/`, which `.gitignore`
excludes. Each build links its compile database at `.sfs/compile_commands.json`,
where the project's `.clangd` points clangd (it also silences clang's warnings
about the engine's `[[sfs::...]]` attributes, which
[sfs-lsp](../sfs-lsp/index.md) checks instead). It uses the toolchain and engine it was built with, so the module
always matches the engine it runs in. A Windows editor cross-built from WSL runs
these builds back in WSL.

### How reloading works

A module can't be swapped while anything it created still exists: component
storage, game objects and systems all live in its code. So the editor:

1. snapshots the scene,
2. destroys it,
3. unregisters the old module's types and unloads it,
4. loads the new module, which registers its types,
5. creates a fresh scene and restores the snapshot into it.

The editor loads the module from a copy in the temp folder rather than from the
build output. A loaded DLL is locked on Windows, and loading the build output
directly would make the next build fail to overwrite it.
