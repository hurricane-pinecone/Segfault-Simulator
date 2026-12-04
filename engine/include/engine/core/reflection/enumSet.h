#pragma once

#include <cstdint>
#include <initializer_list>
#include <type_traits>

namespace sfs
{

/**
 * What a set of an enum's values holds, whatever the enum: bit i is the value
 * i. The serializer and the editor read and write it through this, as they do
 * an asset reference through AssetRefBase. Use the typed sfs::EnumSet<E>.
 */
struct EnumSetBase
{
  bool operator==(const EnumSetBase&) const = default;

  /** The values held: bit i is the value i (0..63). */
  uint64_t bits = 0;
};

/**
 * A set of an ordinary enum's values, as Unreal's bitmask properties and
 * Godot's `@export_flags` hold them: the editor shows it as a checkbox per
 * value, and it's saved as a list of the values' names.
 *
 *   enum class [[sfs::reflect]] Swing : uint8_t { Inward, Outward, Sliding };
 *
 *   struct [[sfs::component]] Door
 *   {
 *     sfs::EnumSet<Swing> allowed{Swing::Inward, Swing::Outward};
 *   };
 *
 *   if (door.allowed.contains(Swing::Sliding)) { ... }
 *
 * E's values are its members' positions in the set, so each must be 0..63
 * (a reflected field's generated code checks that at compile time). An enum
 * whose values are already bits (`A = 1, B = 2, C = 4`) isn't a set: write
 * the ordinary enum and use an EnumSet over it. A value outside 0..63 is
 * never held: inserting one does nothing.
 */
template <typename E>
struct EnumSet : EnumSetBase
{
  static_assert(std::is_enum_v<E>, "sfs::EnumSet holds an enum's values");

  constexpr EnumSet() = default;

  /** A set holding `values`. */
  constexpr EnumSet(std::initializer_list<E> values)
  {
    for (const E value : values)
      insert(value);
  }

  /** Whether it holds `value`. */
  constexpr bool contains(E value) const { return (bits & bit(value)) != 0; }

  /** Whether it holds no value. */
  constexpr bool empty() const { return bits == 0; }

  /** Takes `value` out, if it's held. */
  constexpr void erase(E value) { bits &= ~bit(value); }

  /** Puts `value` in; one outside 0..63 is ignored. */
  constexpr void insert(E value) { bits |= bit(value); }

  bool operator==(const EnumSet&) const = default;

private:
  // The bit of a value; none for one outside 0..63.
  static constexpr uint64_t bit(E value)
  {
    using Underlying = std::underlying_type_t<E>;
    const auto index = static_cast<Underlying>(value);

    if constexpr (std::is_signed_v<Underlying>)
      if (index < 0)
        return 0;

    if (index > 63)
      return 0;

    return uint64_t{1} << static_cast<unsigned>(index);
  }
};

} // namespace sfs
