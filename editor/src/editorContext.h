#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/ecs/entity.h"
#include "project/project.h"
#include "scene/deletion.h"

#include <glm/glm/ext/vector_int4.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sfs
{
class RenderSystem;
class Scene;
class ScriptableObjects;
} // namespace sfs

class EditorHistory;
class EditorScene;
class Inspectable;
class SceneDocument;

// The editor state every panel reads and edits: the open project, the scene
// being edited, and the current selection.
struct EditorContext
{
  // An entity slot's eyedropper (the Inspector's), waiting for the
  // viewport's next click on an entity; Esc or a new selection disarms it.
  struct Eyedropper
  {
    // The ImGui id of the slot it's for; 0 while none is armed.
    uint32_t slot = 0;
    // The slot's entities (its holder, then for a relationship the rest of a
    // multi-selection) and its relationship type's name (empty for an entity
    // field): what the viewport checks a hovered entity against
    // (references::refusal()).
    std::vector<sfs::Entity> holders;
    std::string relation;
    // What the click picked, for the slot to take next frame (which then
    // disarms it).
    std::optional<sfs::Entity> pick;
  };

  bool hasSelection() const { return selection.isValid(); }

  /** Whether an entity is among the selected. */
  bool isSelected(const sfs::Entity& entity) const
  {
    const std::vector<sfs::Entity> all = selected();
    return std::find(all.begin(), all.end(), entity) != all.end();
  }

  /** Everything selected (alive), `selection` first; empty if nothing is. */
  std::vector<sfs::Entity> selected() const
  {
    std::vector<sfs::Entity> all;

    if (!hasSelection())
      return all;

    all.push_back(selection);

    if (std::find(selectionGroup.begin(), selectionGroup.end(), selection) ==
        selectionGroup.end())
      return all;

    for (const sfs::Entity& entity : selectionGroup)
      if (entity != selection && entity.isValid())
        all.push_back(entity);

    return all;
  }

  std::optional<Project> project;

  EditorScene* scene = nullptr;
  sfs::RenderSystem* render = nullptr;
  SceneDocument* document = nullptr;

  // Every scene edit goes through here so it can be undone.
  EditorHistory* history = nullptr;

  // The scene is a prefab's content, edited on its own (a prefab's tab), not
  // a scene: its references can only name its own entities.
  bool editingPrefab = false;

  // While playing, edits are temporary (Stop restores the scene).
  bool playing = false;

  // The project's game module isn't loaded yet (it's never been built, or is
  // being rebuilt): the game's types aren't registered, and scenes made
  // meanwhile expect its meshes to be missing. Set by the app.
  bool awaitingModule = false;

  // A panel (the code editor) owns the keyboard: editor shortcuts stand down.
  bool keyboardCaptured = false;

  // While playing: the game gets input (the viewport has focus), and mouse
  // presses and the wheel (the pointer is over the game's image).
  bool gameHasInput = false;
  bool gameHasMouse = false;

  // Give the viewport focus next frame (e.g. Play started), so the game has
  // the keyboard without a click first.
  bool focusViewport = false;

  // Where the viewport shows the scene, so the game's mouse positions can be
  // made relative to it: the OS window it's in (SDL window id; the panel may
  // be dragged out into its own) and the image's rectangle in that window, in
  // window pixels (x, y, width, height).
  uint32_t viewportWindowId = 0;
  glm::ivec4 viewportRect{0};

  // The selected entity; invalid (default) when nothing is selected. With
  // several selected (Ctrl/Shift-click in the Hierarchy), the one clicked
  // last: what works on one entity works on it.
  sfs::Entity selection;
  // Everything selected, `selection` among them. Only counts while it holds
  // `selection`: setting `selection` to anything else selects just that.
  std::vector<sfs::Entity> selectionGroup;

  // Rewrites a prefab's file (`write`, false on failure), then reloads the
  // open scenes so their instances show it. Set by the app.
  std::function<bool(const sfs::AssetId& prefab,
                     const std::function<bool()>& write)>
      rewritePrefab;

  // A prefab to edit in its own tab; the app does it next frame.
  sfs::AssetId openPrefab;

  // A node-graph material to edit in its own tab; the app does it next frame.
  sfs::AssetId openMaterial;

  // An animator controller to edit in its state graph tab; the app does it
  // next frame.
  sfs::AssetId openAnimatorGraph;

  // A text file (a script) to open in the code panel; the app does it next
  // frame.
  std::filesystem::path openText;
  // The line to open it at (from 1); 0 for none. Cleared with openText.
  int openTextLine = 0;

  // Goes up each time the project's scripts are found changed (saved in the
  // Code panel, or edited elsewhere while the editor was away).
  uint64_t scriptsRevision = 0;

  // An entity for the viewport to frame (any panel may ask; the viewport does
  // it next frame and clears this).
  sfs::Entity focusRequest;

  // A Delete that would take other entities with it (relationships whose
  // targets' deletion deletes their sources): the app asks to confirm, then
  // deletes them (deletion::destroy()) or not, and clears this.
  std::optional<deletion::Request> deleteToConfirm;

  Eyedropper eyedropper;

  // The project's asset catalogue (its assets/ folder); null without a project.
  sfs::AssetDatabase* assets = nullptr;

  // The scriptable objects loaded from the catalogue (the Game's): what the
  // Inspector's asset fields pick from, and where an edited asset is read
  // again. Set by the app.
  sfs::ScriptableObjects* scriptableObjects = nullptr;

  // An asset file was rewritten here (a material saved): the Assets panel's
  // previews check their files again.
  bool assetFilesChanged = false;

  // An asset for the Assets panel to show: it opens its folder and scrolls
  // to it (e.g. the Inspector's Select Asset). Cleared once done.
  sfs::AssetId revealAsset;
  // The same for a file outside the catalogue (a script), by its path.
  std::filesystem::path revealFile;

  // The asset selected in the Assets panel (invalid when none). The Inspector
  // shows it while no entity is selected; selecting an entity clears it.
  sfs::AssetId selectedAsset;

  // Something else selected for the Inspector to show, drawn by the panel it
  // belongs to (the Architecture board's box); null for none. The Inspector
  // shows it until an entity or asset is selected after it; its panel clears
  // it once it has nothing to show.
  Inspectable* inspected = nullptr;

  // The project script the Code panel shows (the one last entered in
  // Neovim), and a count that goes up each time one is entered, the same one
  // again included; empty and 0 until one is.
  std::filesystem::path codeScript;
  uint64_t codeScriptRevision = 0;
};
