#include "engine/runtime/sceneManager/scene.h"

#include "engine/core/components/inputContextComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/stepClock.h"
#include "engine/core/ecs/system.h"
#include "engine/core/events/eventOwner.h"
#include "engine/core/events/events.h"
#include "engine/core/events/eventVerbs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/game/collision.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/input/keyboardInput.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/serialization/unresolvedComponents.h"
#include "engine/runtime/systems/collision2D.h"
#include "engine/runtime/systems/contactEvents3D.h"
#include "engine/runtime/systems/transformSystem.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

namespace sfs
{

Scene::Scene(SceneId id, const SceneBackends& backends)
    : Scene(id, backends, "scene_" + std::to_string(id))
{
}

Scene::Scene(SceneId id, const SceneBackends& backends, const std::string& name)
    : m_assetStore(backends.assetStore), m_id(id), m_jobs(backends.workers),
      m_name(name), m_renderer(backends.renderer),
      m_unresolvedSceneData(std::make_unique<UnresolvedSceneData>())
{
  m_registry.m_assetStore = &m_assetStore;
  m_registry.m_jobs = &m_jobs;
  // A scene drawn by nothing seen (a headless run), or by nothing at all (a
  // tool's), leaves its presentation systems out.
  m_registry.setPresenting(m_renderer && m_renderer->presents());

  if (backends.lockstep)
  {
    m_jobs.setLockstep(true);
    m_jobs.setLockstepTiming(*backends.lockstep);
  }

  addSystem<TransformSystem>();
}

Scene::~Scene()
{
  m_gameObjects.clear();
  // No job is left running when what it may read (the registry's systems and
  // render modules) goes.
  m_jobs.stop();
}

GameObject& Scene::adoptObject(std::unique_ptr<GameObject> object,
                               const Entity& entity)
{
  GameObject& ref = *object;
  ref.m_entity = entity;
  ref.m_scene = this;
  m_gameObjects.push_back(std::move(object));
  create(ref);
  return ref;
}

Entity Scene::createEntity() { return m_registry.createEntity(); }

void Scene::deletedWith(const std::vector<Entity>& entities,
                        std::vector<Entity>& out)
{
  m_registry.deletedWith(entities, out);
}

void Scene::destroyBranch(const Entity& entity)
{
  m_registry.destroyEntity(entity);

  for (const Entity& doomed : hierarchy::descendants(entity))
    m_registry.destroyEntity(doomed);
}

void Scene::destroyEntity(const Entity& entity)
{
  m_registry.destroyEntity(entity);
}

void Scene::destroyObject(GameObject* object)
{
  if (!object || object->m_destroyed || object->m_scene != this)
    return;

  object->m_destroyed = true;
  m_objectsDestroyed = true;
  object->destroy(*this);
  deleteDestroyedObjects();
}

void Scene::destroyObjects()
{
  for (const std::unique_ptr<GameObject>& object : m_gameObjects)
    object->m_destroyed = true;

  m_objectsDestroyed = !m_gameObjects.empty();
  deleteDestroyedObjects();
}

std::vector<Entity> Scene::findEntities(std::string_view name)
{
  std::vector<Entity> found;

  for (const HierarchyLinks::Placed& placed : hierarchy::preorder(m_registry))
    if (const Entity entity = m_registry.getEntity(placed.id);
        named(entity, name))
      found.push_back(entity);

  return found;
}

Entity Scene::findEntity(std::string_view nameOrPath)
{
  const std::size_t slash = nameOrPath.find('/');
  const std::string_view first = nameOrPath.substr(0, slash);

  if (slash == std::string_view::npos)
  {
    for (const HierarchyLinks::Placed& placed : hierarchy::preorder(m_registry))
      if (const Entity entity = m_registry.getEntity(placed.id);
          named(entity, first))
        return entity;

    return {};
  }

  // A path: its first part is matched among the roots, the rest down from it.
  Entity found;

  for (const Entity& root : hierarchy::roots(m_registry))
  {
    if (!named(root, first))
      continue;

    found = root;
    break;
  }

  std::string_view rest = nameOrPath;

  for (std::size_t next = slash;
       found.isValid() && next != std::string_view::npos;)
  {
    rest = rest.substr(next + 1);
    next = rest.find('/');
    const std::string_view part = rest.substr(0, next);
    const Entity parent = found;
    found = {};

    for (const Entity& child : hierarchy::childrenOf(parent))
    {
      if (!named(child, part))
        continue;

      found = child;
      break;
    }
  }

  return found;
}

void Scene::flushEntities()
{
  m_registry.flushEntities();
  destroyObjectsOfDeadEntities();
  deleteDestroyedObjects();
}

Entity Scene::getEntity(Entity::EntityId id)
{
  return m_registry.getEntity(id);
}

Entity Scene::getEntity(const EntityView& view)
{
  return m_registry.getEntity(view);
}

const std::vector<Entity>& Scene::holdersOf(const reflect::TypeInfo& type)
{
  static const std::vector<Entity> NONE;
  return type.component.holders ? type.component.holders(m_registry) : NONE;
}

SceneId Scene::id() const { return m_id; }

const std::string& Scene::name() const { return m_name; }

void Scene::notifyContact(const Contact3D& contact, bool begun)
{
  const auto tell =
      [&](const Entity& self, const Entity& other, const glm::vec3& against)
  {
    if (!self.isValid())
      return;

    const Collision3D collision{.other = other, .relativeVelocity = against};

    // By index: a handler may create objects (which would invalidate an
    // iterator); ones it adds aren't told about this contact.
    for (std::size_t i = 0, count = m_gameObjects.size();
         i < count && i < m_gameObjects.size();
         ++i)
    {
      GameObject& object = *m_gameObjects[i];

      if (object.m_destroyed || object.m_entity != self)
        continue;

      if (contact.trigger)
        begun ? object.onTriggerEnter(collision)
              : object.onTriggerExit(collision);
      else
        begun ? object.onCollisionEnter(collision)
              : object.onCollisionExit(collision);
    }
  };
  {
    const ObjectCalls calls(*this);
    tell(contact.a, contact.b, contact.relativeVelocity);
    tell(contact.b, contact.a, -contact.relativeVelocity);
  }
  deleteDestroyedObjects();
}

void Scene::notifyContact(const Contact2D& contact, bool begun)
{
  const auto tell =
      [&](const Entity& self, const Entity& other, glm::vec2 normal)
  {
    if (!self.isValid())
      return;

    const Collision2D collision{.normal = normal, .other = other};

    // By index, as above.
    for (std::size_t i = 0, count = m_gameObjects.size();
         i < count && i < m_gameObjects.size();
         ++i)
    {
      GameObject& object = *m_gameObjects[i];

      if (object.m_destroyed || object.m_entity != self)
        continue;

      if (contact.trigger)
        begun ? object.onTriggerEnter2D(collision)
              : object.onTriggerExit2D(collision);
      else
        begun ? object.onCollisionEnter2D(collision)
              : object.onCollisionExit2D(collision);
    }
  };
  {
    const ObjectCalls calls(*this);
    tell(contact.a, contact.b, contact.normal);
    tell(contact.b, contact.a, -contact.normal);
  }
  deleteDestroyedObjects();
}

void Scene::processInput(const Input& input)
{
  SFS_PROFILE_SCOPE("input/scene");

  // What the scene takes first (its UI's clicks) the objects don't see.
  Input seen = input;
  filterInput(seen);
  // The keys input contexts claim, read once: each object gets the keyboard
  // without the keys claimed by contexts that outrank its own.
  claimKeys();
  Input own;
  {
    const ObjectCalls calls(*this);

    for (std::size_t i = 0, count = m_gameObjects.size(); i < count; ++i)
    {
      GameObject& object = *m_gameObjects[i];

      if (object.m_destroyed)
        continue;

      const auto* context =
          object.m_entity.getComponent<const InputContextComponent>();
      const int rank = context && context->active ? context->priority : INT_MIN;
      const auto outranks = [&](const KeyClaim& claim)
      { return claim.owner != object.m_entity && claim.priority > rank; };
      const auto claims = m_keyClaims.begin();
      const auto claimsEnd =
          claims + static_cast<std::ptrdiff_t>(m_keyClaimCount);

      // Most objects aren't outranked: they get the input as it is, uncopied.
      if (std::none_of(claims, claimsEnd, outranks))
      {
        object.onProcessInput(seen);
        continue;
      }

      own = seen;

      for (auto claim = claims; claim != claimsEnd; ++claim)
        if (outranks(*claim))
          for (const Key key : claim->keys)
            own.keyboard().withhold(key);

      object.onProcessInput(own);
    }

    onProcessInput(seen);
  }
  deleteDestroyedObjects();
}

void Scene::render()
{
  m_registry.forEachSystem(
      [](System& system)
      {
        if (!system.enabled())
          return;

        const profiling::Scope timed("render/", typeid(system));
        system.render();
      });

  onRender();
}

void Scene::resetSceneData()
{
  m_registry.resetSceneData();
  *m_unresolvedSceneData = {};
}

void* Scene::sceneDataOf(const reflect::TypeInfo& type)
{
  return type.sceneData.get ? type.sceneData.get(m_registry) : nullptr;
}

UnresolvedSceneData& Scene::unresolvedSceneData()
{
  return *m_unresolvedSceneData;
}

void Scene::update(double deltaTime)
{
  {
    SFS_PROFILE_SCOPE("scene/flush");
    flushEntities();
  }

  // The last frame's lockstep jobs, before the events' frame starts: what
  // they sent is taken in with it and seen from its first step.
  {
    SFS_PROFILE_SCOPE("scene/deliver jobs");
    m_jobs.deliver();
  }

  // The events' frame starts here: what the flush sent (objects' onDestroy)
  // belongs to the frame before, what's sent from now on to this one.
  m_registry.events().update();
  {
    const ObjectCalls calls(*this);
    updateObjects(deltaTime);
  }
  deleteDestroyedObjects();
}

void Scene::claimKeys()
{
  m_keyClaimCount = 0;

  for (auto [entity, context] : m_registry.query<InputContextComponent>())
  {
    if (!context.active || context.keys.empty())
      continue;

    if (m_keyClaimCount == m_keyClaims.size())
      m_keyClaims.emplace_back();

    KeyClaim& claim = m_keyClaims[m_keyClaimCount++];
    claim.owner = entity;
    claim.priority = context.priority;
    claim.keys.clear();

    for (const std::string& name : context.keys)
    {
      if (const std::optional<Key> key = keyFromName(name))
      {
        claim.keys.push_back(*key);
        continue;
      }

      if (context.loggedUnknown)
        continue;

      context.loggedUnknown = true;
      LOG_WARN("InputContextComponent: no key is named '" + name + "'");
    }
  }
}

void Scene::create(GameObject& object)
{
  const ObjectCalls calls(*this); // not deleted under its own onCreate
  // The handles it makes and the handlers it registers in onCreate are its
  // own (an onCreate may make other objects, so the one before is put back
  // after).
  Events& events = m_registry.events();
  detail::EventOwner* const before = events.settingUpOwner();
  const std::type_info* const beforeType = events.settingUpType();
  detail::EventHost::settingUp(
      events, &detail::EventHost::owner(object), &typeid(object));
  detail::EventHost::declaring(object, true);
  object.onCreate(*this);
  detail::EventHost::declaring(object, false);
  detail::EventHost::settingUp(events, before, beforeType);
}

void Scene::deleteDestroyedObjects()
{
  // An onDestroy may destroy more: they're deleted in the next round.
  while (m_objectsDestroyed && m_objectCalls == 0)
  {
    m_objectsDestroyed = false;
    std::vector<std::unique_ptr<GameObject>> doomed;

    for (std::unique_ptr<GameObject>& object : m_gameObjects)
      if (object->m_destroyed)
        doomed.push_back(std::move(object));

    std::erase(m_gameObjects, nullptr);

    const ObjectCalls calls(*this);

    for (const std::unique_ptr<GameObject>& object : doomed)
      object->onDestroy();
  }
}

void Scene::destroyObjectsOfDeadEntities()
{
  for (const std::unique_ptr<GameObject>& object : m_gameObjects)
  {
    if (object->m_destroyed || object->m_entity == Entity{} ||
        object->m_entity.isValid())
      continue;

    object->m_destroyed = true;
    m_objectsDestroyed = true;
  }
}

bool Scene::named(const Entity& entity, std::string_view name)
{
  const NameComponent* component = entity.getComponent<const NameComponent>();
  return component && component->name == name;
}

void Scene::updateObjects(double deltaTime)
{
  // The frame's game time, in as many steps as the Stepped systems need
  // (the others run once, on the last). A game with a fixed frame time sets
  // the frame's length rather than measuring it.
  const bool fixed = m_game && m_game->fixedFrameTime() > 0.0;
  const StepClock::Steps steps =
      m_registry.m_clock.beginFrame(deltaTime, fixed);
  {
    SFS_PROFILE_SCOPE("scene/steps");

    for (int i = 0; i < steps.count; ++i)
    {
      const bool last = i + 1 == steps.count;

      // Responses workers sent during the last step are read at this one, as
      // a plan that finishes mid-frame would be by polling; in lockstep only
      // at a frame's start, whenever they finished.
      if (i > 0 && !m_jobs.lockstep())
        m_registry.events().takeIn();

      m_registry.m_clock.beginStep(steps.step);
      // Services first, so what they change reaches the systems this step.
      m_registry.runServices();
      m_registry.forEachSystem(
          [&](System& system)
          {
            if (!system.enabled())
              return;

            const System::TimeStep kind = system.timeStep();

            if (kind != System::TimeStep::Stepped && !last)
              return;

            const double frameTime =
                kind == System::TimeStep::Frame ? steps.gameTime : deltaTime;
            const profiling::Scope timed("update/", typeid(system));
            m_registry.updateSystem(
                system,
                kind == System::TimeStep::Stepped ? steps.step : frameTime);
          });
    }
  }

  // By index, and only those there now: an object may create others (which
  // grows the list), and the ones it makes start next frame.
  for (std::size_t i = 0, count = m_gameObjects.size(); i < count; ++i)
  {
    GameObject& object = *m_gameObjects[i];

    if (object.m_destroyed)
      continue;

    const profiling::Scope timed("update/", typeid(object));
    // Its event handlers run first, with the span its onUpdate reads.
    detail::EventOwner& owner = detail::EventHost::owner(object);
    owner.begin();
    owner.dispatch();

    // A handler may have destroyed it.
    if (!object.m_destroyed)
      object.onUpdate(deltaTime);

    owner.end();
  }

  {
    SFS_PROFILE_SCOPE("update/scene");
    onUpdate(deltaTime);
  }

  SFS_PROFILE_SCOPE("scene/late update");
  m_registry.forEachSystem(
      [&](System& system)
      {
        if (!system.enabled())
          return;

        const profiling::Scope timed("lateUpdate/", typeid(system));
        m_registry.lateUpdateSystem(system,
                                    system.timeStep() == System::TimeStep::Real
                                        ? deltaTime
                                        : steps.gameTime);
      });
}

} // namespace sfs
