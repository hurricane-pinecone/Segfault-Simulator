#include "scene/editorScene.h"

#include "engine/core/components/cameraComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/pointLightComponent.h"
#include "engine/core/components/spriteComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/sceneData/ambientLighting.h"
#include "engine/core/sceneData/directionalLighting.h"
#include "engine/core/sceneData/wind.h"
#include "engine/runtime/animation/animationSystem.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/space2D.h"
#include "engine/runtime/rendering/standardScene.h"
#include "engine/runtime/sceneManager/scene.h"
#include "scene/gridModule.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

void EditorScene::onInit()
{
  sfs::StandardScene::onInit();

  // With no renderer nothing was set up to show or edit.
  if (!tryRenderSystem())
    return;

  // Edited, not played: animators show their pose without moving their
  // joints (Play's startScripts() turns them live).
  getSystem<sfs::AnimationSystem>().setLive(false);

  sfs::Camera& camera = tryRenderSystem()->camera();
  camera.yaw = 0.9f;
  camera.pitch = 0.55f;
  camera.distance = 14.0f;

  resetToDefault();
}

sfs::Entity EditorScene::atSaveOrder(std::size_t index)
{
  const std::vector<sfs::HierarchyLinks::Placed>& order = preorder();
  return index < order.size() ? getEntity(order[index].id) : sfs::Entity();
}

void EditorScene::clear(bool keepSceneData)
{
  for (const sfs::Entity& entity : entities())
    destroyEntity(entity);

  flushEntities();

  if (!keepSceneData)
    clearSceneData();
}

sfs::Entity EditorScene::createCamera(const std::string& name,
                                      const sfs::Camera& view,
                                      const sfs::Space2D* space)
{
  sfs::Entity entity = createEmpty(name);

  if (space)
  {
    entity.getComponent<sfs::TransformComponent>()->setPosition2D(
        space->unplace(glm::vec2(view.target), 0.0f));
    sfs::CameraComponent camera;
    camera.orthographic = true;
    camera.orthoHeight = view.orthoHeight;
    camera.farPlane = 100000.0f;
    entity.addComponent<sfs::CameraComponent>(camera);
    return entity;
  }

  *entity.getComponent<sfs::TransformComponent>() =
      sfs::TransformComponent(view.position(), view.orientation());
  sfs::CameraComponent camera;
  camera.focusDistance = view.distance;
  entity.addComponent<sfs::CameraComponent>(camera);
  return entity;
}

sfs::Entity EditorScene::createEmpty(const std::string& name)
{
  sfs::Entity entity = createEntity();
  entity.addComponent<sfs::NameComponent>(name);
  entity.addComponent<sfs::TransformComponent>();
  return entity;
}

sfs::Entity EditorScene::createPointLight(const std::string& name)
{
  sfs::Entity entity = createEmpty(name);
  entity.addComponent<sfs::PointLightComponent>();
  return entity;
}

sfs::Entity EditorScene::createPrimitive(Primitive primitive,
                                         const std::string& name)
{
  sfs::Entity entity = createEmpty(name);
  entity.addComponent<sfs::MeshRendererComponent>(
      sfs::MeshRendererComponent{builtinMesh(primitive)});
  return entity;
}

sfs::Entity EditorScene::createSprite(const std::string& name)
{
  sfs::Entity entity = createEmpty(name);
  entity.addComponent<sfs::SpriteComponent>();
  return entity;
}

void EditorScene::destroyBranch(const sfs::Entity& entity)
{
  sfs::Scene::destroyBranch(entity);
  flushEntities();
}

void EditorScene::resetToDefault(Style style)
{
  clear();
  sceneScripts() = {};
  // Lit by a sun and the light all round, and in 3D swaying in a breeze, as a
  // new scene always was.
  addSceneData<sfs::DirectionalLighting>();
  addSceneData<sfs::AmbientLighting>();

  if (style == Style::ThreeD)
    addSceneData<sfs::Wind>();

  sfs::RenderSystem* render = tryRenderSystem();

  // With no renderer it has no space to set up and nothing to show.
  if (!render)
    return;

  if (style != Style::ThreeD)
  {
    // A 2D game: its plane, a camera over it, and a sprite to give an image.
    sfs::Space2D space;

    if (style == Style::Isometric)
      space.projection = sfs::Space2D::Projection::Isometric;

    render->setSpace2D(space);
    sfs::Camera view;
    view.orthoHeight = 360.0f;
    createCamera("Camera", view, &space);
    createSprite("Sprite");
    flushEntities();
    return;
  }

  render->clearSpace2D();

  sfs::Entity ground = createPrimitive(Primitive::Plane, "Ground");
  auto* groundRenderer = ground.getComponent<sfs::MeshRendererComponent>();
  groundRenderer->tint = {0.55f, 0.70f, 0.45f, 1.0f};
  groundRenderer->castsShadow = false;

  createPrimitive(Primitive::Cube, "Cube");

  sfs::Entity light = createPointLight("Point Light");
  light.getComponent<sfs::TransformComponent>()->position = {2.0f, -2.0f, 2.0f};
  flushEntities();
}

std::optional<std::size_t> EditorScene::saveOrderOf(const sfs::Entity& entity)
{
  if (!entity.isValid())
    return std::nullopt;

  const std::vector<sfs::HierarchyLinks::Placed>& order = preorder();
  const sfs::Entity::EntityId id = entity.getId();
  const auto it =
      std::find_if(order.begin(),
                   order.end(),
                   [id](const auto& placed) { return placed.id == id; });

  if (it == order.end())
    return std::nullopt;

  return static_cast<std::size_t>(it - order.begin());
}

void EditorScene::showOnGrid()
{
  sfs::RenderSystem* render = tryRenderSystem();

  if (!render)
    return;

  render->withModule<GridModule>(render->meshes());
  sfs::AmbientLighting* ambient = sceneData<sfs::AmbientLighting>();

  if (!ambient)
    ambient = &addSceneData<sfs::AmbientLighting>();

  ambient->skyColor = glm::vec3(0.075f, 0.08f, 0.078f);
}
