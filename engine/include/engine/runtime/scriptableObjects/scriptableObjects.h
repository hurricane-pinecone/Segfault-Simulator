#pragma once

#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace sfs
{

class AssetDatabase;
class MeshLibrary;

namespace detail
{

/** One scriptable object asset in the catalogue's index. */
struct ScriptableRecord
{
  bool operator==(const ScriptableRecord&) const = default;

  /** The asset's id. */
  AssetId asset;
  /** Its file's name, without the extension. */
  std::string name;
  /** Its file's path, relative to the catalogue's root (generic form). */
  std::string path;
  /** The scriptable object type its file holds (empty: unreadable). */
  std::string type;
};

/** One asset in a type's list: the object, already cast, and its record. */
struct ScriptableItem
{
  /** The object, as the list's type (a T*). */
  const void* data = nullptr;
  /** Its asset's record, in the index the list was made from. */
  const ScriptableRecord* record = nullptr;
};

/** Every asset of one C++ type (and its derived types), by name then path. */
struct ScriptableList
{
  /** The index its records are in, kept as long as the list is. */
  std::shared_ptr<const std::vector<ScriptableRecord>> index;
  /** The assets, loaded. */
  std::vector<ScriptableItem> items;
  /** The stamp it was made at. */
  uint64_t stamp = 0;
};

/**
 * Where one module keeps its current list of one C++ type (all<T>()'s
 * static), so asking again is two atomic loads and a compare.
 */
struct ScriptableListSlot
{
  /** The list. */
  std::atomic<const ScriptableList*> list{nullptr};
  /** The catalogue it's from. */
  std::atomic<const void*> owner{nullptr};
  /** The stamp it was made at (0: none yet). */
  std::atomic<uint64_t> stamp{0};
};

} // namespace detail

/**
 * One asset of type T in an AssetList: its id, its file's name (without the
 * extension) and its object. The references last as long as the list.
 */
template <typename T>
struct FoundAsset
{
  /** The asset's id. */
  const AssetId& asset;
  /** Its file's name, without the extension. */
  const std::string& name;
  /** Its object. */
  const T* data;
};

/**
 * Every asset of type T, and of the types derived from it, loaded, in order of
 * name (then path): a view of the catalogue's own list, two words, made with
 * no allocation. Assets that can't be read are left out.
 *
 *   for (const auto item : assets().all<ItemDef>()) // FoundAsset<ItemDef>
 *     LOG_INFO(item.name);
 *
 * It stays good, unchanged, until the scriptable objects are cleared (a scene
 * starts or stops, the game module reloads or the project changes): get it
 * where it's used, as with a facility. An asset edited meanwhile is reloaded
 * in place, so the view shows the new values; one added, removed or renamed is
 * in the next view asked for.
 */
template <typename T>
class AssetList
{
public:
  /** Steps through the list, giving a FoundAsset<T> each. */
  class Iterator
  {
  public:
    using difference_type = std::ptrdiff_t;
    using iterator_category = std::forward_iterator_tag;
    using reference = FoundAsset<T>;
    using value_type = FoundAsset<T>;

    Iterator() = default;

    /** @param at the item it's at */
    inline explicit Iterator(const detail::ScriptableItem* at) : m_at(at) {}

    inline FoundAsset<T> operator*() const { return AssetList::found(*m_at); }

    inline Iterator& operator++()
    {
      ++m_at;
      return *this;
    }

    inline Iterator operator++(int)
    {
      Iterator before = *this;
      ++m_at;
      return before;
    }

    inline bool operator==(const Iterator& other) const
    {
      return m_at == other.m_at;
    }

  private:
    const detail::ScriptableItem* m_at = nullptr;
  };

  AssetList() = default;

  /** @param list the catalogue's list it views (null: an empty one) */
  inline explicit AssetList(const detail::ScriptableList* list)
  {
    if (!list)
      return;

    m_items = list->items.data();
    m_size = list->items.size();
  }

  inline Iterator begin() const { return Iterator(m_items); }

  /** @return whether there are no assets of the type */
  inline bool empty() const { return m_size == 0; }

  inline Iterator end() const { return Iterator(m_items + m_size); }

  /**
   * The asset of a name: a binary search. If several share the name (a
   * warning says so when the list is made), the first by path.
   * @param name the asset's file name, without the extension
   * @return its object; null if there's none of that name
   */
  const T* find(std::string_view name) const
  {
    const detail::ScriptableItem* end = m_items + m_size;
    const detail::ScriptableItem* it = std::lower_bound(
        m_items,
        end,
        name,
        [](const detail::ScriptableItem& item, std::string_view wanted)
        { return item.record->name < wanted; });

    if (it == end || it->record->name != name)
      return nullptr;

    return static_cast<const T*>(it->data);
  }

  /**
   * @param i the asset's place in the list, below size()
   * @return it
   */
  inline FoundAsset<T> operator[](std::size_t i) const
  {
    return found(m_items[i]);
  }

  /** @return the number of assets */
  inline std::size_t size() const { return m_size; }

private:
  inline static FoundAsset<T> found(const detail::ScriptableItem& item)
  {
    return {item.record->asset,
            item.record->name,
            static_cast<const T*>(item.data)};
  }

  const detail::ScriptableItem* m_items = nullptr;
  std::size_t m_size = 0;
};

/**
 * The project's (or game's) scriptable objects: .asset files, each holding the
 * field values of a scriptable object type ({ "formatVersion", "type", "fields"
 * }). Each is loaded on first use and kept until the catalogue drops it; one
 * catalogue per process (detail::scriptableObjects()), like the type
 * registry, so game modules and the editor share it. Game code reaches it
 * through the `assets()` facility: `assets().all<T>()` and
 * `assets().find<T>(name)`.
 *
 * Keeping it current is sync()'s job, once a frame on the main thread (the
 * Game does it before the scene updates): an asset forgotten (its file
 * changed) is reloaded in place, so pointers to it stay good, and the index
 * is made again when the AssetDatabase changes (a renamed asset keeps its
 * object, whose ScriptableObject::assetName() takes the new name). Whenever a
 * cached answer may have changed (an asset added, removed, renamed, made
 * readable or destroyed), the scriptable objects' stamp moves
 * (detail::ScriptableStamp), and every AssetRef cache and list made before is
 * made again on its next use.
 *
 * Lookups are safe from any thread: a cached one takes no lock, and one that
 * isn't takes the catalogue's mutex. sync(), forget(), clear(),
 * clearModule(), typesChanged(), setCatalogue(), setMeshes() and setHeld()
 * are the main thread's, called when no job is reading assets: sync() applies
 * nothing while held, as the editor holds it during Play.
 *
 * Mesh fields name meshes in a scene's mesh library: whoever runs a scene sets
 * it (setMeshes), which starts the cache afresh. Objects of a game module's
 * types must be gone before it's unloaded: clearModule() or clear() first.
 */
class ScriptableObjects
{
public:
  /** An asset found by list(): its id, name and type. */
  struct Entry
  {
    /** The asset's id. */
    AssetId asset;
    /** Its file's name, without the extension. */
    std::string name;
    /** The scriptable object type its file holds. */
    std::string type;
  };

  ScriptableObjects() = default;

  ScriptableObjects(const ScriptableObjects&) = delete;

  ~ScriptableObjects();

  ScriptableObjects& operator=(const ScriptableObjects&) = delete;

  /**
   * Every asset of type T, and of the types derived from it, loaded, by name:
   * a cached view (see AssetList). Asking again, with nothing changed, is two
   * atomic loads and a compare, with no allocation. The first ask after a
   * change makes the list, loading the type's assets.
   * @tparam T a registered scriptable object type
   * @return the view (empty if T isn't registered: the scripts unbuilt)
   */
  template <typename T>
  AssetList<T> all()
  {
    static detail::ScriptableListSlot slot;

    if (slot.stamp.load(std::memory_order_acquire) ==
            detail::ScriptableStamp::current() &&
        slot.owner.load(std::memory_order_relaxed) == this)
      return AssetList<T>(slot.list.load(std::memory_order_relaxed));

    return AssetList<T>(listOf(slot, typeid(T), &detail::castTo<T>));
  }

  /** @return where assets are found (null: nowhere) */
  const AssetDatabase* catalogue() const { return m_catalogue; }

  /**
   * Destroys every loaded asset and drops every list (before a game module is
   * unloaded, say). Caches made before are made again.
   */
  void clear();

  /**
   * Destroys the loaded assets of a module's types and drops every list
   * (ModuleHost does, before it unloads the module: their destructors are its
   * code). Caches made before are made again.
   * @param module the module's name
   */
  void clearModule(std::string_view module);

  /**
   * An .asset file's contents.
   * @param type the scriptable object type it holds
   * @param fields its field values
   * @return the file's JSON
   */
  static nlohmann::json fileContents(const std::string& type,
                                     const nlohmann::json& fields);

  /**
   * The asset of type T (or derived from it) with a name: all<T>().find().
   * @param name the asset's file name, without the extension
   * @return its object; null if there's none of that name
   */
  template <typename T>
  const T* find(std::string_view name)
  {
    return all<T>().find(name);
  }

  /**
   * Reads an asset again at the next sync(), in place: its file changed (the
   * Inspector saved it, say). The object keeps its address.
   * @param asset the asset's id
   */
  void forget(const AssetId& asset);

  /**
   * An asset, loaded the first time it's asked for.
   * @param asset its id
   * @return it; null if none, missing or unreadable
   */
  const ScriptableObject* get(const AssetId& asset);

  /**
   * An asset by reference.
   * @param reference "asset:<id>"
   * @return it; null if none, missing or unreadable
   */
  const ScriptableObject* get(std::string_view reference);

  /**
   * An asset, as a T.
   * @param asset its id, or "asset:<id>"
   * @return it; null if none, missing, unreadable or not a T
   */
  template <typename T, typename Asset>
  const T* get(const Asset& asset)
  {
    return dynamic_cast<const T*>(get(asset));
  }

  /** @return whether changes are held back (see setHeld()) */
  bool held() const { return m_held; }

  /**
   * The project's scriptable objects of a type (by its registered name; empty:
   * every type), with those of the types derived from it, by name: what the
   * editor's pickers offer. Read from the index, so nothing is loaded.
   * @param type the type's registered name
   * @return the assets
   */
  std::vector<Entry> list(std::string_view type = {});

  /**
   * Where assets are found. Forgets everything loaded.
   * @param catalogue the project's catalogue (null: nowhere)
   */
  void setCatalogue(const AssetDatabase* catalogue);

  /**
   * Holds changes back: while held, sync() applies nothing, so no asset is
   * reloaded or destroyed while a running game's jobs may read it (the
   * editor's Play). What waited is applied at the first sync() after.
   * @param held whether to hold them
   */
  void setHeld(bool held) { m_held = held; }

  /**
   * The meshes Mesh fields are found in. Forgets everything loaded, if it
   * changes.
   * @param meshes the scene's meshes (null: none)
   */
  void setMeshes(MeshLibrary* meshes);

  /**
   * Brings the cache up to date, on the main thread, once a frame before the
   * systems update: forgotten assets reloaded in place, and the index made
   * again if the catalogue changed (moving the stamp if what it lists did).
   * With nothing changed it's a compare or two. While held (setHeld()), it
   * applies nothing.
   */
  void sync();

  /**
   * Takes in types a module has just registered (ModuleHost calls it): every
   * list is dropped and the assets that couldn't be loaded are tried again,
   * since their type may be one of them.
   */
  void typesChanged();

  static constexpr std::string_view kExtension = ".asset";

private:
  /** A loaded asset. */
  struct Loaded
  {
    /** The type's destroy, for the object. */
    void (*destroy)(void*) = nullptr;
    /** The object, made by its type's ScriptableOps (null: unreadable). */
    ScriptableObject* object = nullptr;
    /** The type it was loaded as. */
    std::string type;
  };

  using Index = std::vector<detail::ScriptableRecord>;

  // Destroys a loaded asset's object.
  static void destroy(Loaded& loaded);

  // Drops every list (nothing may be viewing one) and moves the stamp.
  void dropLists();

  // Fills a new list of a C++ type from the index, loading its assets.
  void fill(detail::ScriptableList& list,
            const std::type_info& type,
            const void* (*cast)(const ScriptableObject*));

  // The index, made the first time it's asked for (the mutex held).
  const Index& index();

  // Makes the index from the catalogue, taking each file's type from
  // `previous` where its record is unchanged (and it isn't `reread`), else
  // from the file.
  std::shared_ptr<const Index> indexOf(const Index* previous,
                                       const AssetId* reread) const;

  // Makes (or finds) the current list of a C++ type, and puts it in `slot`.
  const detail::ScriptableList*
  listOf(detail::ScriptableListSlot& slot,
         const std::type_info& type,
         const void* (*cast)(const ScriptableObject*));

  // Loads an asset, the mutex held; null if it can't be.
  const ScriptableObject* load(const AssetId& asset);

  // Makes the index again after the catalogue changed, destroying the assets
  // it no longer has; true if a cached answer changed.
  bool reindex();

  // Reads a forgotten asset again; true if a cached answer changed.
  bool reload(const AssetId& asset);

  // The type an asset's file holds, read from it ("" if it can't be read).
  std::string typeOf(const AssetId& asset) const;

  const AssetDatabase* m_catalogue = nullptr;
  uint64_t m_catalogueVersion = 0;
  std::vector<AssetId> m_forgotten;
  bool m_held = false;
  std::shared_ptr<const Index> m_index;
  std::unordered_map<std::string, std::unique_ptr<detail::ScriptableList>>
      m_lists; // by C++ type name (type_info::name(), the same in every module)
  std::unordered_map<AssetId, Loaded, AssetIdHash> m_loaded;
  MeshLibrary* m_meshes = nullptr;
  std::recursive_mutex m_mutex;
  std::vector<std::unique_ptr<detail::ScriptableList>> m_retired;
};

namespace detail
{

/**
 * The process-wide scriptable objects (what AssetRef<T>::get() reads). The
 * engine's own: game code uses the `assets()` facility.
 */
ScriptableObjects& scriptableObjects();

} // namespace detail

} // namespace sfs
