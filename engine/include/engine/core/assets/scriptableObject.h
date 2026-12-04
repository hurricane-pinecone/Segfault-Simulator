#pragma once

#include "engine/core/assets/assetId.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <vector>

namespace sfs
{

/**
 * The base of a scriptable object type: shared data kept in an asset file
 * (".asset") rather than on an entity, like Unity's ScriptableObjects. Declare
 * one in your scripts with editable fields, as for a component:
 *
 *   struct ItemDef : sfs::ScriptableObject
 *   {
 *     std::string displayName;
 *     int value = 10;
 *     sfs::MeshHandle model;
 *   };
 *
 * The editor's Assets panel makes them (New Scriptable Object), the Inspector
 * edits them, and anything refers to one with an sfs::AssetRef<ItemDef> field.
 * One asset is shared by everything that uses it, and an edit reloads it in
 * place, so a pointer to it stays good. Game code lists a type's assets with
 * `assets().all<ItemDef>()` (docs/editor/scripting), and an asset knows its
 * own name (assetName()).
 */
struct ScriptableObject
{
public:
  ScriptableObject() = default;

  /** A copy is of the same asset, so it keeps its name. */
  ScriptableObject(const ScriptableObject&) = default;

  ScriptableObject(ScriptableObject&&) noexcept = default;

  virtual ~ScriptableObject() = default;

  /**
   * Takes another object's field values, keeping this one's name: it's still
   * the asset it was (as when the engine reloads an asset in place).
   */
  inline ScriptableObject& operator=(const ScriptableObject&) noexcept
  {
    return *this;
  }

  /** As the copy assignment: the values move, this one's name stays. */
  inline ScriptableObject& operator=(ScriptableObject&&) noexcept
  {
    return *this;
  }

  /**
   * The asset's name: its file's name without the extension ("Goblin" for
   * Goblin.asset), as Unity's ScriptableObject.name. The engine sets it as it
   * loads the asset and keeps it current when the asset is renamed; it's
   * empty for an object it didn't load. It isn't a field: never shown,
   * edited or saved.
   * @return the name
   */
  inline const std::string& assetName() const { return m_assetName; }

private:
  friend class ScriptableObjects;

  std::string m_assetName;
};

namespace detail
{

/**
 * The scriptable objects' change stamp. Every cached lookup (an AssetRef's
 * object, a type's list) remembers the stamp it was made at, and is good
 * while the stamp hasn't moved. The catalogue moves it, on the main thread,
 * whenever a cached answer may have changed: an asset added, removed, renamed
 * or destroyed, a module unloaded, or everything cleared. An edit reloads the
 * asset in place, and doesn't move it.
 */
class ScriptableStamp
{
public:
  /**
   * Moves the stamp, so every cached lookup is made again on its next use.
   * @return the new stamp
   */
  static uint64_t bump();

  /** @return the stamp now (never 0, which no cache is made at) */
  inline static uint64_t current()
  {
    return s_value.load(std::memory_order_relaxed);
  }

private:
  static std::atomic<uint64_t> s_value;
};

/** Casts a scriptable object to T: what a cache of T keeps. */
template <typename T>
const void* castTo(const ScriptableObject* object)
{
  return dynamic_cast<const T*>(object);
}

/**
 * One default-made T, shared by every caller in the module that asks: what
 * AssetRef::getOrDefault() gives when there's no asset. Held in the
 * instantiating module, so a reloaded game module starts afresh.
 */
template <typename T>
const T& defaultOf()
{
  static const T fallback{};
  return fallback;
}

/** A function that finds the scriptable object an id names (or null). */
using ScriptableObjectResolver = const ScriptableObject* (*)(const AssetId&);

/**
 * The scriptable object an id names (null: unset, missing or unreadable),
 * through the resolver the runtime installs (none installed: null).
 * @param asset the asset's id
 * @return the object, loaded the first time it's asked for
 */
const ScriptableObject* findScriptableObject(const AssetId& asset);

/**
 * Installs what findScriptableObject() asks: the runtime installs its
 * catalogue's lookup as it loads.
 * @param resolver the lookup (null: none, so every lookup gives null)
 */
void setScriptableObjectResolver(ScriptableObjectResolver resolver);

/**
 * Logs that a reference to a scriptable object gives no object of the type
 * wanted, so that type's defaults are used. AssetRef::getOrDefault() calls it
 * once per referenced and wanted type.
 * @param asset the reference's asset (invalid: unset)
 * @param referenced the reference's type, as typeid(T)
 * @param wanted the type asked for, as typeid(U) (T itself, or derived from it)
 * @param found whether the reference does give an object, of another type
 */
void warnAssetDefaulted(const AssetId& asset,
                        const std::type_info& referenced,
                        const std::type_info& wanted,
                        bool found);

} // namespace detail

/**
 * What a reference to a scriptable object holds, whatever its type: the
 * asset's id (invalid: none), saved as "asset:<id>", and a cache of the
 * object it names. The serializer and the editor read and write the id
 * through this; code uses the typed sfs::AssetRef<T>, which gets the asset.
 *
 * The cache is made the first time the object is asked for, and is good until
 * the id is set again or the scriptable objects' stamp moves (see
 * detail::ScriptableStamp). A hit is a load of the stamp and a compare.
 * Reading it from several threads at once is safe; setting the id is the
 * owner's, as for any field.
 */
struct AssetRefBase
{
public:
  AssetRefBase() = default;

