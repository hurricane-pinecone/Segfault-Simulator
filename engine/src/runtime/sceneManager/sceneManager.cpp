#include "engine/runtime/sceneManager/sceneManager.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/sceneManager/scene.h"

#include <string>

namespace sfs
{

Scene* SceneManager::current() { return m_currentScene; }

void SceneManager::destroyAll()
{
  if (m_currentScene)
    m_currentScene->onExit();

  m_currentScene = nullptr;

  // Their objects' onDestroy, while each scene is whole.
  for (auto& [id, scene] : m_scenes)
    scene->destroyObjects();

  m_scenes.clear();
  m_nameToId.clear();
}

void SceneManager::destroyScene(SceneId id)
{
  const auto it = m_scenes.find(id);

  if (it == m_scenes.end())
  {
    LOG_WARN("There's no scene " + std::to_string(id) + " to destroy");
    return;
  }

  if (it->second.get() == m_currentScene)
  {
    LOG_WARN("Scene '" + it->second->name() +
             "' is the current one: switch to another (load()) before "
             "destroying it");
    return;
  }

  // Its name finds it only if it was the first with that name.
  const auto named = m_nameToId.find(it->second->name());

  if (named != m_nameToId.end() && named->second == id)
    m_nameToId.erase(named);

  // Its objects' onDestroy, while the scene is whole.
  it->second->destroyObjects();
  m_scenes.erase(it);
}

void SceneManager::destroyScene(const std::string& name)
{
  const auto it = m_nameToId.find(name);

  if (it == m_nameToId.end())
  {
    LOG_WARN("There's no scene named '" + name + "' to destroy");
    return;
  }

  destroyScene(it->second);
}

void SceneManager::load(SceneId id)
{
  const auto it = m_scenes.find(id);

  if (it == m_scenes.end())
  {
    LOG_WARN("There's no scene " + std::to_string(id) + " to load");
    return;
  }

  if (m_currentScene)
    m_currentScene->onExit();

  m_currentScene = it->second.get();
  m_currentScene->onEnter();
}

void SceneManager::load(const std::string& name)
{
  const auto it = m_nameToId.find(name);

  if (it == m_nameToId.end())
  {
    LOG_WARN("There's no scene named '" + name + "' to load");
    return;
  }

  load(it->second);
}

void SceneManager::setSceneBackends(SceneBackends* backends)
{
  m_backends = backends;
}

} // namespace sfs
