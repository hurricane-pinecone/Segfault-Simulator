#include "systems/CorpseSystem.h"

#include <engine/core/components/ragdollComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/physics3D.h>
#include "components/Dead.h"
#include "data/Throw.h"

#include <glm/glm/geometric.hpp>

#include <algorithm>

namespace rotgut
{

namespace
{
// Slower than this, m/s, a bone is still.
constexpr float STILL = 0.15f;
// How long it falls at least, how long it must lie still, and the longest it
// may fall, seconds.
constexpr float SHORTEST = 1.0f;
constexpr float LIE_STILL = 0.5f;
constexpr float LONGEST = 8.0f;
} // namespace

void CorpseSystem::create() { registerComponent<Settling>(); }

void CorpseSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  m_done.clear();

  for (auto [entity, settling] : getEntities<Settling>())
  {
    settling.time += dt;
    const sfs::Entity ragdoll = ragdollOf(entity);

    if (!ragdoll.isValid())
    {
      m_done.push_back(entity);
      continue;
    }

    float fastest = 0.0f;

    for (const sfs::Entity bone :
         sfs::hierarchy::descendants<sfs::With<sfs::RigidBody3DComponent>>(
             entity))
      fastest = std::max(fastest, glm::length(physics().velocity(bone)));

    settling.still = fastest < STILL ? settling.still + dt : 0.0f;

    if (settling.time < SHORTEST ||
        (settling.still < LIE_STILL && settling.time < LONGEST))
      continue;

    auto& limp = *ragdoll.getComponent<sfs::RagdollComponent>();
    limp.keepPose = true;
    limp.simulating = false;
    stillRagdoll(entity);
    m_done.push_back(entity);
  }

  for (const sfs::Entity& entity : m_done)
    entity.removeComponent<Settling>();
}

} // namespace rotgut