  /** @param asset the asset it refers to (invalid: none) */
  inline explicit AssetRefBase(const AssetId& asset) : m_asset(asset) {}

  inline AssetRefBase(const AssetRefBase& other) noexcept
      : m_asset(other.m_asset)
  {
    copyCache(other);
  }

  inline AssetRefBase& operator=(const AssetRefBase& other) noexcept
  {
    m_asset = other.m_asset;
    copyCache(other);
    return *this;
  }

  /** @return the asset it refers to (invalid: none) */
  inline const AssetId& asset() const { return m_asset; }

  /** @return whether it refers to no asset */
  inline bool empty() const { return !m_asset.valid(); }

  /** Two references are equal when they name the same asset. */
  inline bool operator==(const AssetRefBase& other) const
  {
    return m_asset == other.m_asset;
  }

  /**
   * Refers to another asset (or, invalid, to none). The next get() finds it.
   * @param asset the asset's id
   */
  inline void setAsset(const AssetId& asset) noexcept
  {
    m_asset = asset;
    m_stamp.store(0, std::memory_order_relaxed);
  }

protected:
  /** How a typed reference casts the object it finds: detail::castTo<T>. */
  using Cast = const void* (*)(const ScriptableObject*);

  /**
   * The object, cast by `cast`, from the cache while it's good, else found
   * and cached.
   * @param cast the typed reference's cast (always the same one for a field)
   * @return the cast object; null if there's none of that type
   */
  inline const void* cached(Cast cast) const
  {
    if (m_stamp.load(std::memory_order_acquire) ==
        detail::ScriptableStamp::current())
      return m_object.load(std::memory_order_relaxed);

    return resolve(cast);
  }

private:
  template <typename>
  friend struct AssetRefList;

  // Takes another reference's cache along with its id (it's for that id).
  inline void copyCache(const AssetRefBase& other) noexcept
  {
    const uint64_t stamp = other.m_stamp.load(std::memory_order_acquire);
    m_object.store(other.m_object.load(std::memory_order_relaxed),
                   std::memory_order_relaxed);
    m_stamp.store(stamp, std::memory_order_release);
  }

  // Finds the object and caches it at the stamp it was found at.
  const void* resolve(Cast cast) const;

  AssetId m_asset;
  mutable std::atomic<const void*> m_object{nullptr};
  mutable std::atomic<uint64_t> m_stamp{0};
};

// A handle: events, lists and components that hold one must stay
// nothrow-movable.
static_assert(std::is_nothrow_move_constructible_v<AssetRefBase> &&
              std::is_nothrow_move_assignable_v<AssetRefBase>);

/**
 * A field referring to a scriptable object of type T (an
 * sfs::ScriptableObject). The editor picks it from the project's assets of
 * that type and of types derived from it; get() gives the asset, loaded the
 * first time anything asks for it and shared by everything that does. The
 * reference caches it, so asking again costs about as much as reading a
 * pointer:
 *
 *   sfs::AssetRef<ItemDef> weapon;
 *   ...
 *   if (const ItemDef* item = weapon.get())
 *     damage = item->value;
 *
 * Where a usable value is always wanted, getOrDefault() gives the asset or, if
 * there isn't one, a shared default T (with one warning per type):
 *
 *   damage = weapon.getOrDefault().value;
 *
 * Both take a type derived from T, for an asset of a derived type:
 *
 *   const TruckSpec& truck = vehicle.spec.getOrDefault<TruckSpec>();
 *
 * T may be only declared where the field is (a component naming another
 * feature's asset type); it must be complete where get() or getOrDefault() is
 * called.
 */
template <typename T>
struct AssetRef : AssetRefBase
{
public:
  using AssetRefBase::AssetRefBase;

  /**
   * The asset, as a U.
   * @tparam U T (the default), or a type derived from T
   * @return the asset; null if none is set, it's missing, or it isn't a U
   */
  template <typename U = T>
  const U* get() const
  {
    static_assert(std::is_base_of_v<T, U>,
                  "AssetRef<T>::get<U>() takes T or a type derived from T");
    const T* found = static_cast<const T*>(cached(&detail::castTo<T>));

    if constexpr (std::is_same_v<T, U>)
      return found;
    else
      return dynamic_cast<const U*>(found);
  }

