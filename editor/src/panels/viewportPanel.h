#pragma once

#include "camera/viewportCamera.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/renderTarget.h"
#include "engine/runtime/rendering/picking.h"
#include "panels/panel.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <imgui.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Shows the edited scene: the backend renders the scene into an offscreen
// target sized to this panel, which is drawn here as an image. Over it:
//   - click to select (ray picking against entity bounds),
//   - a move / rotate / scale gizmo on the selection (W / E / R, world or
//     local, hold Ctrl to snap),
//   - the selection's bounds outline and colliders, icons for lights and
//     outlines of what each camera entity sees, and (chosen in the Gizmos
//     menu) lines to the selection's relationship targets and from its
//     sources (these overlays and the gizmo toggle with "Gizmos", off during
//     Play by default),
//   - an entity slot's eyedropper (the Inspector's): while it's armed, a
//     click on an entity gives it to the slot instead of selecting it,
//   - camera navigation (right-drag orbit, middle-drag pan, wheel zoom, F to
//     frame the selection),
//   - a grass brush (B, with grass selected): drag over its mesh to paint
//     where grass grows, Shift to erase.
//
// The editor can show several scenes (the scene, prefabs being edited), each
// in its own viewport; one is active at a time: the context is its scene, and
// it renders. The others show their last frame, and ask to become active when
// focused (a click, or their tab).
class ViewportPanel : public Panel
{
public:
  explicit ViewportPanel(sfs::IRenderBackend& backend,
                         std::string title = "Viewport");
  ~ViewportPanel() override;
  bool active() const { return m_active; }
  /** On its first appearance, tab into the dock node of the window called
   * `window`. */
  void dockWith(std::string window) { m_dockWith = std::move(window); }
  Edits edits() const override { return Edits::Scene; }
  /** Render the active scene into this viewport (the app switches the context).
   */
  void setActive(bool active);
  /** Extra controls on the toolbar, after its own (e.g. a prefab's Apply). */
  void setToolbarExtras(std::function<void(EditorContext&)> extras)
  {
    m_toolbarExtras = std::move(extras);
  }
  /** Mark the tab as having unsaved changes. */
  void setUnsaved(bool unsaved) { m_unsaved = unsaved; }
  /** True once after the inactive viewport was focused. */
  bool takeActivationRequest()
  {
    return std::exchange(m_activationRequested, false);
  }
  void update(EditorContext& context) override;

protected:
  void beforeBegin() override;
  void drawContents(EditorContext& context) override;
  int windowFlags() const override;

private:
  enum class Tool
  {
    Move,
    Rotate,
    Scale,
    GrassBrush,   // paints the selection's GrassComponent
    TerrainBrush, // paints the splat map of the selection's terrain material
  };

  // The frame's camera matrices and where the image sits on screen.
  struct View
  {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::mat4 viewProjection{1.0f};
    ImVec2 origin{0.0f, 0.0f};
    ImVec2 size{0.0f, 0.0f};
  };

