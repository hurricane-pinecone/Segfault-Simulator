#include "engine/runtime/facilities/prefabs.h"

#include "absentBackend.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/systems/prefabSystem.h"

#include <atomic>
#include <string>
#include <string_view>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
} // namespace

void Prefabs::despawn(const Entity& root) const
{
  if (PrefabSystem* prefabs = backend())
    prefabs->despawn(root);
}

Prefabs Prefabs::in(Registry* registry)
{
  return Prefabs(registry ? registry->tryGetSystem<PrefabSystem>() : nullptr);
}

Entity Prefabs::spawn(std::string_view prefab,
                      const TransformComponent& transform,
                      const Entity& parent) const
{
  PrefabSystem* prefabs = backend();
  return prefabs ? prefabs->spawn(prefab, transform, parent) : Entity{};
}

Entity Prefabs::spawn(const PrefabRef& prefab,
                      const TransformComponent& transform,
                      const Entity& parent) const
{
  if (prefab.empty())
  {
    LOG_ERROR("Prefabs: no prefab is set; nothing spawned");
    return {};
  }

  return spawn(prefab.asset().reference(), transform, parent);
}

PrefabSystem* Prefabs::backend() const
{
  if (!m_prefabs)
    warnAbsent(s_warned, "prefabs", "PrefabSystem");

  return m_prefabs;
}

} // namespace sfs::facility
