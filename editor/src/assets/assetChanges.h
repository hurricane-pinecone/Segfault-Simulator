#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"

#include <functional>
#include <vector>

/** What the editor does about each kind of asset file changed on disk. */
struct AssetChangeHandlers
{
  /**
   * Models changed: the prefabs placing them healed (healModelPrefabs()), and
   * the scenes' copies dropped.
   */
  std::function<void(const std::vector<sfs::AssetId>& models)> models;
  /** A scriptable object changed: read again, in place. */
  std::function<void(const sfs::AssetId& asset)> scriptableObject;
  /** A prefab changed: dropped, and the open scenes showing it reloaded. */
  std::function<void(const sfs::AssetId& prefab)> prefab;
};

/**
 * Asset files changed on disk by another program or by hand, as the editor's
 * rescans find them (AssetDatabase::takeModified()), held until they can be
 * taken in. Nothing is taken in during Play: the scene is the game's then,
 * Stop restores it, and no file is rewritten for it. Models also wait for the
 * game module, whose types their prefabs' part fields need.
 */
class AssetChanges
{
public:
  /**
   * Holds files found changed, each once.
   * @param modified their ids
   */
  void add(const std::vector<sfs::AssetId>& modified);

  /** Forgets everything held (another project opened). */
  void clear() { m_held.clear(); }

  /** @return whether nothing is held */
  bool empty() const { return m_held.empty(); }

  /**
   * Hands each held change to its kind's handler, unless it has to wait.
   * Models go together, after the others. Files gone from the catalogue, and
   * kinds with no handler, are dropped.
   * @param catalogue the catalogue the ids are in
   * @param playing whether the editor is playing: everything waits
   * @param awaitingModule whether the game module isn't loaded: models wait
   * @param handlers what to do about each kind
   */
  void takeIn(const sfs::AssetDatabase& catalogue,
              bool playing,
              bool awaitingModule,
              const AssetChangeHandlers& handlers);

private:
  std::vector<sfs::AssetId> m_held;
};
