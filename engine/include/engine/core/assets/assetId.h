#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace sfs
{

/**
 * An asset's stable identity: 128 random bits, written as 32 hex digits. It
 * lives in the asset's .meta file, so it survives renames and moves, and is
 * what scenes and code should keep to refer to an asset. Saved files name an
 * asset as a reference, "asset:<32 hex digits>" (reference() and
 * parseReference()).
 */
struct AssetId
{
  /** A new, random id. */
  static AssetId generate();

  auto operator<=>(const AssetId&) const = default;

  /**
   * Reads 32 hex digits.
   * @param text the digits, in either case
   * @return the id; nothing if `text` isn't one
   */
  static std::optional<AssetId> parse(std::string_view text);

  /**
   * Reads a reference as saved files hold one: "asset:<32 hex digits>".
   * @param text the reference
   * @return the id; nothing if `text` isn't a reference
   */
  static std::optional<AssetId> parseReference(std::string_view text);

  /**
   * The reference saved files hold: "asset:<32 hex digits>".
   * @return the reference; empty for an invalid (unset) id
   */
  std::string reference() const;

  /** @return the 32 lowercase hex digits */
  std::string toString() const;

  /** @return whether it names an asset (an unset id is all zeros) */
  bool valid() const { return high != 0 || low != 0; }

  /** The id's first 64 bits. */
  uint64_t high = 0;
  /** The id's last 64 bits. */
  uint64_t low = 0;
};

/** Hashes an AssetId for unordered containers. */
struct AssetIdHash
{
  std::size_t operator()(const AssetId& id) const
  {
    return std::hash<uint64_t>()(id.high ^ (id.low * 31));
  }
};

} // namespace sfs
