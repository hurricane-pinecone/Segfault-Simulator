#pragma once

#include "engine/core/util/hash.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace sfs
{

/**
 * The hash FlatHashMap uses by default: an integer or enum key's bits mixed
 * by mix64(), so keys packed from small fields spread over the whole table.
 * @tparam Key the key's type
 */
template <typename Key>
struct FlatHash
{
  static_assert(std::is_integral_v<Key> || std::is_enum_v<Key>,
                "FlatHash hashes integer and enum keys; give FlatHashMap a "
                "hash of its own for others");

  /**
   * The key's hash.
   * @param key the key
   * @return its hash
   */
  constexpr uint64_t operator()(Key key) const
  {
    return mix64(static_cast<uint64_t>(key));
  }
};

/**
 * A hash map of small plain keys and values in one flat array: open addressing
 * with linear probing and robin-hood placement (Celis, "Robin Hood Hashing",
 * 1986), as Nav2's Smac planner keeps its graph. A key's home is its hash's
 * slot; on the way to a free slot an entry takes the place of any that is
 * nearer its own home, so every key lies close to home and a search for a
 * missing key stops as soon as it meets one nearer home than it would be.
 *
 * clear() is constant time: each slot carries the stamp of the fill it
 * belongs to, and clearing moves the map's stamp on, so a map cleared and
 * filled again for every search allocates nothing once it's grown. It never
 * erases a single key, and it isn't ordered: nothing should depend on where
 * an entry lies.
 *
 * Memory: one array of slots, each a key, a value and two 32-bit words, a
 * power of two of them, grown to twice the size when over 7/8 full. It
 * allocates only when it grows.
 * @tparam Key the key's type, trivially copyable
 * @tparam Value the value's type, trivially copyable
 * @tparam Hash a callable hashing a key to 64 bits
 */
template <typename Key, typename Value, typename Hash = FlatHash<Key>>
class FlatHashMap
{
public:
  /**
   * The bytes its slots take, held or not.
   * @return the bytes
   */
  std::size_t bytes() const { return m_slots.capacity() * sizeof(Slot); }

  /** Empties the map, in constant time, keeping its room. */
  void clear()
  {
    m_size = 0;

    if (++m_stamp != 0)
      return;

    // The stamp wrapped: every slot is marked free afresh, once in four
    // billion clears.
    for (Slot& s : m_slots)
      s.stamp = 0;

    m_stamp = 1;
  }

  /**
   * Whether it holds a key.
   * @param key the key
   * @return true when it does
   */
  bool contains(const Key& key) const { return find(key) != nullptr; }

  /**
   * Whether it holds nothing.
   * @return true when it's empty
   */
  bool empty() const { return m_size == 0; }

  /**
   * A key's value.
   * @param key the key
   * @return its value; null when the key isn't held
   */
  Value* find(const Key& key)
  {
    return const_cast<Value*>(std::as_const(*this).find(key));
  }

  /**
   * A key's value.
   * @param key the key
   * @return its value; null when the key isn't held
   */
  const Value* find(const Key& key) const
  {
    if (m_slots.empty())
      return nullptr;

    std::size_t i = homeOf(key);

    for (uint32_t probe = 0;; ++probe)
    {
      const Slot& s = m_slots[i];

      if (s.stamp != m_stamp || s.probe < probe)
        return nullptr;

      if (s.key == key)
        return &s.value;

      i = (i + 1) & m_mask;
    }
  }

  /**
   * A key's value, held first with a value-initialised one when it isn't.
   * @param key the key
   * @return its value
   */
  Value& operator[](const Key& key) { return *tryEmplace(key, Value{}).first; }

  /**
   * Makes room for a number of keys, so holding that many never grows it.
   * @param count the keys
   */
  void reserve(std::size_t count)
  {
    std::size_t want = MIN_SLOTS;

    while (want - want / 8 < count)
      want *= 2;

    if (want > m_slots.size())
      rehash(want);
  }

  /**
   * How many keys it holds.
   * @return the count
   */
  std::size_t size() const { return m_size; }

  /**
   * How many slots it has: its room, in keys, before it grows, less an
   * eighth.
   * @return the slots
   */
  std::size_t slots() const { return m_slots.size(); }

  /**
   * Holds a key with a value, unless it's held already.
   * @param key the key
   * @param value the value it's held with if it's new
   * @return its value, held now, and whether it was new
   */
  std::pair<Value*, bool> tryEmplace(const Key& key, const Value& value)
  {
    if (Value* held = find(key))
      return {held, false};

    if (m_size + 1 > m_slots.size() - m_slots.size() / 8)
      rehash(m_slots.empty() ? MIN_SLOTS : 2 * m_slots.size());

    return {place(key, value), true};
  }

private:
  static_assert(std::is_trivially_copyable_v<Key> &&
                    std::is_trivially_copyable_v<Value>,
                "FlatHashMap holds trivially copyable keys and values");

  /** A slot: free unless its stamp is the map's. */
  struct Slot
  {
    /** The key held. */
    Key key;
    /** How many slots past its home it lies. */
    uint32_t probe;
    /** The fill it belongs to. */
    uint32_t stamp;
    /** The value held. */
    Value value;
  };

  /**
   * A key's home slot.
   * @param key the key
   * @return the slot's index
   */
  std::size_t homeOf(const Key& key) const
  {
    return static_cast<std::size_t>(m_hash(key)) & m_mask;
  }

  /**
   * Holds a key that isn't held yet, with room for it: robin-hood placement,
   * each entry passed taking the place of any nearer its own home.
   * @param key the key
   * @param value its value
   * @return where its value is held now
   */
  Value* place(Key key, Value value)
  {
    std::size_t i = homeOf(key);
    uint32_t probe = 0;
    Value* placed = nullptr;

    for (;; i = (i + 1) & m_mask, ++probe)
    {
      Slot& s = m_slots[i];

      if (s.stamp != m_stamp)
      {
        s = {.key = key, .probe = probe, .stamp = m_stamp, .value = value};
        ++m_size;
        return placed ? placed : &s.value;
      }

      if (s.probe >= probe)
        continue;

      std::swap(s.key, key);
      std::swap(s.value, value);
      std::swap(s.probe, probe);

      if (!placed)
        placed = &s.value;
    }
  }

  /**
   * Moves every key into a new array of slots.
   * @param slots how many slots, a power of two
   */
  void rehash(std::size_t slots)
  {
    std::vector<Slot> was(slots, Slot{});
    was.swap(m_slots);
    const uint32_t stamp = m_stamp;
    m_mask = slots - 1;
    m_size = 0;
    m_stamp = 1;

    for (const Slot& s : was)
      if (s.stamp == stamp)
        place(s.key, s.value);
  }

  /** The fewest slots a map that holds anything has. */
  static constexpr std::size_t MIN_SLOTS = 16;

  /** Hashes keys. */
  [[no_unique_address]] Hash m_hash;
  /** The slots less one: a hash's low bits are its home. */
  std::size_t m_mask = 0;
  /** How many keys it holds. */
  std::size_t m_size = 0;
  /** The slots. */
  std::vector<Slot> m_slots;
  /** The stamp of the slots holding keys now; 0 is never one. */
  uint32_t m_stamp = 1;
};

/**
 * A set of small plain keys in one flat array: FlatHashMap's table, holding
 * no values. Constant-time clear(), no erase, no order.
 * @tparam Key the key's type, trivially copyable
 * @tparam Hash a callable hashing a key to 64 bits
 */
template <typename Key, typename Hash = FlatHash<Key>>
class FlatHashSet
{
public:
  /**
   * The bytes its slots take, held or not.
   * @return the bytes
   */
  std::size_t bytes() const { return m_map.bytes(); }

  /** Empties the set, in constant time, keeping its room. */
  void clear() { m_map.clear(); }

  /**
   * Whether it holds a key.
   * @param key the key
   * @return true when it does
   */
  bool contains(const Key& key) const { return m_map.contains(key); }

  /**
   * Holds a key.
   * @param key the key
   * @return true when it's new, false when it was held already
   */
  bool insert(const Key& key) { return m_map.tryEmplace(key, {}).second; }

  /**
   * Makes room for a number of keys.
   * @param count the keys
   */
  void reserve(std::size_t count) { m_map.reserve(count); }

  /**
   * How many keys it holds.
   * @return the count
   */
  std::size_t size() const { return m_map.size(); }

  /**
   * How many slots it has.
   * @return the slots
   */
  std::size_t slots() const { return m_map.slots(); }

private:
  /** Nothing: the set's keys hold no value. */
  struct None
  {
  };

  /** The keys, each with nothing. */
  FlatHashMap<Key, None, Hash> m_map;
};

} // namespace sfs
