#pragma once

#include "engine/core/rendering/mesh.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scripting/sceneScripts.h"
#include "engine/runtime/serialization/sceneOverride.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <cstdint>
#include <filesystem>
#include <span>

namespace sfs
{

class RenderSystem;

/**
 * The standard scene that scene files describe, in any style (flat, isometric
 * or 3D: the file's render settings say which): a RenderSystem drawing
 * meshes, sprites, particles, decals, grass, puddles, ground deformation
 * (tracks) and UI; the built-in primitive
 * meshes (saved by name as "builtin:cube" etc.) plus those the loaded game
 * module's MeshSources build; and the game systems the scene runs when it
 * plays.
 *
 * Meshes come from the built-ins, MeshSource scripts and model assets (loaded
 * on first use through the scene's AssetStore, once it has the project's
 * AssetDatabase).
 *
 * The editor edits one of these and an exported game plays one, so a scene
 * looks and behaves the same in both. play() loads a scene file and starts
 * it; to start content that's already loaded (the editor's Play), call
 * startScripts(). Its PrefabSystem makes prefab copies while it runs.
 */
class StandardScene : public Scene
{
public:
  /** The primitive meshes every standard scene has, saved by name. */
  enum class BuiltinMesh
  {
    Cube,
    Sphere,
    Plane,
    Cylinder,
  };

  using Scene::Scene;

  /**
   * A built-in primitive mesh, registered as the scene initialises.
   * @param mesh which
   * @return its handle; invalid in a scene with no renderer
   */
  MeshHandle builtinMesh(BuiltinMesh mesh) const;

  /**
   * Replace the scene's contents with a scene file and start its scripts,
   * game systems and services: what playing a scene file means, in a game or
   * the editor.
   *
   * @param file the scene file
   * @param overrides values set once the file has loaded, before its scripts
   *        start (a test run's `--set`; see SceneOverride)
   * @return false (logged) if the file can't be loaded, an override can't be
   *         set, or the scene has no renderer
   */
  bool play(const std::filesystem::path& file,
            std::span<const SceneOverride> overrides = {});

  /**
   * The game systems and services (System and Service scripts, by name) this
   * scene runs when it plays. Saved with the scene.
   * @return them, to read or change
   */
  inline SceneScripts& sceneScripts() { return m_scripts; }

  /**
   * A serializer for this scene: meshes by the scene's library, prefabs
   * ("asset:<id>") from its asset store.
   * @return the serializer
   */
  SceneSerializer serializer();

  /**
   * The scene's render system, for its host (the editor, the game loop):
   * game code uses the facilities (graphics(), meshes(), cameras(), ...).
   * @return it; null in a scene made with no renderer
   */
  inline RenderSystem* tryRenderSystem() const { return m_render; }

protected:
  /** Its UI (UiModule) takes clicks on it first, then cursor picking. */
  void filterInput(Input& input) override;

  /**
   * Sets up rendering and the built-in meshes; overrides must call it first.
   * With no renderer it logs an error and sets up nothing.
   */
  void onInit() override;

  /** Swaps in models loaded in the background; overrides must call it. */
  void onUpdate(double deltaTime) override;

private:
  // Model, material and texture assets (asset:<id> names) for the scene's mesh
  // library.
  MeshLibrary::Provider modelMeshes();

  MeshHandle m_cube;
  MeshHandle m_cylinder;
  MeshHandle m_plane;
  // Null in a scene with no renderer.
  RenderSystem* m_render = nullptr;
  SceneScripts m_scripts;
  // The asset store's loadGeneration() last seen.
  uint64_t m_seenLoads = 0;
  MeshHandle m_sphere;
};

} // namespace sfs