  // An entity's world bounds with everything below it (a marker box if
  // there's no mesh in its branch).
  std::optional<sfs::Aabb> branchBounds(const EditorContext& context,
                                        const sfs::Entity& entity) const;
  View
  currentView(const EditorContext& context, ImVec2 origin, ImVec2 size) const;
  void drawCameraIcons(const EditorContext& context, const View& view) const;
  void drawColliders(const EditorContext& context, const View& view) const;
  // What a drag would land on: its object outlined, and named by the cursor.
  void drawDropTarget(const EditorContext& context,
                      const View& view,
                      const sfs::SurfaceHit& hit) const;
  // True while the gizmo is hovered or dragging (so clicks don't pick).
  bool drawGizmo(EditorContext& context, const View& view);
  // Several selected: the gizmo in their middle, each moving, turning and
  // scaling as much as it does (about its own origin). `operation` is an
  // ImGuizmo::OPERATION.
  bool drawGroupGizmo(EditorContext& context,
                      const View& view,
                      const std::vector<sfs::Entity>& group,
                      int operation,
                      const float* snap);
  void drawLightIcons(const EditorContext& context, const View& view) const;
  // An entity's bounds as a box outline.
  void drawOutline(const EditorContext& context,
                   const View& view,
                   const sfs::Entity& entity,
                   ImU32 color,
                   float thickness) const;
  // A 2D game's: moves (turns, scales) the selection on its plane, through
  // its Space2D.
  bool drawPlanarGizmo(EditorContext& context, const View& view, bool snapping);
  // Lines from the selection to its relationships' targets (solid) and from
  // their sources to it (dimmer), each type in its own colour, its name shown
  // at the middle of a hovered line.
  void drawRelationLines(const EditorContext& context, const View& view);
  void drawSelectionOutline(const EditorContext& context,
                            const View& view) const;
  void drawToolbar(const EditorContext& context);
  // A texture or material dragged from the Assets panel onto an object: into
  // the material slot of the part under the cursor.
  void dropAsset(EditorContext& context, const View& view);
  void endGrassStroke(EditorContext& context);
  void endTerrainStroke(EditorContext& context);
  // While an eyedropper is armed and the image hovered: the entity under the
  // cursor, as a click would select it, goes to its slot on a click
  // (EditorContext::Eyedropper::pick), unless the slot refuses it; a hint
  // over the image says which.
  void eyedrop(EditorContext& context, const View& view) const;
  bool gizmosVisible(const EditorContext& context) const;
  void handleShortcuts(EditorContext& context);
  // What a click at the cursor hits (clickTarget()): nothing if none.
  std::optional<sfs::Entity> hitAtCursor(const EditorContext& context,
                                         const View& view) const;
  // The selected entities the gizmo moves: those with a place, not inside
  // another selected one.
  static std::vector<sfs::Entity>
  movableSelection(const EditorContext& context);
  void navigate(EditorContext& context, float viewportHeight);
  // The grass brush: its ring on the selection's mesh under the cursor, and a
  // stroke while the left button's down. True while over the image (so
  // clicks paint rather than pick).
  bool paintGrass(EditorContext& context, const View& view, bool hovered);
  // The terrain brush: the same, into the splat map of the terrain material
  // the selection is drawn with (saved to its file as each stroke ends).
  bool paintTerrain(EditorContext& context, const View& view, bool hovered);
  void pick(EditorContext& context, const View& view);
  // Save a terrain's splat map to its texture asset.
  static void saveSplat(EditorContext& context, const sfs::TextureData& splat);
  std::optional<ImVec2> toScreen(const View& view,
                                 const glm::vec3& world) const;

  sfs::IRenderBackend& m_backend;
  std::unique_ptr<sfs::IRenderTarget> m_target; // null: the backend has none
  ViewportCamera m_navigation;

  Tool m_tool = Tool::Move;
  bool m_localSpace = false;
  glm::mat4 m_groupHandles{1.0f}; // the gizmo's, with several selected
  // A 2D game's gizmo: its handles now (m_groupHandles: as the drag
  // started), and the world transforms of what it moves, as the drag started.
  glm::mat4 m_planarHandles{1.0f};
  std::vector<std::pair<sfs::Entity, sfs::TransformComponent>> m_planarStart;
  bool m_snap = false;
  bool m_gizmosInEdit = true;
  bool m_gizmosInPlay = false;
  bool m_relationLines = false; // the Gizmos menu's Relationships
  std::vector<sfs::EntityView> m_relationSources; // scratch: a target's sources
  bool m_animate = true;    // while editing (see RenderSystem::setAnimating)
  bool m_wasPlanar = false; // the scene was 2D last frame (its view top-down)

  // The grass brush: world units across, how fast it paints, erasing.
  float m_brushSize = 1.5f;
  float m_brushStrength = 0.6f;
  bool m_brushErase = false;
  int m_brushChannel = 0;     // which of the grass's maps (GrassMaps::Channel)
  bool m_brushStroke = false; // painting (an undo step open)

  // The terrain brush: world units across, how fast, which layer, how soft
  // its edge; the splat map a stroke is painting, and since the grass on it
  // last grew to match; for undoing the stroke, the map as it was before it
  // and the texels it has changed (min inclusive, max exclusive).
  float m_terrainSize = 4.0f;
  float m_terrainStrength = 0.5f;
  int m_terrainLayer = 1;
  float m_terrainSoftness = 0.6f;
  std::shared_ptr<const sfs::TextureData> m_terrainSplat;
  float m_terrainSinceGrass = 0.0f;
  std::vector<uint8_t> m_terrainBefore;
  glm::ivec2 m_terrainFrom{0};
  glm::ivec2 m_terrainTo{0};

  bool m_active = false;
  bool m_activationRequested = false;
  bool m_unsaved = false;
  std::function<void(EditorContext&)> m_toolbarExtras;
  // Where the toolbar was drawn last frame (with its backdrop): the image
  // under it doesn't take clicks, so using the toolbar doesn't also pick or
  // paint.
  ImVec2 m_toolbarMin{0.0f, 0.0f};
  ImVec2 m_toolbarMax{0.0f, 0.0f};
  std::string m_dockWith;

  // The panel's image size from the last draw; the target takes it on the next
  // update, before the scene renders into it.
  glm::ivec2 m_desiredSize{0, 0};
};
