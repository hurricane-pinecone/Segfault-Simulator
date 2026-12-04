// Uses of the ECS that its API forbids: each case must fail to compile with
// its static_assert's message, or the error naming what's wrong (CMake builds
// one target per case and checks the output). Case 0 holds the allowed uses
// and must compile.

#include "engine/core/ecs/ecs.h"
#include "engine/core/events/events.h"
#include "engine/core/events/responder.h"

#ifndef SFS_COMPILE_FAIL_CASE
  #define SFS_COMPILE_FAIL_CASE 0
#endif

namespace
{

struct Health
{
  int value = 0;
};

struct Hidden
{
};

struct [[sfs::scene_data]] Score
{
  int points = 0;
};

struct [[sfs::relationship(one_to_one)]] MountedOn
{
};

struct [[sfs::event_news]] HitEvent
{
  int value = 0;
};

struct [[sfs::event_entity_news]] DiedEvent
{
  int value = 0;
};

struct [[sfs::event_response]] FoundResponse
{
  int value = 0;
};

struct [[sfs::event_request(FoundResponse)]] SearchRequest
{
  int value = 0;
};

[[maybe_unused]] void entityUses(sfs::Registry& registry)
{
  const sfs::Entity entity = registry.createEntity();
#if SFS_COMPILE_FAIL_CASE == 0
  // A handle's constness is the handle's: a const one adds, reads and removes.
  entity.addComponent<Health>(Health{3}).addTag<Hidden>();
  // sfs-ignore-next-line(has-then-get, mutable-read)
  if (entity.hasComponent<Health>() && entity.getComponent<Health>())
    entity.removeComponent<Hidden>();
#elif SFS_COMPILE_FAIL_CASE == 10
  // An entity doesn't lead to its registry.
  (void)entity.registryOf();
#elif SFS_COMPILE_FAIL_CASE == 11
  // Nor can it be pointed at another.
  sfs::Entity copy = entity;
  copy.setRegistry(&registry);
#endif
}

class Watcher : public sfs::Service
{
protected:
  void create() override
  {
#if SFS_COMPILE_FAIL_CASE == 0
    send(HitEvent{1});
    m_hits = consumer<HitEvent>().onEvent(
        [this](const HitEvent& hit)
        {
          const sfs::Entity made = createEntity();
          made.addComponent<Health>(Health{hit.value});
          broadcast<HitEvent>();

          if (Score* own = sceneData<Score>())
            own->points += hit.value;
        });
    m_deaths = consumer<DiedEvent>()
                   .onLatest(
                       [this](const sfs::Entity& entity, const DiedEvent&)
                       {
                         if (!entity)
                           return;

                         entity.addComponent<Health>().addTag<Hidden>();

                         // sfs-ignore-next-line(has-then-get)
                         if (entity.hasComponent<Health>() &&
                             // sfs-ignore-next-line(mutable-read)
                             entity.getComponent<Health>())
                           entity.removeComponent<Hidden>();

                         send(entity, DiedEvent{1});
                         cancel<DiedEvent>(entity);
                         destroyEntity(entity);
                       })
                   .onEvents([](sfs::EventRange<DiedEvent>){});
    m_latest = consumer<DiedEvent>().onLatestEvents(
        [](sfs::LatestEventRange<DiedEvent>){});
    m_searches = consumer<SearchRequest>().onEvent(
        [this](const sfs::Entity& entity,
               const SearchRequest&,
               const sfs::Responder<SearchRequest>& responder)
        {
          if (entity.isValid())
            responder.respond(FoundResponse{1});
          else
            m_searches.respond(entity, FoundResponse{2});
        });
    m_asks = requester<SearchRequest>().onResponse(
        [](const sfs::Entity&, const FoundResponse&){});
#elif SFS_COMPILE_FAIL_CASE == 1
    query<Health>();
#elif SFS_COMPILE_FAIL_CASE == 2
    getEntities();
#elif SFS_COMPILE_FAIL_CASE == 3
    registerComponent<Health>();
#elif SFS_COMPILE_FAIL_CASE == 4
    observe<Health>([](const sfs::Entity&){});
#elif SFS_COMPILE_FAIL_CASE == 5
    registry->query<Health>();
#elif SFS_COMPILE_FAIL_CASE == 6
    m_hits = consumer<HitEvent>();
#elif SFS_COMPILE_FAIL_CASE == 13
    // A component isn't scene data.
    (void)sceneData<Health>();
#endif
    // A service reads what it reaches and changes what it's handed.
    m_mounted = consumer<DiedEvent>().onEvent(
        [](const sfs::Entity& rider, const DiedEvent&)
        {
          const sfs::EntityView mount = rider.relation<MountedOn>();
#if SFS_COMPILE_FAIL_CASE == 0
          if (mount.getComponent<const Health>() &&
              mount.hasComponent<Hidden>())
            rider.removeRelation<MountedOn>();

          // Either end, read as views.
          for (const sfs::EntityView& other : mount.relations<MountedOn>())
            (void)other.hasRelation<MountedOn>();

          if (rider.relation<MountedOn>() == mount.source<MountedOn>())
            rider.addRelation<MountedOn>(mount);
#elif SFS_COMPILE_FAIL_CASE == 26
          // What it reaches is read-only: no component can be added to it.
          mount.addComponent<Health>();
#elif SFS_COMPILE_FAIL_CASE == 27
          mount.getComponent<Health>()->value = 1;
#elif SFS_COMPILE_FAIL_CASE == 28
          // And nothing converts a view back to a handle.
          const sfs::Entity handle = mount;
          handle.addComponent<Health>();
#elif SFS_COMPILE_FAIL_CASE == 29
          for (const sfs::EntityView& other : mount.relations<MountedOn>())
            other.getComponent<Health>()->value = 1;
#elif SFS_COMPILE_FAIL_CASE == 30
          // Either end it reaches is read-only too.
          for (const sfs::EntityView& other : mount.relations<MountedOn>())
            other.addComponent<Health>();
#endif
        });
  }

#if SFS_COMPILE_FAIL_CASE == 7
  void update(double) override {}
#endif

private:
  sfs::EventConsumer<HitEvent> m_hits;
  sfs::EventConsumer<DiedEvent> m_deaths;
  sfs::EventConsumer<DiedEvent> m_latest;
  sfs::EventConsumer<SearchRequest> m_searches;
  sfs::EventRequester<SearchRequest> m_asks;
  sfs::EventConsumer<DiedEvent> m_mounted;
};

// A service with no create(): it would make no handles and never run.
class [[maybe_unused]] NoCreate : public sfs::Service
{
};

class SomeSystem : public sfs::System
{
};

[[maybe_unused]] void hosting(sfs::Registry& registry)
{
  registry.addService<Watcher>();
#if SFS_COMPILE_FAIL_CASE == 0
  registry.addSceneData<Score>(Score{1});
  if (const Score* score = registry.sceneData<const Score>())
    registry.sceneData<Score>()->points = score->points + 1;
  registry.removeSceneData<Score>();
  // A With group, const members and all, beside the other terms.
  (void)registry.query<sfs::With<const Health>, sfs::Excluding<Hidden>>();
  // A relationship's either-end term, plain and in each group.
  (void)registry.query<MountedOn,
                       sfs::Any<Health, MountedOn>,
                       sfs::With<const MountedOn>>();
  (void)registry.query<Health, sfs::Excluding<MountedOn>>();
#elif SFS_COMPILE_FAIL_CASE == 19
  // A With group needs a component, and takes components alone.
  (void)registry.query<sfs::With<>>();
#elif SFS_COMPILE_FAIL_CASE == 20
  (void)registry.query<sfs::With<sfs::Excluding<Hidden>>>();
#elif SFS_COMPILE_FAIL_CASE == 21
  (void)registry.query<const sfs::With<Health>>();
#elif SFS_COMPILE_FAIL_CASE == 12
  (void)registry.sceneData<const Health>();
#elif SFS_COMPILE_FAIL_CASE == 14
  registry.addSceneData<Health>();
#elif SFS_COMPILE_FAIL_CASE == 15
  // Scene data isn't a component: not on an entity, nor in a query.
  registry.createEntity().addComponent<Score>();
#elif SFS_COMPILE_FAIL_CASE == 16
  (void)registry.query<Score>();
#elif SFS_COMPILE_FAIL_CASE == 17
  (void)registry.createEntity().getComponent<Score>();
#elif SFS_COMPILE_FAIL_CASE == 18
  // A reader takes it const, and can't write through it.
  registry.sceneData<const Score>()->points = 1;
#elif SFS_COMPILE_FAIL_CASE == 22
  // A relationship needs its target: it's added and removed as one.
  registry.createEntity().addComponent<MountedOn>();
#elif SFS_COMPILE_FAIL_CASE == 23
  registry.createEntity().removeComponent<MountedOn>();
#elif SFS_COMPILE_FAIL_CASE == 24
  // Only a type marked [[sfs::relationship]] relates.
  const sfs::Entity rider = registry.createEntity();
  rider.addRelation<Health>(registry.createEntity());
#elif SFS_COMPILE_FAIL_CASE == 25
  // The engine keeps the tags of a relationship's ends.
  registry.createEntity().addTag<sfs::detail::Targeted<MountedOn>>();
#elif SFS_COMPILE_FAIL_CASE == 31
  registry.createEntity().addTag<sfs::detail::InRelation<MountedOn>>();
#elif SFS_COMPILE_FAIL_CASE == 32
  // A relationship is asked for at either end, never as a component.
  (void)registry.createEntity().hasComponent<MountedOn>();
#elif SFS_COMPILE_FAIL_CASE == 8
  registry.addService<NoCreate>();
#elif SFS_COMPILE_FAIL_CASE == 9
  registry.addService<SomeSystem>();
#endif
}

} // namespace
