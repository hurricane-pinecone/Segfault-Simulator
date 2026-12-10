#pragma once

#include "engine/core/logger/logger.h"
#include "engine/runtime/sceneManager/scene.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

namespace sfs
{

class Game;

/**
 * A game's scenes: the one current scene the loop runs, and any others kept
 * ready to switch to (load()), by id or by name (a named scene's). Game owns
 * one (Game::sceneManager()).
 */
class SceneManager
{
public:
  SceneManager() = default;
  ~SceneManager() = default;

  /**
   * Makes a scene and runs its onInit(); the first scene made becomes the
   * current one (its onEnter() after its onInit()), others wait for load().
   * Needs the scene backends (setSceneBackends()).
   * @param args what the scene's constructor takes after its id and backends
   * @return the scene; null (logged) before the backends are set
   */
  template <typename TScene = Scene, typename... TArgs>
  TScene* createScene(TArgs&&... args);

  /** @return the current scene; null when there's none */
  Scene* current();

  /**
   * Destroys every scene, the current one included. Game calls this before
   * the render backend shuts down, so scene-owned GPU resources are released
   * while their device still exists.
   */
  void destroyAll();

  /**
   * Destroys a scene that isn't the current one (switch first: load()).
   * @param id the scene's id; an unknown one, or the current scene's, is
   *        logged and left
   */
  void destroyScene(SceneId id);

  /**
   * Destroys a scene by name (see destroyScene(SceneId)).
   * @param name the scene's name
   */
  void destroyScene(const std::string& name);

  /**
   * Makes a scene the current one: the old one's onExit(), then its
   * onEnter().
   * @param id the scene's id; an unknown one is logged and changes nothing
   */
  void load(SceneId id);

  /**
   * Makes a scene the current one by name (see load(SceneId)).
   * @param name the scene's name
   */
  void load(const std::string& name);

  /** Whether there's a current scene. */
  inline explicit operator bool() const { return m_currentScene != nullptr; }

  /**
   * The game the scenes run in, handed to each scene made from now on
   * (Scene::tryGame()).
   * @param game the game; null for none
   */
  inline void setGame(Game* game) { m_game = game; }

  /**
   * The renderer, asset store and workers scenes are constructed against,
   * supplied by the active render backend. Must be set (Game::setup() does
   * this) before any scene is made.
   * @param backends the backends; they outlive the scenes
   */
  void setSceneBackends(SceneBackends* backends);

private:
  SceneBackends* m_backends = nullptr;
  Scene* m_currentScene = nullptr;
  Game* m_game = nullptr;
  std::unordered_map<std::string, SceneId> m_nameToId;
  SceneId m_nextSceneId = 0;
  std::unordered_map<SceneId, std::unique_ptr<Scene>> m_scenes;
};

template <typename TScene, typename... TArgs>
TScene* SceneManager::createScene(TArgs&&... args)
{
  // The backends are constructor-injected as references, so a missing bundle
  // can't be deferred to a null check later.
  if (!m_backends)
  {
    LOG_ERROR("createScene called before the scene backends were set");
    return nullptr;
  }

  const SceneId id = m_nextSceneId++;
  auto scene =
      std::make_unique<TScene>(id, *m_backends, std::forward<TArgs>(args)...);
  TScene* made = scene.get();
  static_cast<Scene*>(made)->m_game = m_game;
  const bool first = m_scenes.empty();

  // An unnamed scene is found by its id only.
  if (!made->name().empty() && !m_nameToId.try_emplace(made->name(), id).second)
    LOG_WARN("A scene named '" + made->name() +
             "' already exists; that name still finds the first one");

  m_scenes.emplace(id, std::move(scene));
  static_cast<Scene*>(made)->onInit();

  if (first)
    load(id);

  return made;
}

} // namespace sfs
