# Scriptable objects internals

How the scriptable object catalogue and the cached asset references work. What
they are and how game code uses them:
[Scriptable objects](../../../docs/editor/scripting/index.md#scriptable-objects).

## The pieces

- `engine/include/engine/core/assets/assetId.h` (core): `AssetId`, with
  `reference()` / `parseReference()` for the `"asset:<id>"` text files hold.
- `engine/include/engine/core/assets/scriptableObject.h` (core):
  `ScriptableObject` (with its asset's name), `AssetRefBase`, `AssetRef<T>`, `AssetRefListBase`,
  `AssetRefList<T>`, and `detail::ScriptableStamp`, the change stamp. Core
  can't see the runtime, so a reference finds its object through a resolver
  function the runtime installs (`detail::setScriptableObjectResolver`).
- `engine/include/engine/runtime/scriptableObjects/scriptableObjects.h`:
  `ScriptableObjects` (the catalogue: index, loaded objects, per-type lists),
  `AssetList<T>` / `FoundAsset<T>` (the view), and
  `detail::scriptableObjects()`, the process-wide instance. It's `detail`
  because game code reaches it only through `assets().all<T>()` /
  `find<T>()` (`engine/runtime/facilities/assets.h`), which forward to it.
  Hosts (the editor, the player) set it up through `Game::scriptableObjects()`
  (catalogue, meshes, `forget`, `clear`), so neither uses `detail`.
- `Game::update` calls `sync()` once a frame, before the scene updates (the
  editor and the player are Games, so both get it). `ModuleHost` calls
  `clearModule()` before it unloads a module and `typesChanged()` after one
  registers.

## The stamp

One process-wide `std::atomic<uint64_t>` (`ScriptableStamp::s_value`, a static
member exported from the engine library, starting at 1). Every cache records
the stamp it was made at, and is good while the stamp hasn't moved. It moves,
on the main thread only, when a cached answer may have changed:

| Event | What happens | Moves the stamp |
| --- | --- | --- |
| An asset edited (the Inspector calls `forget(id)`) | `sync()` reads it again in place: `ScriptableOps::reset` (assigns `T{}`), then its fields. The object keeps its address | no |
| ... and it now holds another type, or was unreadable, or can't be read now | the object is destroyed (or the failure dropped) and made again when next asked for | yes |
| The AssetDatabase's `version()` moved (a file added, removed, renamed or moved) | `sync()` destroys the objects of assets gone from the catalogue and makes the index again, reading only new or moved files | if an object was destroyed or the index differs |
| `clearModule(module)` | its types' objects destroyed, every list dropped | yes |
| `typesChanged()` (a module registered) | failed loads forgotten, every list dropped | yes |
| `clear()` (`setCatalogue`, `setMeshes` changing) | everything destroyed and dropped | yes |

A missed move would leave a cache pointing at a destroyed object, so every
path that destroys one moves the stamp; the tests destroy through each.

## The asset's name

`ScriptableObject` holds one `std::string`, the asset's file name without the
extension (`assetName()`): 32 bytes on every object (short names live in the
string itself), with the vtable pointer before it. `load()` sets it from the
catalogue record as it makes the object. `reindex()` (a catalogue change,
applied by `sync()` on the main thread) walks the loaded objects and sets the
new name of any renamed one, before the index is made again: one record
lookup and one path stem per loaded object, only when the catalogue changed.
Nothing caches the name but the index (`ScriptableRecord::name`), so a rename
needs no stamp move of its own. The base's copy-assignment keeps the target's
name, so `ScriptableOps::reset` (assigning `T{}`) and the generated
assignment of any derived type leave it alone; the copy constructor copies it.
Readers on other threads are safe for the same reason the objects are: `sync()`
runs when no job reads assets, and is held during the editor's Play.

## AssetRef

`AssetRefBase` is 32 bytes: the `AssetId` (16), the cached object (an
`atomic<const void*>`, already cast to the field's `T`) and the stamp it was
cached at (an `atomic<uint64_t>`, 0 for none).

- **Hit:** `get()` loads the global stamp (relaxed), loads the cached stamp
  (acquire), compares, and loads the cached pointer: about a pointer read,
  1-2 ns, no lock, no call. Was a `std::map<std::string>` lookup and a
  `dynamic_cast`, around 100 ns.
- **Miss** (first use, after `setAsset`, after a stamp move): `resolve()`
  takes a global fill mutex, reads the stamp, asks the resolver (which takes
  the catalogue's mutex and loads the asset on its first use), casts with
  `detail::castTo<T>` (a `dynamic_cast`), and stores the pointer then the
  stamp (release). The fill mutex keeps a pointer and its stamp a pair when
  two threads miss at once. Reading the stamp before the lookup means a stamp
  that moves meanwhile leaves the cache stale, never wrong.
- `get<U>()` for U derived from T: the hit, then one `dynamic_cast` from
  `const T*`.
- `getOrDefault<U>()`: the shared default is `detail::defaultOf<U>()`, one
  function-local static per U in the instantiating module (so a reloaded game
  module starts afresh); the warning flag is a static per T and U.
- `setAsset()` zeroes the cached stamp. Copying a reference copies its cache
  (it's for the same id). The id itself is private, so no write can skip the
  invalidation.
- An unset reference caches null without asking the resolver.

`AssetRefListBase::assets` is a `std::vector<AssetRefBase>`, so each entry
caches its own object. `AssetRefList<T>::all()` is a range of two pointers
whose iterator skips entries that give no T; `contains(p)` is a pointer
compare per entry (each a cache hit).

## The catalogue

All of it is under one `std::recursive_mutex` (recursive because a list being
made loads assets through the same paths a lookup takes), except what's read
lock-free: the stamp, the per-type slots and the lists themselves.

- **Index:** a `shared_ptr<const vector<ScriptableRecord>>`, one record per
  `.asset` file (id, name, path and type: about 100 bytes), sorted by name
  then path. Made on first use, and again only when the catalogue changes;
  each file's type comes from reading it once, reused while its record is
  unchanged.
- **Loaded objects:** an `unordered_map<AssetId, Loaded>` (hashed by
  `AssetIdHash`); a failed load is kept, as null, so it's logged once.
- **Lists:** `unordered_map<string, unique_ptr<ScriptableList>>` keyed by
  `type_info::name()` (the same in every module, unlike `type_info`'s
  address). A list is 16 bytes per asset (the object, already cast to T, and
  its record) plus the `shared_ptr` that keeps its index alive. A derived
  asset is in its own type's list and each base's.
- **Which registered type a T is:** the registered scriptable object type whose
  `ScriptableOps::cppType->name()` equals `typeid(T).name()`, found once per
  list made. A T not registered (the scripts not built) gets an empty list and
  a warning.
- **Slots:** `all<T>()` keeps a static `ScriptableListSlot` (list, owner and
  stamp, each atomic) in the instantiating module, per T. A hit is the global
  stamp, the slot's stamp (acquire) and owner compared, and the list pointer
  loaded: about 2 ns, no allocation. A miss takes the mutex, finds or makes
  the list for the current stamp, and stores the slot (stamp last, release).
- **Retiring:** a list made again after a stamp move replaces the old one,
  which is kept in `m_retired` (a view of it may still be read) until the
  next `clear()`, `clearModule()` or `typesChanged()`, which free them all.
  A shipped game's catalogue never changes, so it retires nothing.
- `AssetList<T>` is two words (the items' pointer and count); `find(name)` is
  a binary search on the records' names.

## Cost

| Call | Cost | Allocates |
| --- | --- | --- |
| `AssetRef::get()`, hit | 3 loads and a compare (~1-2 ns) | no |
| `AssetRef::get<U>()`, U ≠ T | a hit and a `dynamic_cast` | no |
| `AssetRefList::all()`, `contains()` | a hit per entry | no |
| `assets().all<T>()`, hit | 4 loads and 2 compares (~2 ns) | no |
| `assets().find<T>(name)` | `all<T>()` and a binary search of string compares | no |
| `sync()`, nothing changed | 2 compares | no |
| A miss, a list made, a reload | a lock, hash lookups, file reads on first loads | yes |

Nothing allocates per frame. Allocation happens on a catalogue change, on the
first ask of a type after a stamp move, and on an asset's first load.

There's no asset benchmark: the costs above are counted from the code (the
loads and compares a hit makes), not measured. A bench gate of an
`AssetRef` hit against a plain pointer load belongs with the engine's other
benches (`engine/tests/core/*Bench*`) once one is added.

## Threads

- Hits (`AssetRef::get`, `AssetRefList`, `all<T>()`, `find<T>()`) are
  lock-free and safe from jobs.
- Misses take the catalogue's mutex (and a reference's, the fill mutex).
- The stamp moves only on the main thread, in `sync()`, `clear()`,
  `clearModule()` and `typesChanged()`.
- No job sees an asset reloaded or destroyed under it: a shipped game's
  catalogue never changes and nothing calls `forget()`, so its `sync()` is two
  compares, and the editor holds `sync()` back during Play (`setHeld()`,
  applied at the first frame after Stop).
- `forget()`, `sync()` and `setHeld()` are the main thread's (`m_forgotten`
  has no lock).

## Saving

`AssetRef` and `AssetRefList` save as before: `"asset:<32 hex>"` per
reference, `""` for none, so no file changes. The serializer
(`sceneSerializer.cpp`, `assetOf()`) parses on load: an empty string is none,
a reference is its id, and anything else is logged once per type, field and
text, and loads as none (it saves back as `""`). Upper-case hex loads and
saves as lower case.
