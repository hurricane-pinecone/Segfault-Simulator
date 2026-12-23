#include "engine/runtime/scripting/scriptRegistry.h"

#include "engine/core/components/scriptComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/runtime/animation/animationSystem.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scripting/sceneScripts.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "engine/runtime/systems/cameraSystem.h"
#include "engine/runtime/systems/lifespanSystem.h"
#include "engine/runtime/systems/navigationSystem.h"
#include "engine/runtime/systems/physicsSystem2D.h"
#include "engine/runtime/systems/physicsSystem3D.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

void ScriptRegistry::add(ScriptType type)
{
  const auto existing =
      std::find_if(m_types.begin(),
                   m_types.end(),
                   [&](const ScriptType& t) { return t.key == type.key; });

  if (existing != m_types.end())
    *existing = std::move(type);
  else
    m_types.push_back(std::move(type));
}

const ScriptType* ScriptRegistry::find(std::string_view key) const
{
  const auto it =
      std::find_if(m_types.begin(),
                   m_types.end(),
                   [&](const ScriptType& type) { return type.key == key; });
  return it != m_types.end() ? &*it : nullptr;
}

void ScriptRegistry::removeModule(std::string_view module)
{
  std::erase_if(
      m_types, [&](const ScriptType& type) { return type.module == module; });
}

namespace
{
// The runtime's reflected types join the engine's as soon as it's loaded.
[[maybe_unused]] const bool g_runtimeTypes = []
{
  reflect::registerEngineRuntimeTypes(reflect::types());
  return true;
}();

// The engine's own optional systems, offered beside a game's: a scene that
// wants one lists it by name, like a game system.
void registerEngineSystems(ScriptRegistry& registry)
{
  registry.add(ScriptType{.key = reflect::keyOf<CameraSystem>(),
                          .module = "engine",
                          .kind = ScriptType::Kind::System,
                          .addSystem = [](Scene& scene) -> System&
                          { return scene.addSystem<CameraSystem>(); }});
  registry.add(ScriptType{.key = reflect::keyOf<PhysicsSystem2D>(),
                          .module = "engine",
                          .kind = ScriptType::Kind::System,
                          .addSystem = [](Scene& scene) -> System& {
                            return scene.addSystem<PhysicsSystem2D>(&scene);
                          }});
#ifdef SFS_HAS_PHYSICS
  registry.add(ScriptType{.key = reflect::keyOf<PhysicsSystem3D>(),
                          .module = "engine",
                          .kind = ScriptType::Kind::System,
                          .addSystem = [](Scene& scene) -> System& {
                            return scene.addSystem<PhysicsSystem3D>(&scene);
                          }});
  registry.add(ScriptType{.key = reflect::keyOf<NavigationSystem>(),
                          .module = "engine",
                          .kind = ScriptType::Kind::System,
                          .addSystem = [](Scene& scene) -> System&
                          { return scene.addSystem<NavigationSystem>(); }});
#endif
}
} // namespace

ScriptRegistry& scripts()
{
  static ScriptRegistry registry = []
  {
    ScriptRegistry engine;
    registerEngineSystems(engine);
    return engine;
  }();
  return registry;
}

void startScripts(Scene& scene,
                  const SceneScripts& scripts,
                  MeshLibrary* meshes)
{
  // Playing now: animators move their joints, their time running.
  if (AnimationSystem* animation = scene.tryGetSystem<AnimationSystem>())
    animation->setLive(true);

  // What's given a lifespan goes when it runs out, in play only: an edited
  // scene's entities stay.
  if (!scene.tryGetSystem<LifespanSystem>())
    scene.addSystem<LifespanSystem>(scene);

  for (const std::string& name : scripts.systems)
  {
    const ScriptType* type = sfs::scripts().find(name);

    if (type && type->kind == ScriptType::Kind::System)
      type->addSystem(scene);
    else
      LOG_ERROR("Play: no game system named '" + name + "'");
  }

  for (const std::string& name : scripts.services)
  {
    const ScriptType* type = sfs::scripts().find(name);

    if (type && type->kind == ScriptType::Kind::Service)
      type->addService(scene);
    else
      LOG_ERROR("Play: no game service named '" + name + "'");
  }

  startObjects(scene, scene.entities(), meshes);
}

void startObjects(Scene& scene,
                  const std::vector<Entity>& entities,
                  MeshLibrary* meshes)
{
  const SceneSerializer serializer(reflect::types(), meshes);

  // Entities first, then attach: onCreate may create more entities.
  std::vector<Entity> scripted;

  for (const Entity& entity : entities)
    if (const ScriptComponent* script =
            entity.getComponent<const ScriptComponent>();
        script && !script->script.empty())
      scripted.push_back(entity);

  for (const Entity& entity : scripted)
  {
    // An earlier onCreate may have destroyed it.
    const ScriptComponent* component =
        entity.getComponent<const ScriptComponent>();

    if (!component)
      continue;

    const ScriptType* type = scripts().find(component->script);

    if (!type || type->kind != ScriptType::Kind::GameObject ||
        !type->createObject)
    {
      LOG_ERROR("Play: no game object script named '" + component->script +
                "'");
      continue;
    }

    std::unique_ptr<GameObject> object = type->createObject();

    // This entity's field values, from the editor, before onCreate sees them.
    if (const reflect::TypeInfo* info =
            reflect::types().find(component->script))
      serializer.loadObject(*info, object.get(), component->fields);

    scene.adoptObject(std::move(object), entity);
  }
}

} // namespace sfs
