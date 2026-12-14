#pragma once

#include <engine/core/ecs/system.h>
#include <engine/core/events/eventConsumer.h>
#include <engine/runtime/systems/contactEvents3D.h>

namespace rotgut
{

/**
 * What flying wreckage does: a Debris part torn off and flying that hits a
 * zombie hard enough hurts it (ZombieShotEvent) as hard as it hit, from its
 * contacts' speeds, and catches survivors the same, less hard
 * (SurvivorBlastedEvent).
 *
 * Its own data: its contact news consumer. Per step: a pass over the parts'
 * cooldowns and one over the contacts flying parts sent
 * (RigidBody3DComponent::sendsContacts, set as they're flung).
 */
class DebrisSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  sfs::EventConsumer<sfs::ContactBegunEvent> m_contacts;
};

} // namespace rotgut
