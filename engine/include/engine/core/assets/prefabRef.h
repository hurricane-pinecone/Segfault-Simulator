#pragma once

#include "engine/core/assets/assetId.h"

#include <type_traits>

namespace sfs
{

/**
 * A field referring to a prefab asset: a .prefab file, or a model's node tree
 * (what the editor places in a scene). It holds the asset's id (invalid:
 * none), saved as "asset:<id>", so it survives the prefab being renamed or
 * moved. The editor picks it from the project's prefabs and models, or takes
 * one dropped from the Assets panel. Game code makes copies of it with the
 * `prefabs()` facility:
 *
 *   struct [[sfs::component]] Spawner
 *   {
 *     sfs::PrefabRef enemy;
 *   };
 *   ...
 *   prefabs().spawn(spawner.enemy, transform);
 *
 * It's the id alone, sixteen bytes with no cache of its own: a spawn reads the
 * prefab from the scene's asset store, which reads its file once and keeps it.
 */
struct PrefabRef
{
public:
  PrefabRef() = default;

  /** @param asset the prefab it refers to (invalid: none) */
  inline explicit PrefabRef(const AssetId& asset) noexcept : m_asset(asset) {}

  /** @return the prefab it refers to (invalid: none) */
  inline const AssetId& asset() const { return m_asset; }

  /** @return whether it refers to no prefab */
  inline bool empty() const { return !m_asset.valid(); }

  /** @return whether it refers to a prefab */
  inline explicit operator bool() const { return m_asset.valid(); }

  /** Two references are equal when they name the same prefab. */
  bool operator==(const PrefabRef&) const = default;

  /**
   * Refers to another prefab (or, invalid, to none).
   * @param asset the prefab's id
   */
  inline void setAsset(const AssetId& asset) noexcept { m_asset = asset; }

private:
  AssetId m_asset;
};

// A handle: events, lists and components that hold one must stay
// nothrow-movable.
static_assert(std::is_nothrow_move_constructible_v<PrefabRef> &&
              std::is_nothrow_move_assignable_v<PrefabRef>);

} // namespace sfs
