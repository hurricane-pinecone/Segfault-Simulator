# Saves

A game keeps what lasts between runs (progress, unlocks, settings, a saved
game) with `saves()`, on every `sfs::System`, `sfs::Service`,
`sfs::GameObject` and `sfs::Scene`, as Unity has `Application.persistentDataPath`
with `JsonUtility`, and Godot `user://`. Any reflected struct is written to a
named save and read back:

```cpp
#include <sfs/sfs.h>

struct [[sfs::reflect]] Progress
{
  /** Coins kept between runs. */
  int coins = 0;
  /** The names of what's been unlocked. */
  std::vector<std::string> unlocked;
};

class ShopService : public sfs::Service
{
  // ...
  void onRunEnded(const RunEndedEvent& event)
  {
    Progress progress;
    saves().load("progress", progress); // false: none yet, the defaults stand
    progress.coins += event.coins;
    saves().save("progress", progress);
  }
};
```

What can be saved is anything reflection knows: a struct marked
`[[sfs::reflect]]`, a component, scene data. Its fields are saved as a scene
file saves a component's ([scene files](../serialization/index.md)), so every
field kind works: numbers, strings, vectors, enums by name, lists, nested
structs, asset references. Entity fields are saved as null: an entity only
means something in its scene.

## The calls

| Call | What it does |
| --- | --- |
| `save(name, data)` | Writes `data`'s fields as the save `name`, replacing any. Whole or not at all: it's written beside the old one, then moved over it, so a crash mid-write leaves the last save. `false` if it couldn't be written (logged). |
| `load(name, data)` | Reads the save `name` into `data`: the fields the file has are set, the rest keep their values, so a save made before a field was added still loads. `false` if there's no save of that name (no error), or it can't be read or holds another type (logged). |
| `exists(name)` | Whether there's a save of that name. |
| `remove(name)` | Removes the save; `false` if there was none. |
| `available()` | Whether the game has a folder for saves (below). |
| `folder()` | The folder, to show the player, say. |

A save's name is 1 to 64 letters, digits, `-`, `_` and `.`, not starting with
`.`: a name like `../other` that could reach outside the folder is refused and
logged. A struct no reflection knows is refused too, logged once.

## Where saves go

Each save is `<name>.json` in the game's saves folder:

| Platform | Folder |
| --- | --- |
| Windows | `%APPDATA%\SegfaultSimulator\<game>\saves\` |
| Linux | `~/.local/share/SegfaultSimulator/<game>/saves/` |
| macOS | `~/Library/Application Support/SegfaultSimulator/<game>/saves/` |
| Web | the browser's storage for the page's site (IndexedDB) |

`<game>` is the game's name (its game.json's `name`), as the game's log uses.
The editor plays a project with the same folder (the project's name), so what
a game saves while it's made is what the exported game finds. A run's
`--save-dir FOLDER` ([headless runs](../headless/index.md)) puts them elsewhere:
an automated test starts from no saves and leaves the player's alone.

A host sets the folder with `Game::setSaveFolder()`. With none (a tool, a unit
test), `available()` is false and every call does nothing, with one warning a
run.

A save file:

```json
{
  "formatVersion": 1,
  "type": "Progress",
  "data": { "coins": 120, "unlocked": ["Shotgun", "Armour"] }
}
```

A save records the [type key](../../core/reflection/index.md) of what it holds,
its qualified name. If you rename the struct or move it to another namespace,
`load()` refuses the saves your players already have, so settle where a saved
struct lives before you ship it.

## How it works

Saves are read and written there and then, on the calling thread: a save is
small and made now and then (a run's end, a setting changed), never every
frame. Nothing is kept in memory between calls: no cache, no copy of the data;
`saves()` is an empty handle. A call allocates only while it runs (the file's
JSON). The folder is made when the first save is written.

In a browser the game's files live in memory, under `/libsdl/` as SDL places
them. The page mounts that folder on the browser's IndexedDB and loads what it
holds before the game starts (the game waits for it); each save written or
removed is copied back to it in the background (`keepUserFiles()`), so a save
is there on the next visit to the same site. Clearing the site's data in the
browser clears them.

- `engine/runtime/facilities/saves.h`: the facility.
- `engine/runtime/saves/saveStore.h`: the files, through the scene
  serializer's `saveObject()` and `loadObject()`.
- `engine/runtime/game/userFolder.h`: a program's own folder for its user
  files (`userFolder(name)`), which the player's log, the editor's settings and
  saves share, and `keepUserFiles()`, which a browser needs to keep them.
- `engine/web/userFiles.js`: the page's side, linked into every web game.