  /**
   * The asset, as a U; if get<U>() would give null, one default-made U shared
   * by every caller, after a warning (once per T and U) that the defaults are
   * in use. U must be default-constructible.
   * @tparam U T (the default), or a type derived from T
   * @return the asset, or U's defaults
   */
  template <typename U = T>
  const U& getOrDefault() const
  {
    if (const U* found = get<U>())
      return *found;

    static std::atomic<bool> warned{false};

    if (!warned.exchange(true, std::memory_order_relaxed))
      detail::warnAssetDefaulted(
          asset(), typeid(T), typeid(U), get() != nullptr);

    return detail::defaultOf<U>();
  }

  /** @return whether get() gives an asset */
  explicit operator bool() const { return get() != nullptr; }

  /** @return get() */
  const T* operator->() const { return get(); }
};

/**
 * What a list of references to scriptable objects holds, whatever their type:
 * a reference each (an unset one: none). The serializer and the editor read
 * and write it through this; code uses the typed sfs::AssetRefList<T>.
 */
struct AssetRefListBase
{
  /** @return whether the list has no entries */
  bool empty() const { return assets.empty(); }

  bool operator==(const AssetRefListBase&) const = default;

  /** @return how many entries it has, unset ones included */
  std::size_t size() const { return assets.size(); }

  /** The entries, in order: each an asset's id and its cached object. */
  std::vector<AssetRefBase> assets;
};

/**
 * A field listing scriptable objects of type T, in an order that means what
 * the field says (the editor adds, removes and picks each from the project's
 * assets of that type). get(i) gives one, all() every one that's there, and
 * contains() whether one is listed. Each entry caches its asset as an
 * AssetRef does.
 *
 *   sfs::AssetRefList<TyreType> tyres; // the setups it takes, its own first
 *   ...
 *   for (const TyreType* tyre : tyres.all())
 *     offer(*tyre);
 *
 * T may be only declared where the field is; it must be complete where get(),
 * all() or contains() is called.
 */
template <typename T>
struct AssetRefList : AssetRefListBase
{
public:
  /**
   * The assets in a list that are there and are a T, in its order: a range
   * read in place, with no copy. Code that keeps them copies them out
   * (`std::vector<const T*>(range.begin(), range.end())`).
   */
  class Range
  {
  public:
    /** Steps through the entries, skipping unset, missing and other ones. */
    class Iterator
    {
    public:
      using difference_type = std::ptrdiff_t;
      using iterator_category = std::forward_iterator_tag;
      using pointer = const T* const*;
      using reference = const T*;
      using value_type = const T*;

      Iterator() = default;

      /**
       * @param at the entry to start from (the first that gives a T is taken)
       * @param end past the last entry
       */
      Iterator(const AssetRefBase* at, const AssetRefBase* end)
          : m_at(at), m_end(end)
      {
        skip();
      }

      const T* operator*() const { return m_found; }

      Iterator& operator++()
      {
        ++m_at;
        skip();
        return *this;
      }

      Iterator operator++(int)
      {
        Iterator before = *this;
        ++*this;
        return before;
      }

      bool operator==(const Iterator& other) const
      {
        return m_at == other.m_at;
      }

    private:
      // Moves on to the first entry from here that gives a T (or the end).
      void skip()
      {
        for (; m_at != m_end; ++m_at)
          if ((m_found = AssetRefList::entry(*m_at)))
            return;

        m_found = nullptr;
      }

      const AssetRefBase* m_at = nullptr;
      const AssetRefBase* m_end = nullptr;
      const T* m_found = nullptr;
    };

    /**
     * @param begin the list's first entry
     * @param end past its last
     */
    Range(const AssetRefBase* begin, const AssetRefBase* end)
        : m_begin(begin), m_end(end)
    {
    }

    Iterator begin() const { return Iterator(m_begin, m_end); }

    /** @return whether no entry gives a T */
    bool empty() const { return begin() == end(); }

    Iterator end() const { return Iterator(m_end, m_end); }

  private:
    const AssetRefBase* m_begin = nullptr;
    const AssetRefBase* m_end = nullptr;
  };

  /**
   * Every asset in the list that's there and is a T, in its order (unset,
   * missing and other ones left out).
   * @return a range over the list itself: good until the list changes
   */
  Range all() const
  {
    return Range(assets.data(), assets.data() + assets.size());
  }

  /**
   * Whether the list has an asset: a pointer compare per entry.
   * @param asset the asset, as get() or AssetRef::get() gives it
   * @return true if an entry gives it (never for null)
   */
  bool contains(const T* asset) const
  {
    if (!asset)
      return false;

    for (const AssetRefBase& item : assets)
      if (entry(item) == asset)
        return true;

    return false;
  }

  /**
   * The i'th asset.
   * @param i the entry
   * @return it; null if i is past the end, or it's unset, missing or not a T
   */
  const T* get(std::size_t i) const
  {
    return i < assets.size() ? entry(assets[i]) : nullptr;
  }

private:
  // An entry's asset as a T, from its cache.
  static const T* entry(const AssetRefBase& item)
  {
    return static_cast<const T*>(item.cached(&detail::castTo<T>));
  }
};

} // namespace sfs
