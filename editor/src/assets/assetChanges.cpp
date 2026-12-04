#include "assets/assetChanges.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"

#include <algorithm>
#include <utility>
#include <vector>

void AssetChanges::add(const std::vector<sfs::AssetId>& modified)
{
  for (const sfs::AssetId& id : modified)
    if (std::find(m_held.begin(), m_held.end(), id) == m_held.end())
      m_held.push_back(id);
}

void AssetChanges::takeIn(const sfs::AssetDatabase& catalogue,
                          bool playing,
                          bool awaitingModule,
                          const AssetChangeHandlers& handlers)
{
  if (playing || m_held.empty())
    return;

  std::vector<sfs::AssetId> models;
  std::vector<sfs::AssetId> waiting;

  for (const sfs::AssetId& id : std::exchange(m_held, {}))
  {
    const sfs::AssetRecord* record = catalogue.find(id);

    if (!record)
      continue;

    switch (record->kind)
    {
    case sfs::AssetKind::Model:
      (awaitingModule ? waiting : models).push_back(id);
      break;
    case sfs::AssetKind::ScriptableObject:
      if (handlers.scriptableObject)
        handlers.scriptableObject(id);

      break;
    case sfs::AssetKind::Prefab:
      if (handlers.prefab)
        handlers.prefab(id);

      break;
    default:
      break;
    }
  }

  if (!models.empty() && handlers.models)
    handlers.models(models);

  m_held = std::move(waiting);
}
