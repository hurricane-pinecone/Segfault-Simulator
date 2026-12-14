#pragma once

#include "engine/core/animation/animatorController.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/ecs/entity.h"
#include "panels/panel.h"
#include "widgets/boardCanvas.h"

class EditorScene;

namespace sfs
{
class AnimationSystem;
class IRenderBackend;
class IRenderer;
class IRenderTarget;
class SceneManager;
struct SceneBackends;
} // namespace sfs

#include <nlohmann/json.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// An animator controller open in its own tab, as Unity's Animator window
// shows one: its states as boxes on a board and its transitions as arrows
// between them, with "Any State" for those from any state. Beside it, the
// selected state's or transition's fields, the parameters, and a preview.
//
// Every edit saves the asset, as the Inspector's edits do, and the scene's
// animators pick it up.
//
// The preview is a scene of its own, made like a prefab tab's (on a grid,
// against a plain grey) and drawn with its own renderer: a model picked from
// the project's, playing the controller as a game would (its joints move, so
// models of rigid parts animate too; nothing in it is ever saved). Its
// parameters are set from the sidebar, and the state it's in and the
// transition it's taking show on the board. In Play, a character selected in
// the game that uses this controller is shown instead, as the game drives it.
class AnimatorGraphPanel : public Panel
{
public:
  AnimatorGraphPanel(sfs::IRenderBackend& backend,
                     const sfs::AssetRecord& record);
  ~AnimatorGraphPanel() override;

  const sfs::AssetId& controller() const { return m_controller; }
  /** Open below this window (the scene's viewport), splitting its space. */
  void dockBelow(std::string title) { m_dockBelow = std::move(title); }
  /** Read the controller's file. False (logged) if it isn't one. */
  bool load(EditorContext& context);

protected:
  void beforeBegin() override;
  void drawContents(EditorContext& context) override;
  int windowFlags() const override;

private:
  // The animator the board and the parameters show, and what runs it.
  struct Shown
  {
    sfs::Entity rig;
    sfs::AnimationSystem* system = nullptr;
  };

  // A state's box id (states are 1 on; Any State is its own).
  static board::BoxId boxOf(std::size_t state) { return state + 1; }
  // The canvas with its boxes and arrows.
  void drawBoard(EditorContext& context);
  // The layer shown's own settings: its name, weight and joints.
  void drawLayer(EditorContext& context);
  // A tab for each layer (the base first), and one to add a layer.
  void drawLayerTabs();
  // Parameters, with their preview values.
  void drawParameters(EditorContext& context);
  // The preview's model picker and its picture (dragged to orbit, scrolled
  // to zoom).
  void drawPreview(EditorContext& context);
  // What the selected state or transition holds.
  void drawSelection(EditorContext& context);
  void drawSidebar(EditorContext& context);
  // Set up the preview's scene, renderer and target; false (once logged) if
  // the backend can't.
  bool ensurePreview(EditorContext& context);
  // Aim the preview's camera at its model, once its meshes are drawn.
  void frameModel();
  // The model to preview first: the one a character in the scene plays this
  // controller on, or else the project's first with clips.
  sfs::AssetId modelToPreview(EditorContext& context) const;
  // Replace the preview's model with `model`, playing this controller.
  void previewModel(const sfs::AssetId& model);
  // Save the file if the controller changed since it was last saved.
  void saveChanges(EditorContext& context);
  // Show another layer's states.
  void showLayer(std::size_t layer);
  // In Play, the selected character using this controller (its animator, or
  // one below it); otherwise the preview's.
  Shown shown(EditorContext& context);
  // A state's index by name in the layer shown, or -1.
  std::ptrdiff_t stateNamed(const std::string& name) const;
  // The layer shown's states and transitions.
  std::vector<sfs::AnimatorState>& states();
  const std::vector<sfs::AnimatorState>& states() const;
  std::vector<sfs::AnimatorTransition>& transitions();

  // What's selected besides boxes: a transition, by index.
  static constexpr std::ptrdiff_t kNone = -1;
  sfs::IRenderBackend& m_backend;
  std::vector<board::Box> m_boxes;
  board::Canvas m_board;
  sfs::AnimatorController m_asset;
  sfs::AssetId m_controller;
  std::string m_dockBelow;
  std::size_t m_layer = 0; // the layer shown: 0 the base, then layers[i - 1]
  // Making a transition: from this state (or Any State), to the next one
  // clicked.
  std::optional<std::ptrdiff_t> m_linkFrom;
  std::string m_name; // its file's name, for messages
  // Where the right-click menu was opened, in canvas units.
  ImVec2 m_menuAt{0.0f, 0.0f};
  // The preview: its backends (sharing the editor's asset store and
  // workers), renderer, scene (in a scene manager of its own, never the
  // game's), the model's root, the model, and where it's drawn.
  std::unique_ptr<sfs::SceneBackends> m_previewBackends;
  bool m_previewFailed = false;
  bool m_previewFraming = false; // its camera still to aim at the model
  sfs::AssetId m_previewModel;
  std::unique_ptr<sfs::IRenderer> m_previewRenderer;
  sfs::Entity m_previewRig;
  EditorScene* m_previewScene = nullptr; // in m_previewScenes
  std::unique_ptr<sfs::SceneManager> m_previewScenes;
  std::unique_ptr<sfs::IRenderTarget> m_previewTarget;
  nlohmann::json m_saved; // its fields as last saved
  std::ptrdiff_t m_selectedTransition = kNone;
  float m_sidebarWidth = 340.0f;
};
