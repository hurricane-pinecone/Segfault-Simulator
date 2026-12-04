#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"

#include <string_view>

namespace sfs
{

namespace facility
{

/**
 * The game's assets, as game code uses them (`assets()` on a System, Service,
 * GameObject or Scene): the scriptable object catalogue, and models asked for
 * as the game runs.
 *
 * - all<T>() and find<T>(name) read the scriptable object catalogue: every
 *   asset of a type, as a cached view, and one by name. They're the engine's
 *   process-wide catalogue, so they work in any registry. The view all<T>()
 *   gives may be handed to a job.
 * - requestModel() loads a model through the scene's AssetStore, in the
 *   background when the scene loads that way. A registry with no scene (a
 *   tool or test) has no store: its requests fail, with one warning a run
 *   (available() tells).
 *
 * A value handle, valid for the step that got it: get it where it's used and
 * keep it in no member.
 */
class Assets
{
public:
  /**
   * Every asset of a scriptable object type, and of the types derived from
   * it, loaded, by name: a cached view of the catalogue's list, with no
   * allocation (two atomic loads and a compare, once it's made). Get it where
   * it's used; a util that needs it takes it as a parameter.
   *
   *   for (const auto item : assets().all<ItemDef>())
   *     LOG_INFO(item.name + ": " + std::to_string(item.data->value));
   *
   * @tparam T a scriptable object type
   * @return the view, whose items are FoundAsset<T> (asset, name, data)
   */
  template <typename T>
  AssetList<T> all() const
  {
    return detail::scriptableObjects().all<T>();
  }

  /** @return whether the scene loads assets behind this facade */
  inline bool available() const { return m_store != nullptr; }

  /**
   * The scriptable object of a type (or derived from it) with a name: a
   * binary search of all<T>().
   * @tparam T a scriptable object type
   * @param name the asset's file name, without the extension
   * @return it; null if there's none of that name
   */
  template <typename T>
  const T* find(std::string_view name) const
  {
    return detail::scriptableObjects().find<T>(name);
  }

  /**
   * The asset loading of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade, absent for a registry with no scene
   */
  static Assets in(Registry* registry);

  /**
   * A model, if it's loaded; otherwise starts loading it (in the background
   * when the scene loads that way): ask again later.
   * @param id the model's asset id
   * @param model set to the model once it's Loaded
   * @return whether it's loaded, loading or failed (failed with no store)
   */
  AssetStore::LoadState requestModel(const AssetId& id,
                                     const ModelData** model) const;

private:
  inline explicit Assets(AssetStore* store) : m_store(store) {}

  // The store; null (and warned about once) for a registry with no scene.
  AssetStore* backend() const;

  AssetStore* m_store = nullptr;
};

} // namespace facility

inline facility::Assets System::assets() const
{
  return facility::Assets::in(registry);
}

inline facility::Assets Service::assets() const
{
  return facility::Assets::in(m_registry);
}

inline facility::Assets GameObject::assets() const
{
  return m_scene ? m_scene->assets() : facility::Assets::in(nullptr);
}

inline facility::Assets Scene::assets()
{
  return facility::Assets::in(&m_registry);
}

} // namespace sfs
