#include "editorApp.h"

#include "assets/thumbnails.h"
#include "build/gameExporter.h"
#include "engine/core/animation/animatorController.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/cameraComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/restPoseComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/util/atomicFile.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/game/userFolder.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/standardScene.h"
#include "engine/runtime/rendering/util/activeCamera.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/scripting/scriptRegistry.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "engine/webgpu/webGpuRenderBackend.h"
#include "panels/animatorGraphPanel.h"
#include "panels/architecturePanel.h"
#include "panels/assetBrowserPanel.h"
#include "panels/codePanel.h"
#include "panels/consolePanel.h"
#include "panels/hierarchyPanel.h"
#include "panels/inspectorPanel.h"
#include "panels/materialEditorPanel.h"
#include "panels/panel.h"
#include "panels/sceneSettingsPanel.h"
#include "panels/uiPreviewPanel.h"
#include "panels/viewportPanel.h"
#include "platform/fileDialog.h"
#include "platform/paths.h"
#include "platform/shell.h"
#include "project/project.h"
#include "scene/deletion.h"
#include "scene/editorScene.h"
#include "scene/entityLabel.h"
#include "scene/parts.h"
#include "scene/prefabs.h"
#include "scene/sceneDocument.h"
#include "scripting/fieldMigration.h"
#include "scripting/scriptTemplates.h"
#include "widgets/theme.h"
#include "widgets/widgets.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int4.hpp>
#include <imgui.h>
#include <imgui_internal.h> // DockBuilder (default layout)
#include <imguizmo/ImGuizmo.h>
#include <nlohmann/json.hpp>
#include <SDL_events.h>
#include <SDL_filesystem.h>
#include <SDL_keyboard.h>
#include <SDL_rect.h>
#include <SDL_stdinc.h>
#include <SDL_video.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
constexpr const char* OPEN_DIALOG = "Open Project";
constexpr const char* NEW_DIALOG = "New Project";
constexpr const char* SAVE_SCENE_DIALOG = "Save Scene As";
constexpr const char* NEW_SCRIPT_DIALOG = "New Script";
constexpr const char* EXPORT_DIALOG = "Export Game";
constexpr const char* CLOSE_PREFAB_DIALOG = "Close Prefab";
constexpr const char* UNSAVED_DIALOG = "Unsaved Changes";
constexpr const char* RECOVER_DIALOG = "Recover Autosave";
constexpr const char* DELETE_DIALOG = "Delete";

// How often the scene is autosaved (when it has unsaved changes).
constexpr std::chrono::seconds AUTOSAVE_INTERVAL{60};

// Which build of the engine this editor runs (defined below).
std::string engineBuildStamp();

// The project's scene files, sorted by name.
std::vector<std::filesystem::path> sceneFiles(const Project& project)
{
  std::vector<std::filesystem::path> files;
  std::error_code error;

  for (const auto& entry :
       std::filesystem::directory_iterator(project.scenesFolder(), error))
    if (entry.is_regular_file() &&
        entry.path().extension() == SceneDocument::kExtension)
      files.push_back(entry.path());

  std::sort(files.begin(), files.end());
  return files;
}

// Beside a module: the engineBuildStamp() it was built for.
std::filesystem::path stampPath(const std::filesystem::path& module)
{
  return module.string() + ".engine";
}

// Beside a module: the hash of the scripts it was built from.
std::filesystem::path scriptsStampPath(const std::filesystem::path& module)
{
  return module.string() + ".scripts";
}
} // namespace

EditorApp::EditorApp(std::filesystem::path projectFolder)
    : m_startupProject(std::move(projectFolder))
{
}

void EditorApp::onUpdate(double)
{
  // A project being opened: carry on once its files are scanned.
  if (m_openingProject &&
      m_openingProject->assets.wait_for(std::chrono::seconds(0)) ==
          std::future_status::ready)
    finishOpeningProject();

  // Scripts saved, or changed while the editor was away: rebuild the game
  // (once nothing else is building, and not mid-Play).
  // A save checks the scripts against the last build's, so saving several
  // files at once (or saving unchanged ones) builds once, not per save.
  if (m_codePanel && m_codePanel->takeScriptSaved())
    checkScripts(false);

  if (m_scriptsCheck.valid() && m_scriptsCheck.wait_for(std::chrono::seconds(
                                    0)) == std::future_status::ready)
  {
    const ScriptsStamp stamp = m_scriptsCheck.get();

    if (!m_scriptsCheckIsBaseline && !m_scriptsStamp.empty() &&
        stamp.scripts != m_scriptsStamp)
      m_scriptsChanged = true;

    if (!m_scriptsStamp.empty() &&
        (stamp.scripts != m_scriptsStamp || stamp.ui != m_uiStamp))
      ++m_context.scriptsRevision;

    if (m_scriptsCheckIsBaseline)
      m_buildScriptsStamp = stamp.scripts;

    if (std::exchange(m_moduleFirstCheck, false) && m_context.project)
    {
      const std::filesystem::path module =
          m_builder.modulePath(*m_context.project);
      std::string builtFrom;
      std::ifstream(scriptsStampPath(module)) >> builtFrom;

      if (std::filesystem::exists(module) && builtFrom != stamp.scripts)
      {
        LOG_INFO("Scripts changed since the game was built: rebuilding");
        m_scriptsChanged = true;
      }
    }

    // Even against a baseline: a game module build doesn't rebuild the UI
    // Preview's.
    if (std::exchange(m_uiFirstCheck, false) ? !stamp.ui.empty()
                                             : stamp.ui != m_uiStamp)
      m_uiChanged = true;

    m_scriptsStamp = stamp.scripts;
    m_uiStamp = stamp.ui;

    if (std::exchange(m_scriptsRecheck, false))
      checkScripts(false);
  }

  // UI first: it's quick, and what's being looked at.
  if (m_uiChanged && m_context.project && !m_builder.busy() &&
      !m_openingProject)
  {
    m_uiChanged = false;
    m_builder.start(*m_context.project, ModuleBuilder::Target::UiPreview);
  }

  if (m_scriptsChanged && m_mode == Mode::Edit && m_context.project &&
      !m_builder.busy() && !m_openingProject)
  {
    m_scriptsChanged = false;
    LOG_INFO("Scripts changed: rebuilding");
    requestBuild(false);
  }

  // A scene being opened: a slice of its entities each frame.
  if (m_document && m_document->opening())
    m_document->continueOpening(std::chrono::milliseconds(8));

  // A panel asked to edit a prefab; a prefab's tab was closed (its X, or the
  // dialog asking whether to apply first).
  if (m_context.openPrefab.valid())
    openPrefab(std::exchange(m_context.openPrefab, {}));

  if (!m_context.openText.empty() && m_codePanel)
    m_codePanel->openFile(std::exchange(m_context.openText, {}),
                          std::exchange(m_context.openTextLine, 0));

  if (m_context.openMaterial.valid())
    openMaterial(std::exchange(m_context.openMaterial, {}));

  if (m_context.openAnimatorGraph.valid())
    openAnimatorGraph(std::exchange(m_context.openAnimatorGraph, {}));

  // State graph tabs closed: every edit was saved as it was made.
  std::erase_if(m_animatorPanels,
                [this](AnimatorGraphPanel* panel)
                {
                  if (panel->open())
                    return false;

                  std::erase_if(m_panels,
                                [panel](const auto& owned)
                                { return owned.get() == panel; });
                  return true;
                });

  // Material tabs closed (and their changes saved or discarded).
  std::erase_if(m_materialPanels,
                [this](MaterialEditorPanel* panel)
                {
                  if (!panel->finished())
                    return false;

                  std::erase_if(m_panels,
                                [panel](const auto& owned)
                                { return owned.get() == panel; });
                  return true;
                });

  if (Workspace* closing = std::exchange(m_closeNow, nullptr))
    closePrefab(*closing);

  std::vector<Workspace*> closed;

  for (const auto& workspace : m_workspaces)
    if (workspace->prefab.valid() && !workspace->viewport->open() &&
        workspace.get() != m_closing)
      closed.push_back(workspace.get());

  for (Workspace* workspace : closed)
  {
    if (!prefabChanged(*workspace))
    {
      closePrefab(*workspace);
      continue;
    }

    workspace->viewport->open() = true; // until the dialog's answered
    m_closing = workspace;
    m_requestedDialog = Dialog::ClosePrefab;
    break;
  }

  // A viewport focused (clicked, or its tab) edits its scene. During Play the
  // scene being played stays.
  for (const auto& workspace : m_workspaces)
    if (workspace->viewport->takeActivationRequest() && m_mode == Mode::Edit)
      activate(*workspace);

  for (const auto& workspace : m_workspaces)
    workspace->viewport->setUnsaved(unsaved(*workspace));

  if (m_active && unsaved(*m_active) != m_titleUnsaved)
    updateWindowTitle();

  autosave();

  // Build results are acted on here, at the start of a frame, never while the
  // UI is mid-draw: a module swap replaces the scene.
  if (const std::optional<bool> built = m_builder.poll();
      built && m_builder.target() == ModuleBuilder::Target::UiPreview)
  {
    if (m_uiPreview)
      m_uiPreview->setBuildFailed(!*built);

    if (*built && m_uiPreview && m_context.project)
      m_uiPreview->loadPreviewModule(
          m_builder.uiPreviewPath(*m_context.project));

    if (std::exchange(m_moduleBuildQueued, false))
      requestBuild(m_playAfterBuild);
  }
  else if (built && m_builder.target() == ModuleBuilder::Target::Web)
  {
    if (*built)
    {
      LOG_INFO("Exported for the web to " + m_webExport.string() +
               " (serve the folder over http to play it)");
      shell::openExternally(m_webExport);
    }
  }
  else if (built)
  {
    const bool startPlaying = *built && m_playAfterBuild;
    const bool startExport = *built && m_exportAfterBuild;
    m_playAfterBuild = false;
    m_exportAfterBuild = false;

    if (*built)
      stampModule();

    if (*built && swapModule() && startPlaying)
      play();

    if (startExport)
      exportGame();
  }

  // Back in the editor from elsewhere (an editor, Blender): files may have
  // changed, so the Assets panel reads its folders again.
  const bool focused = SDL_GetKeyboardFocus() != nullptr;

  if (focused && !m_appFocused && m_assetPanel)
    m_assetPanel->requestRefresh();

  if (focused && !m_appFocused)
    checkScripts(false);

  m_appFocused = focused;

  // The viewport sets it again while it draws, if it still has focus.
  m_context.gameHasInput = false;
  m_context.gameHasMouse = false;

  for (const auto& panel : m_panels)
    panel->update(m_context);
}

std::unique_ptr<sfs::IRenderBackend> EditorApp::makeRenderBackend()
{
  // The engine's backend, like a game's (the player's), through the registry.
  sfs::registerWebGpuBackend();
  std::unique_ptr<sfs::IRenderBackend> backend = Game::makeRenderBackend();

  // An editor needn't redraw faster than the display: vsync keeps it from
  // running the GPU flat out.
  if (backend)
    backend->setVsync(true);

  return backend;
}

bool EditorApp::onCloseRequested()
{
  if (!losesChanges(Pending::Quit))
    return true;

  if (m_pendingAction.kind != Pending::Quit)
    guarded({Pending::Quit});

  return false;
}

void EditorApp::onDestroy()
{
  // Save the layout (with the panels' own settings, which only they can
  // write) now, before the panels go; ImGui's own save at shutdown would
  // leave them out.
  if (ImGui::GetCurrentContext() && ImGui::GetIO().IniFilename)
  {
    ImGui::SaveIniSettingsToDisk(ImGui::GetIO().IniFilename);
    ImGui::GetIO().IniFilename = nullptr;
  }

  // Panels hold the backend's scene target and a logger sink; release them
  // while both still exist.
  m_materialPanels.clear();
  m_panels.clear();
}

void EditorApp::onRender()
{
  sfs::IRenderBackend& backend = *renderBackend();
  backend.imguiNewFrame();
  ImGuizmo::BeginFrame();

  drawStatusBar(); // first: it takes its strip before the dockspace fills the
                   // rest
  const ImGuiID dockspace = ImGui::DockSpaceOverViewport();

  // With no saved layout (first run, or imgui.ini deleted) the dockspace starts
  // empty: arrange the panels like a typical engine, once. Window > Reset
  // Layout arranges them so again.
  if (!m_layoutChecked)
  {
    m_layoutChecked = true;
    const ImGuiDockNode* root = ImGui::DockBuilderGetNode(dockspace);

    if (!root || (root->IsLeafNode() && root->Windows.empty()))
      buildDefaultLayout(dockspace);
  }

  if (std::exchange(m_resetLayout, false))
  {
    m_settings.openAllPanels();
    buildDefaultLayout(dockspace);
  }

  // A dock node shows the focused window's tab, and a window takes the focus
  // as it first appears (the last panel made, the UI Preview): none has it at
  // first, so each node shows the tab it did last time.
  if (m_startFrames > 0)
  {
    --m_startFrames;
    ImGui::SetWindowFocus(nullptr);
  }

  showDefaultTabs();
  m_settings.update();

  handleShortcuts();

  drawMenuBar();
  drawProjectDialogs();

  // Focusing by name also brings the Viewport's tab to the front if another
  // tab (say Code) was showing.
  if (std::exchange(m_context.focusViewport, false))
    ImGui::SetWindowFocus(sceneWorkspace().viewport->title());

  // A new tab exists once it's been drawn.
  if (!m_focusWindow.empty() && ImGui::FindWindowByName(m_focusWindow.c_str()))
    ImGui::SetWindowFocus(std::exchange(m_focusWindow, {}).c_str());

  for (const auto& panel : m_panels)
    panel->draw(m_context);

  backend.imguiRenderDrawData();
}

void EditorApp::onSetup()
{
  // The editor draws its own UI; the engine's debug overlay would duplicate it.
  setDebugUiVisible(false);
  m_context.history = &m_history;

  sfs::IRenderBackend& backend = *renderBackend();

  m_panels.push_back(
      std::make_unique<ConsolePanel>()); // first, to catch setup logs
  // The editor's look; the UI font first, before the Code panel adds its own.
  theme::loadUiFont();
  theme::apply();
  auto sceneViewport = std::make_unique<ViewportPanel>(backend);
  auto& scene = *m_workspaces.emplace_back(std::make_unique<Workspace>());
  scene.history = &m_history;
  scene.viewport = sceneViewport.get();
  m_active = &scene;
  m_panels.push_back(std::move(sceneViewport));
  m_panels.push_back(std::make_unique<HierarchyPanel>());
  m_panels.push_back(std::make_unique<InspectorPanel>());
  m_panels.push_back(std::make_unique<SceneSettingsPanel>());
  auto codePanel = std::make_unique<CodePanel>(m_environment);
  m_codePanel = codePanel.get();
  m_panels.push_back(std::move(codePanel));
  m_panels.push_back(std::make_unique<ArchitecturePanel>(m_environment));
  auto uiPreview =
      std::make_unique<UiPreviewPanel>(backend, *sceneBackends(), *m_codePanel);
  m_uiPreview = uiPreview.get();
  auto assetPanel = std::make_unique<AssetBrowserPanel>(
      AssetBrowserPanel::Actions{
          .openScene =
              [this](const std::filesystem::path& path) {
                guarded({Pending::OpenScene, path});
              },
          .openText = [this](const std::filesystem::path& path)
          { m_codePanel->openFile(path); },
          .openPrefab =
              [this](const std::filesystem::path& path)
          {
            if (m_assets)
              if (const sfs::AssetRecord* record = m_assets->findByPath(
                      path.lexically_relative(m_assets->root())))
                m_context.openPrefab = record->id;
          },
          .newScript =
              [this](scriptTemplates::Kind kind,
                     const std::filesystem::path& folder)
          {
            m_dialogScriptKind = kind;
            m_dialogScriptFolder = folder;
            m_dialogScriptName.clear();
            m_requestedDialog = Dialog::NewScript;
          },
          .moved = [this](const std::filesystem::path& from,
                          const std::filesystem::path& to)
          { pathMoved(from, to); }},
      backend);
  m_assetPanel = assetPanel.get();
  m_panels.push_back(std::move(assetPanel));
  // After the Console and Assets, to join their dock node.
  m_panels.push_back(std::move(uiPreview));

  // The layout and window as the user left them, now the panels have added
  // their settings handlers. Which panels are open is kept for these (a
  // prefab's or material's tab is opened again as it's needed).
  std::vector<Panel*> panels;

  for (const auto& panel : m_panels)
    panels.push_back(panel.get());

  m_settings.load(backend.window(), std::move(panels));

  // The Assets panel draws prefab previews from the scene's meshes, so keep
  // their vertices (before any scene makes meshes).
  sfs::MeshLibrary::setKeepVertices(true);

  m_context.rewritePrefab =
      [this](const sfs::AssetId& prefab, const std::function<bool()>& write)
  { return rewritePrefab(prefab, write, nullptr); };
  m_context.scriptableObjects = &scriptableObjects();

  // Hashing the engine's libraries reads tens of megabytes: start now.
  m_engineStamp =
      std::async(std::launch::async, [] { return engineBuildStamp(); }).share();

  createScenes();
  // Scenes open at once, their models appearing as they load.
  m_context.scene->assetStore().setBackgroundLoading(true);

  // A project to open: start empty rather than showing the starter scene
  // while it opens.
  if (!m_startupProject.empty())
  {
    m_context.scene->clear();
    openProject(m_startupProject);
  }

  updateWindowTitle();
}

void EditorApp::alignSelectionWithView()
{
  if (m_mode != Mode::Edit || !m_context.hasSelection() ||
      !m_context.selection.hasComponent<sfs::TransformComponent>())
    return;

  m_context.history->change(
      [&]
      {
        const sfs::Camera& view = m_context.render->camera();
        sfs::Entity entity = m_context.selection;
        sfs::TransformComponent* transform =
            entity.getComponent<sfs::TransformComponent>();

        if (!transform)
          return;

        const glm::vec3 scale = transform->scale;
        sfs::hierarchy::setWorldMatrix(
            entity,
            sfs::TransformComponent(view.position(), view.orientation())
                .matrix());
        transform->scale = scale;

        if (sfs::CameraComponent* camera =
                entity.getComponent<sfs::CameraComponent>())
          camera->focusDistance = view.distance;
      });
}

void EditorApp::alignViewWithSelection()
{
  if (!m_context.hasSelection() ||
      !m_context.selection.hasComponent<sfs::TransformComponent>())
    return;

  // Not an edit: the editor's view isn't part of the scene's undo history.
  const sfs::Entity entity = m_context.selection;
  const glm::mat4 world = sfs::hierarchy::worldMatrix(entity);
  sfs::Camera& view = m_context.render->camera();

  if (sfs::CameraComponent* camera =
          entity.getComponent<sfs::CameraComponent>())
    sfs::viewThrough(*camera, world, view);
  else
    view.setPose(glm::vec3(world[3]), glm::vec3(world[0]), view.distance);
}

void EditorApp::autosave()
{
  const auto now = std::chrono::steady_clock::now();

  if (now - m_lastAutosave < AUTOSAVE_INTERVAL)
    return;

  m_lastAutosave = now;

  if (!m_context.project || !m_document || m_mode != Mode::Edit ||
      m_openingProject || m_document->opening() || !unsaved(sceneWorkspace()) ||
      m_history.revision() == m_autosavedRevision)
    return;

  const std::filesystem::path file = autosavePath(m_document->path());
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);

  if (sfs::SceneSerializer::writeJsonFile(m_document->snapshot(), file))
    m_autosavedRevision = m_history.revision();
}

std::filesystem::path
EditorApp::autosavePath(const std::filesystem::path& scene) const
{
  const std::filesystem::path folder =
      m_context.project->root() / ".sfs" / "autosave";

  if (scene.empty())
    return folder / (std::string("Untitled") + SceneDocument::kExtension);

  // Where it is in the project, else (a scene from elsewhere) by its name.
  if (const std::optional<std::string> relative =
          paths::relative(scene, m_context.project->root()))
    return folder / *relative;

  return folder / scene.filename();
}

void EditorApp::buildDefaultLayout(unsigned int dockspaceId)
{
  ImGui::DockBuilderRemoveNode(dockspaceId);
  ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(
      dockspaceId, ImGui::GetMainViewport()->WorkSize);

  // The Hierarchy on the left; the Inspector (with the UI Preview) on the
  // right; the Viewport in the middle, the Console and Assets under it.
  ImGuiID center = dockspaceId;
  const ImGuiID left = ImGui::DockBuilderSplitNode(
      center, ImGuiDir_Left, 0.18f, nullptr, &center);
  const ImGuiID right = ImGui::DockBuilderSplitNode(
      center, ImGuiDir_Right, 0.26f / 0.82f, nullptr, &center);
  const ImGuiID bottom = ImGui::DockBuilderSplitNode(
      center, ImGuiDir_Down, 0.335f, nullptr, &center);

  const std::pair<const char*, ImGuiID> places[] = {
      {"Hierarchy", left},
      {"Inspector", right},
      {"UI Preview", right},
      {"Viewport", center},
      {"Scene Settings", center},
      {"Code", center},
      {"Console", bottom},
      {"Assets", bottom},
  };

  for (const auto& [window, node] : places)
    ImGui::DockBuilderDockWindow(window, node);

  // Prefabs' and materials' tabs (when the layout's reset) with the Viewport.
  for (const auto& panel : m_panels)
    if (std::ranges::none_of(
            places,
            [&](const auto& place)
            { return std::string_view(place.first) == panel->title(); }))
      ImGui::DockBuilderDockWindow(panel->title(), center);

  ImGui::DockBuilderFinish(dockspaceId);
  // The tab of each that shows first. ImGui shows the last tab added to a
  // node, so they're brought forward once their nodes have tab bars.
  m_defaultTabsFrames = 3;
}

void EditorApp::createProject(const std::filesystem::path& folder,
                              const std::string& name)
{
  if (Project::create(folder, name))
    guarded({Pending::OpenProject, folder});
}

void EditorApp::deleteSelection()
{
  if (!m_context.hasSelection())
    return;

  deletion::request(m_context, m_context.selected());
}

void EditorApp::discardAutosave(const std::filesystem::path& scene)
{
  if (!m_context.project)
    return;

  std::error_code error;
  std::filesystem::remove(autosavePath(scene), error);
}

void EditorApp::drawEditMenu()
{
  if (!ImGui::BeginMenu("Edit"))
    return;

  // The Edit menu is the last focused panel's: a material's graph, the Assets
  // panel's file operations, or the scene's. A panel that only shows things
  // (the Console, the Architecture board) has none.
  const bool sceneEdits = sceneHasEditFocus();

  if (MaterialEditorPanel* material = materialPanelWithEdit())
  {
    if (ImGui::MenuItem("Undo", "Ctrl+Z", false, material->canUndo()))
      material->undo();

    if (ImGui::MenuItem("Redo", "Ctrl+Y", false, material->canRedo()))
      material->redo();

    ImGui::Separator();

    if (ImGui::MenuItem("Duplicate", "Ctrl+D"))
      material->duplicateSelection();

    if (ImGui::MenuItem("Delete", "Del"))
      material->deleteSelection();
  }
  else if (m_assetPanel && m_assetPanel->editFocused())
  {
    const std::string undo = "Undo " + m_assetPanel->undoLabel(),
                      redo = "Redo " + m_assetPanel->redoLabel();

    if (ImGui::MenuItem(m_assetPanel->canUndo() ? undo.c_str() : "Undo",
                        "Ctrl+Z",
                        false,
                        m_assetPanel->canUndo()))
      m_assetPanel->undo(m_context);

    if (ImGui::MenuItem(m_assetPanel->canRedo() ? redo.c_str() : "Redo",
                        "Ctrl+Y",
                        false,
                        m_assetPanel->canRedo()))
      m_assetPanel->redo(m_context);

    ImGui::Separator();

    if (ImGui::MenuItem("Duplicate", "Ctrl+D"))
      m_assetPanel->duplicateSelected(m_context);

    if (ImGui::MenuItem("Delete", "Del"))
      m_assetPanel->deleteSelected(m_context);
  }
  else
  {
    const bool selected = sceneEdits && m_context.hasSelection();

    if (ImGui::MenuItem("Undo",
                        "Ctrl+Z",
                        false,
                        sceneEdits && m_context.history->canUndo()))
      m_context.history->undo();

    if (ImGui::MenuItem("Redo",
                        "Ctrl+Y",
                        false,
                        sceneEdits && m_context.history->canRedo()))
      m_context.history->redo();

    ImGui::Separator();

    if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, selected))
      duplicateSelection();

    if (ImGui::MenuItem("Delete", "Del", false, selected))
      deleteSelection();
  }

  ImGui::Separator();
  const bool canAlign =
      sceneEdits && m_mode == Mode::Edit && m_context.hasSelection() &&
      m_context.selection.hasComponent<sfs::TransformComponent>();

  if (ImGui::MenuItem("Align With View", "Ctrl+Shift+F", false, canAlign))
    alignSelectionWithView();

  ImGui::SetItemTooltip(
      "Move the selection to where the viewport is looking from");

  if (ImGui::MenuItem("Align View With Selected", nullptr, false, canAlign))
    alignViewWithSelection();

  ImGui::SetItemTooltip(
      "Look through the selection (a camera's view, while editing)");
  ImGui::EndMenu();
}

void EditorApp::drawMenuBar()
{
  if (!ImGui::BeginMainMenuBar())
    return;

  if (ImGui::BeginMenu("File"))
  {
    if (ImGui::MenuItem("New Project..."))
      m_requestedDialog = Dialog::New;

    if (ImGui::MenuItem("Open Project..."))
      m_requestedDialog = Dialog::Open;

    ImGui::Separator();
    drawSceneMenu();
    ImGui::Separator();

    if (ImGui::MenuItem("Export Game...",
                        nullptr,
                        false,
                        m_context.project && !moduleBuilding()))
      m_requestedDialog = Dialog::Export;

    ImGui::Separator();

    if (ImGui::MenuItem("Exit"))
      guarded({Pending::Quit});

    ImGui::EndMenu();
  }

  drawEditMenu();
  drawScriptsMenu();

  if (ImGui::BeginMenu("Window"))
  {
    for (const auto& panel : m_panels)
      ImGui::MenuItem(panel->title(), nullptr, &panel->open());

    ImGui::Separator();

    // The project's animator controllers, each opening on its state graph.
    if (ImGui::BeginMenu("Animator Graph", m_assets.has_value()))
    {
      const std::vector<sfs::ScriptableObjects::Entry> controllers =
          scriptableObjects().list(
              sfs::reflect::keyOf<sfs::AnimatorController>());

      for (const sfs::ScriptableObjects::Entry& controller : controllers)
        if (ImGui::MenuItem(controller.name.c_str()))
          m_context.openAnimatorGraph = controller.asset;

      if (controllers.empty())
        ImGui::TextDisabled("No animator controllers: right-click in Assets "
                            "> New Animator Controller");

      ImGui::EndMenu();
    }

    ImGui::Separator();

    if (ImGui::MenuItem("Reset Layout"))
      m_resetLayout = true;

    ImGui::EndMenu();
  }

  drawPlayControls();

  ImGui::EndMainMenuBar();
}

void EditorApp::drawPlayControls()
{
  // Centred in the menu bar, like most engines.
  const char* playOrStop = m_mode == Mode::Playing ? "Stop" : "Play";
  const char* label = moduleBuilding() ? "Building..." : playOrStop;
  const float width = ImGui::CalcTextSize("Building...").x + 24.0f;
  ImGui::SameLine((ImGui::GetWindowWidth() - width) * 0.5f);

  ImGui::BeginDisabled(moduleBuilding() || !m_context.project);
  // Captured once: pressing Stop changes the mode before the colour is popped.
  const bool playing = m_mode == Mode::Playing;

  if (playing)
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.25f, 0.20f, 1.0f));

  if (ImGui::Button(label, ImVec2(width, 0.0f)))
    playing ? stop() : requestBuild(true);

  if (playing)
    ImGui::PopStyleColor();

  ImGui::EndDisabled();
  ImGui::SetItemTooltip("Build the scripts and play the scene (Ctrl+P)");
}

void EditorApp::drawProjectDialogs()
{
  // Popups must open from the same ID stack they're drawn in, so the menu
  // only requests them and they open here.
  if (m_requestedDialog == Dialog::Open)
    ImGui::OpenPopup(OPEN_DIALOG);
  else if (m_requestedDialog == Dialog::New)
    ImGui::OpenPopup(NEW_DIALOG);
  else if (m_requestedDialog == Dialog::SaveSceneAs)
    ImGui::OpenPopup(SAVE_SCENE_DIALOG);
  else if (m_requestedDialog == Dialog::NewScript)
    ImGui::OpenPopup(NEW_SCRIPT_DIALOG);
  else if (m_requestedDialog == Dialog::Export && m_context.project)
  {
    // Defaults: the project's start scene (else the open one), into builds/.
    const Project& project = *m_context.project;
    m_exportFolder =
        (project.exportFolder() / m_environment.platformName()).string();

    if (!m_lastExportFolder.empty())
      m_exportFolder = m_lastExportFolder;

    m_exportStartScene = project.startScene().generic_string();

    if (m_exportStartScene.empty() && !m_document->path().empty())
      m_exportStartScene =
          (std::filesystem::path("scenes") / m_document->path().filename())
              .generic_string();

    ImGui::OpenPopup(EXPORT_DIALOG);
  }
  else if (m_requestedDialog == Dialog::ClosePrefab)
    ImGui::OpenPopup(CLOSE_PREFAB_DIALOG);
  else if (m_requestedDialog == Dialog::Unsaved)
    ImGui::OpenPopup(UNSAVED_DIALOG);
  else if (m_requestedDialog == Dialog::Recover)
    ImGui::OpenPopup(RECOVER_DIALOG);

  if (m_context.deleteToConfirm && !ImGui::IsPopupOpen(DELETE_DIALOG))
    ImGui::OpenPopup(DELETE_DIALOG);

  m_requestedDialog = Dialog::None;
  drawClosePrefabDialog();
  drawDeleteDialog();
  drawUnsavedDialog();
  drawRecoverDialog();

  if (ImGui::BeginPopupModal(
          NEW_SCRIPT_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
  {
    ImGui::Text("New %s (class name, also the file name):",
                scriptTemplates::label(m_dialogScriptKind));

    if (m_context.project && !m_dialogScriptFolder.empty())
    {
      const std::filesystem::path root = m_context.project->root();
      ImGui::TextDisabled(
          "In %s",
          paths::relative(m_dialogScriptFolder, root).value_or("").c_str());
    }

    ImGui::SetNextItemWidth(320.0f);
    widgets::inputText("##scriptName", m_dialogScriptName);
    const bool valid = scriptTemplates::isValidName(m_dialogScriptName);

    if (valid && m_dialogScriptKind == scriptTemplates::Kind::Request)
      ImGui::TextDisabled(
          "Its response: %s",
          scriptTemplates::responseName(m_dialogScriptName).c_str());

    ImGui::BeginDisabled(!valid);

    if (ImGui::Button("Create") && m_context.project)
    {
      const std::filesystem::path scripts = m_context.project->scriptsFolder();

      if (const auto created = scriptTemplates::create(
              m_dialogScriptKind,
              m_dialogScriptName,
              scripts,
              m_dialogScriptFolder.empty() ? scripts : m_dialogScriptFolder))
      {
        m_codePanel->openFile(*created);
        m_assetPanel->requestRefresh();
      }

      ImGui::CloseCurrentPopup();
    }

    ImGui::EndDisabled();
    ImGui::SameLine();

    if (ImGui::Button("Cancel"))
      ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
  }

  drawExportDialog();

  if (ImGui::BeginPopupModal(
          SAVE_SCENE_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
  {
    ImGui::TextUnformatted(
        "Scene name (saved in the project's scenes folder):");
    ImGui::SetNextItemWidth(320.0f);
    widgets::inputText("##sceneName", m_dialogSceneName);

    if (ImGui::Button("Save") && !m_dialogSceneName.empty() &&
        m_context.project)
    {
      std::filesystem::path path =
          m_context.project->scenesFolder() / m_dialogSceneName;
      path.replace_extension(SceneDocument::kExtension);
      saveSceneFile(path);
      m_assetPanel->requestRefresh();
      ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine();

    if (ImGui::Button("Cancel"))
      ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
  }

  if (ImGui::BeginPopupModal(
          OPEN_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
  {
    ImGui::TextUnformatted("Project folder (containing project.sfsproj):");
    ImGui::SetNextItemWidth(480.0f);
    widgets::inputText("##path", m_dialogPath);

    if (ImGui::Button("Open"))
    {
      guarded({Pending::OpenProject, m_dialogPath});
      ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine();

    if (ImGui::Button("Cancel"))
      ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
  }

  if (ImGui::BeginPopupModal(
          NEW_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
  {
    ImGui::SetNextItemWidth(480.0f);
    widgets::inputText("Name", m_dialogName);
    ImGui::SetNextItemWidth(480.0f);
    widgets::inputText("Folder", m_dialogPath);

    if (ImGui::Button("Create") && !m_dialogName.empty() &&
        !m_dialogPath.empty())
    {
      createProject(m_dialogPath, m_dialogName);
      ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine();

    if (ImGui::Button("Cancel"))
      ImGui::CloseCurrentPopup();

    ImGui::EndPopup();
  }
}

void EditorApp::drawRecoverDialog()
{
  if (!ImGui::BeginPopupModal(
          RECOVER_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;

  if (m_autosaves.empty() || !m_context.project)
  {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  ImGui::TextUnformatted(
      "The editor closed with unsaved changes (it crashed?). Autosaved:");
  ImGui::Spacing();
  std::optional<std::size_t> recover;
  std::optional<std::size_t> discard;

  for (std::size_t i = 0; i < m_autosaves.size(); ++i)
  {
    const Autosave& autosave = m_autosaves[i];
    ImGui::PushID(static_cast<int>(i));
    const std::string name =
        autosave.scene.empty()
            ? std::string("A new scene, never saved")
            : paths::relative(autosave.scene, m_context.project->root())
                  .value_or(autosave.scene.string());
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(name.c_str());
    ImGui::SameLine();

    if (ImGui::Button("Recover"))
      recover = i;

    ImGui::SetItemTooltip(
        "Open it with the autosaved changes (they're saved once you save it)");
    ImGui::SameLine();

    if (ImGui::Button("Discard"))
      discard = i;

    ImGui::PopID();
  }

  ImGui::Spacing();

  if (ImGui::Button("Later"))
    ImGui::CloseCurrentPopup();

  ImGui::SetItemTooltip(
      "Keep them, to be offered again when the project's next opened");

  if (discard)
  {
    std::error_code error;
    std::filesystem::remove(m_autosaves[*discard].file, error);
    m_autosaves.erase(m_autosaves.begin() +
                      static_cast<std::ptrdiff_t>(*discard));
  }
  else if (recover)
  {
    const Autosave autosave = m_autosaves[*recover];
    m_autosaves.erase(m_autosaves.begin() +
                      static_cast<std::ptrdiff_t>(*recover));

    if (const std::optional<nlohmann::json> snapshot =
            sfs::SceneSerializer::readJsonFile(autosave.file))
    {
      if (m_mode == Mode::Playing)
        stop();

      activate(sceneWorkspace());
      m_document->restore(*snapshot);
      m_document->setPath(autosave.scene);
      m_history.clear();
      m_context.selection = {};
      // It isn't what's in the scene's file (nor, until it's saved, anywhere
      // but its autosave, which stays until then).
      sceneWorkspace().appliedRevision = NEVER_SAVED;
      m_autosavedRevision = m_history.revision();
      updateWindowTitle();
      LOG_INFO("Recovered the autosave of " +
               (autosave.scene.empty() ? std::string("a new scene")
                                       : autosave.scene.filename().string()));
    }

    ImGui::CloseCurrentPopup(); // one scene is open at a time: the rest wait
  }

  ImGui::EndPopup();
}

void EditorApp::drawSceneMenu()
{
  // Scenes live in the project's scenes folder, so they need a project.
  const bool haveProject = m_context.project.has_value();

  // A new scene in a style: 3D, or a 2D game's (flat or isometric), once
  // whatever it would replace is saved (or let go).
  if (ImGui::BeginMenu("New Scene", m_mode == Mode::Edit))
  {
    std::optional<EditorScene::Style> style;

    if (ImGui::MenuItem("3D"))
      style = EditorScene::Style::ThreeD;

    if (ImGui::MenuItem("2D Flat"))
      style = EditorScene::Style::Flat;

    if (ImGui::MenuItem("2D Isometric"))
      style = EditorScene::Style::Isometric;

    ImGui::EndMenu();

    if (style)
      guarded({Pending::NewScene, {}, *style});
  }

  if (ImGui::BeginMenu("Open Scene", haveProject))
  {
    const std::vector<std::filesystem::path> files =
        sceneFiles(*m_context.project);

    for (const std::filesystem::path& file : files)
      if (ImGui::MenuItem(file.stem().string().c_str(),
                          nullptr,
                          file == m_document->path()))
        guarded({Pending::OpenScene, file});

    if (files.empty())
      ImGui::TextDisabled("No scenes in %s",
                          m_context.project->scenesFolder().string().c_str());

    ImGui::EndMenu();
  }

  // Saving during Play would write the play state over the scene.
  const bool canSave = haveProject && m_mode == Mode::Edit;

  if (ImGui::MenuItem("Save Scene", "Ctrl+S", false, canSave))
    saveScene();

  if (ImGui::MenuItem("Save Scene As...", nullptr, false, canSave))
    m_requestedDialog = Dialog::SaveSceneAs;
}

void EditorApp::drawScriptsMenu()
{
  using scriptTemplates::Kind;

  if (!ImGui::BeginMenu("Scripts", m_context.project.has_value()))
    return;

  for (const Kind kind : scriptTemplates::kinds())
  {
    if (scriptTemplates::startsGroup(kind))
      ImGui::Separator();

    const std::string label =
        std::string("New ") + scriptTemplates::label(kind) + "...";

    if (ImGui::MenuItem(label.c_str()))
    {
      m_dialogScriptKind = kind;
      m_dialogScriptFolder.clear(); // the scripts folder itself
      m_dialogScriptName.clear();
      m_requestedDialog = Dialog::NewScript;
    }
  }

  ImGui::Separator();

  if (ImGui::MenuItem("Build", "Ctrl+B", false, !moduleBuilding()))
    requestBuild(false);

  ImGui::EndMenu();
}

void EditorApp::drawStatusBar()
{
  const ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav;
  // One row of frame height, with the same small margin above and below.
  const float margin = 4.0f;
  const float height = ImGui::GetFrameHeight() + 2.0f * margin;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(ImGui::GetStyle().WindowPadding.x, margin));
  const bool open = ImGui::BeginViewportSideBar(
      "##status", ImGui::GetMainViewport(), ImGuiDir_Down, height, flags);
  ImGui::PopStyleVar();

  if (!open)
  {
    ImGui::End();
    return;
  }

  // Each background task: what it is, and how far (negative: unknown).
  struct Task
  {
    std::string label;
    float fraction;
    std::function<void()> stop =
        {}; // offered as a button, if it can be stopped
  };
  std::vector<Task> tasks;

  if (m_openingProject)
    tasks.push_back({"Loading " + m_openingProject->project.name(), -1.0f});

  if (m_document && m_document->opening())
  {
    const auto [done, total] = m_document->openingProgress();
    tasks.push_back(
        {"Loading scene " + std::to_string(done) + "/" + std::to_string(total),
         total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f});
  }

  if (m_builder.busy())
  {
    const int percent = m_builder.percent();
    tasks.push_back({m_builder.target() == ModuleBuilder::Target::UiPreview
                         ? "Building UI previews"
                         : "Building scripts",
                     percent < 0 ? -1.0f : percent / 100.0f,
                     [this] { m_builder.cancel(); }});
  }

  if (m_context.scene)
  {
    const sfs::AssetStore::LoadProgress loads =
        m_context.scene->assetStore().loadProgress();

    if (loads.done < loads.total)
      tasks.push_back(
          {"Loading models " + std::to_string(loads.done) + "/" +
               std::to_string(loads.total),
           static_cast<float>(loads.done) / static_cast<float>(loads.total)});
  }

  if (m_assetPanel && m_assetPanel->refreshing())
    tasks.push_back({"Checking for changed files", -1.0f});

  if (m_assetPanel)
  {
    const Thumbnails::Progress previews = m_assetPanel->previewProgress();

    if (previews.done < previews.total)
      tasks.push_back({"Making previews " + std::to_string(previews.done) +
                           "/" + std::to_string(previews.total),
                       static_cast<float>(previews.done) /
                           static_cast<float>(previews.total)});
  }

  // Every item centred in the row, whatever its height.
  const float rowTop = ImGui::GetCursorPosY();
  const auto centre = [&](float itemHeight)
  {
    ImGui::SetCursorPosY(rowTop +
                         (ImGui::GetFrameHeight() - itemHeight) * 0.5f);
  };
  const float lineHeight = ImGui::GetTextLineHeight();

  if (tasks.empty())
  {
    centre(lineHeight);
    ImGui::TextDisabled("Ready");
  }

  for (std::size_t i = 0; i < tasks.size(); ++i)
  {
    if (i > 0)
      ImGui::SameLine(0.0f, 24.0f);

    centre(lineHeight);
    ImGui::PushID(static_cast<int>(i));

    if (widgets::progress(tasks[i].label.c_str(),
                          tasks[i].fraction,
                          static_cast<bool>(tasks[i].stop)))
      tasks[i].stop();

    ImGui::PopID();
  }

  // The open project's folder, on the right.
  if (m_context.project)
  {
    const std::string folder = m_context.project->root().string();
    ImGui::SameLine(ImGui::GetWindowWidth() -
                    ImGui::CalcTextSize(folder.c_str()).x -
                    ImGui::GetStyle().WindowPadding.x);
    centre(lineHeight);
    ImGui::TextDisabled("%s", folder.c_str());
  }

  ImGui::End();
}

void EditorApp::drawUnsavedDialog()
{
  if (!ImGui::BeginPopupModal(
          UNSAVED_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;

  const Pending kind = m_pendingAction.kind;

  if (kind == Pending::None)
  {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  // What has changes, and what's about to happen to them.
  const bool sceneChanged = unsaved(sceneWorkspace());

  if (sceneChanged)
    ImGui::Text("The scene %s has unsaved changes.",
                m_document->hasPath()
                    ? m_document->path().filename().string().c_str()
                    : "(new, never saved)");

  if (kind == Pending::Quit)
  {
    for (const auto& workspace : m_workspaces)
      if (workspace->prefab.valid() && unsaved(*workspace))
        if (const sfs::AssetRecord* record =
                m_assets ? m_assets->find(workspace->prefab) : nullptr)
          ImGui::Text("The prefab %s has changes not applied.",
                      record->path.filename().string().c_str());

    for (const MaterialEditorPanel* panel : m_materialPanels)
      if (panel->unsaved())
        if (const sfs::AssetRecord* record =
                m_assets ? m_assets->find(panel->material()) : nullptr)
          ImGui::Text("The material %s has unsaved changes.",
                      record->path.filename().string().c_str());
  }

  ImGui::TextDisabled(kind == Pending::Quit ? "Save before closing the editor?"
                                            : "Save before going on?");

  if (sceneChanged && !m_document->hasPath())
  {
    ImGui::TextUnformatted(
        "Scene name (saved in the project's scenes folder):");
    ImGui::SetNextItemWidth(320.0f);
    widgets::inputText("##unsavedSceneName", m_dialogSceneName);
  }

  if (!m_unsavedError.empty())
    ImGui::TextColored(
        ImVec4(1.0f, 0.45f, 0.40f, 1.0f), "%s", m_unsavedError.c_str());

  ImGui::Spacing();

  if (ImGui::Button("Save"))
  {
    if (saveBefore(kind))
    {
      ImGui::CloseCurrentPopup();
      perform(std::exchange(m_pendingAction, {}));
    }
  }

  ImGui::SameLine();

  if (ImGui::Button("Don't Save"))
  {
    // Chosen: its autosave goes too, so it isn't offered back later.
    if (sceneChanged)
      discardAutosave(m_document->path());

    ImGui::CloseCurrentPopup();
    perform(std::exchange(m_pendingAction, {}));
  }

  ImGui::SameLine();

  if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
  {
    m_pendingAction = {};
    ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
}

void EditorApp::duplicateSelection()
{
  if (!m_context.hasSelection())
    return;

  // Each selected branch once (not again inside another selected one).
  const std::vector<sfs::Entity> selected = m_context.selected();
  std::vector<sfs::Entity> branches;

  for (const sfs::Entity& entity : selected)
    if (std::none_of(selected.begin(),
                     selected.end(),
                     [&](const sfs::Entity& other) {
                       return other != entity &&
                              sfs::hierarchy::isAncestor(other, entity);
                     }))
      branches.push_back(entity);

  m_context.history->change(
      [&]
      {
        const sfs::SceneSerializer serializer = m_context.scene->serializer();
        // Each whole branch, beside its original (same parent); the copies
        // selected.
        std::vector<sfs::Entity> copies;

        for (const sfs::Entity& original : branches)
        {
          sfs::Entity copy =
              serializer.loadEntity(serializer.saveEntity(original),
                                    *m_context.scene,
                                    sfs::hierarchy::parentOf(original));

          if (sfs::NameComponent* name =
                  copy.getComponent<sfs::NameComponent>())
            name->name += " (copy)";

          copies.push_back(copy);
        }

        m_context.scene->flushEntities();
        m_context.selection = copies.front();
        m_context.selectionGroup = copies;
      });
}

void EditorApp::findAutosaves()
{
  m_autosaves.clear();

  if (!m_context.project)
    return;

  const std::filesystem::path folder =
      m_context.project->root() / ".sfs" / "autosave";
  const std::filesystem::path untitled = autosavePath({});
  std::vector<std::filesystem::path> stale; // the scene's been saved since
  std::error_code error;

  for (auto it = std::filesystem::recursive_directory_iterator(folder, error);
       !error && it != std::filesystem::recursive_directory_iterator();
       it.increment(error))
  {
    std::error_code unknown;

    if (!it->is_regular_file(unknown) ||
        it->path().extension() != SceneDocument::kExtension)
      continue;

    Autosave autosave{it->path(), {}, it->last_write_time(unknown)};

    if (it->path() != untitled)
    {
      autosave.scene =
          m_context.project->root() / it->path().lexically_relative(folder);
      std::error_code missing;
      const auto saved =
          std::filesystem::last_write_time(autosave.scene, missing);

      if (!missing && saved >= autosave.written)
      {
        stale.push_back(it->path());
        continue;
      }
    }

    m_autosaves.push_back(std::move(autosave));
  }

  for (const std::filesystem::path& file : stale)
    std::filesystem::remove(file, error);
}

void EditorApp::finishOpeningProject()
{
  OpeningProject opening = std::move(*m_openingProject);
  m_openingProject.reset();
  m_context.project = std::move(opening.project);

  m_context.assets = nullptr;
  m_context.selectedAsset = {};
  setAssetDatabase(nullptr);
  scriptableObjects().setCatalogue(nullptr);
  m_assets.emplace(opening.assets.get());
  m_context.assets = &*m_assets;
  setAssetDatabase(&*m_assets);
  scriptableObjects().setCatalogue(&*m_assets);

  m_scriptsStamp.clear();
  m_uiStamp.clear();
  m_uiFirstCheck = true; // its UI Preview module is built, if it has UI
  m_moduleFirstCheck = true;

  if (m_uiPreview)
    m_uiPreview->dropPreviewModule(); // the last project's

  checkScripts(true);

  // Load the last built module first, so scenes using its components load.
  loadExistingModule();

  // Start on the project's main scene, else its first, else a new one.
  const std::vector<std::filesystem::path> files =
      sceneFiles(*m_context.project);
  const auto main = std::find_if(files.begin(),
                                 files.end(),
                                 [](const std::filesystem::path& file)
                                 { return file.stem() == "main"; });

  if (main != files.end())
    openScene(*main);
  else if (!files.empty())
    openScene(files.front());
  else
  {
    m_document->newScene();
    m_history.clear();
    m_context.selection = {};
    markSceneSaved();
  }

  updateWindowTitle();

  // Unsaved work a crash left behind.
  findAutosaves();

  if (!m_autosaves.empty())
    m_requestedDialog = Dialog::Recover;
}

void EditorApp::guarded(PendingAction action)
{
  if (!losesChanges(action.kind))
  {
    perform(action);
    return;
  }

  m_pendingAction = std::move(action);
  m_unsavedError.clear();
  m_dialogSceneName.clear();
  m_requestedDialog = Dialog::Unsaved;
}

void EditorApp::handleShortcuts()
{
  constexpr ImGuiInputFlags GLOBAL = ImGuiInputFlags_RouteGlobal;

  // Typing in the code editor: its keys (Ctrl+S, Ctrl+P, ...) are Neovim's.
  if (m_context.keyboardCaptured)
    return;

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, GLOBAL))
    saveScene();

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_B, GLOBAL))
    requestBuild(false);

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_P, GLOBAL))
    m_mode == Mode::Playing ? stop() : requestBuild(true);

  // Edit shortcuts belong to text fields while one is being typed in, and to
  // the game while it's playing with the keyboard (its own Ctrl+Z, Delete...).
  // They're the scene's only while a panel that edits it has the focus: a
  // panel with edits of its own handles its keys, and one that only shows
  // things (the Console, the Architecture board) takes none.
  if (ImGui::GetIO().WantTextInput || sceneReceivesInput() ||
      !sceneHasEditFocus())
    return;

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Z, GLOBAL))
    m_context.history->undo();

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Y, GLOBAL) ||
      ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z, GLOBAL))
    m_context.history->redo();

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_D, GLOBAL))
    duplicateSelection();

  if (ImGui::Shortcut(ImGuiKey_Delete, GLOBAL))
    deleteSelection();

  if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_F, GLOBAL))
    alignSelectionWithView();
}

bool EditorApp::losesChanges(Pending kind) const
{
  if (unsaved(sceneWorkspace()))
    return true;

  if (kind != Pending::Quit)
    return false; // opening a project applies prefabs and saves materials

  // itself
  for (const auto& workspace : m_workspaces)
    if (unsaved(*workspace))
      return true;

  for (const MaterialEditorPanel* panel : m_materialPanels)
    if (panel->unsaved())
      return true;

  return false;
}

void EditorApp::markSceneSaved()
{
  sceneWorkspace().appliedRevision = m_history.revision();
  m_autosavedRevision = m_history.revision();
}

void EditorApp::openProject(const std::filesystem::path& folder)
{
  if (m_openingProject)
    return; // one at a time

  std::optional<Project> project = Project::open(folder);

  if (!project)
    return;

  if (m_mode == Mode::Playing)
    stop();

  // Prefab and material tabs belong to the project before: their changes
  // are applied.
  while (m_workspaces.size() > 1)
  {
    Workspace& prefab = *m_workspaces.back();

    if (prefabChanged(prefab))
      applyPrefab(prefab);

    closePrefab(prefab);
  }

  for (MaterialEditorPanel* panel : m_materialPanels)
  {
    if (panel->unsaved())
      panel->save(m_context);

    std::erase_if(
        m_panels, [panel](const auto& owned) { return owned.get() == panel; });
  }

  m_materialPanels.clear();

  // State graph tabs belong to the project before too (their edits are
  // saved).
  for (AnimatorGraphPanel* panel : m_animatorPanels)
    std::erase_if(
        m_panels, [panel](const auto& owned) { return owned.get() == panel; });

  m_animatorPanels.clear();
  project->ensureBuildFiles();

  // The game played here keeps its saves where the exported game does.
  if (const std::filesystem::path folder = sfs::userFolder(project->name());
      !folder.empty())
    setSaveFolder(folder / "saves");

  std::error_code error;
  std::filesystem::create_directories(project->assetsFolder(), error);
  std::filesystem::create_directories(project->prefabsFolder(), error);

  // The project's asset catalogue, scanned on a worker (giving new files
  // their .meta); nothing else touches it until it's handed over.
  auto assets = std::async(std::launch::async,
                           [root = project->root()]
                           {
                             return sfs::AssetDatabase(
                                 root,
                                 sfs::AssetDatabase::Mode::ReadWrite,
                                 sfs::AssetDatabase::projectFolders());
                           });
  m_openingProject = OpeningProject{std::move(*project), std::move(assets)};
}

void EditorApp::openScene(const std::filesystem::path& path)
{
  if (m_mode == Mode::Playing)
    stop();

  activate(sceneWorkspace());
  m_document->beginOpen(path); // its entities come in over the next frames
  m_history.clear();
  m_context.selection = {};
  markSceneSaved();
  updateWindowTitle();
}

void EditorApp::perform(const PendingAction& action)
{
  switch (action.kind)
  {
  case Pending::None:
    break;
  case Pending::Quit:
    endLoop(sfs::exitCodes::PASSED);
    break;
  case Pending::NewScene:
    if (m_mode == Mode::Playing)
      stop();

    activate(sceneWorkspace());
    m_document->newScene(action.style);
    m_history.clear();
    m_context.selection = {};
    markSceneSaved();
    updateWindowTitle();
    break;
  case Pending::OpenScene:
    openScene(action.path);
    break;
  case Pending::OpenProject:
    openProject(action.path);
    break;
  }
}

void EditorApp::requestBuild(bool thenPlay)
{
  if (!m_context.project)
    return;

  // Play's build shows in the Console.
  if (thenPlay && m_mode == Mode::Edit)
    showConsoleForPlay();

  if (m_builder.busy())
  {
    // Already building (e.g. after a script was saved): Play once it's done.
    // A UI Preview build is quick: build the module after it.
    m_playAfterBuild |= thenPlay;

    if (m_builder.target() == ModuleBuilder::Target::UiPreview)
      m_moduleBuildQueued = true;

    return;
  }

  if (m_mode == Mode::Playing)
    stop(); // rebuilding replaces the module the play session runs

  if (m_builder.start(*m_context.project))
  {
    m_playAfterBuild = thenPlay;
    checkScripts(true); // what this build is of: not a change to rebuild for
  }
}

bool EditorApp::saveBefore(Pending kind)
{
  m_unsavedError.clear();

  // What's saved is the scene being edited, not what Play made of it.
  if (m_mode == Mode::Playing)
    stop();

  if (unsaved(sceneWorkspace()))
  {
    if (m_document->hasPath())
    {
      if (!saveSceneFile())
        m_unsavedError = "The scene couldn't be saved (see the Console).";
    }
    else if (m_dialogSceneName.empty())
      m_unsavedError = "Name the scene to save it.";
    else
    {
      std::filesystem::path path =
          m_context.project->scenesFolder() / m_dialogSceneName;
      path.replace_extension(SceneDocument::kExtension);

      if (saveSceneFile(path))
      {
        if (m_assetPanel)
          m_assetPanel->requestRefresh();
      }
      else
        m_unsavedError = "The scene couldn't be saved (see the Console).";
    }
  }

  if (kind == Pending::Quit)
  {
    for (const auto& workspace : m_workspaces)
      if (workspace->prefab.valid() && unsaved(*workspace) &&
          !applyPrefab(*workspace))
        m_unsavedError = "A prefab couldn't be applied (see the Console).";

    for (MaterialEditorPanel* panel : m_materialPanels)
      if (panel->unsaved() && !panel->save(m_context))
        m_unsavedError = "A material couldn't be saved (see the Console).";
  }

  return m_unsavedError.empty();
}

void EditorApp::saveScene()
{
  if (!m_context.project || m_mode != Mode::Edit)
    return;

  if (editingPrefab())
  {
    applyPrefab(*m_active); // Ctrl+S saves what's being edited
    return;
  }

  if (m_document->hasPath())
    saveSceneFile();
  else
    m_requestedDialog = Dialog::SaveSceneAs; // first save picks a name
}

bool EditorApp::saveSceneFile(const std::filesystem::path& as)
{
  const std::filesystem::path before = m_document->path();

  if (!(as.empty() ? m_document->save() : m_document->saveAs(as)))
    return false;

  markSceneSaved();
  // Its autosave (under the name it had, and the one it has) is out of date.
  discardAutosave(before);
  discardAutosave(m_document->path());
  updateWindowTitle();
  return true;
}

bool EditorApp::sceneHasEditFocus() const
{
  const Panel* focused = editFocusPanel(m_panels);
  return focused && focused->edits() == Panel::Edits::Scene;
}

void EditorApp::showConsoleForPlay()
{
  // Remembered once: a Play whose build failed left the Console showing, and
  // the next Play shouldn't take it for the tab to go back to.
  if (!m_tabBeforePlay)
    m_tabBeforePlay = widgets::shownTab("Console");

  for (const auto& panel : m_panels)
    if (std::string_view(panel->title()) == "Console")
      panel->open() = true;

  widgets::showTab("Console");
}

void EditorApp::showDefaultTabs()
{
  if (m_defaultTabsFrames == 0)
    return;

  // Not the focused window's (see onRender).
  ImGui::SetWindowFocus(nullptr);
  bool docked = true;

  for (const char* tab : {"Inspector", "Viewport", "Console"})
  {
    const ImGuiWindow* window = ImGui::FindWindowByName(tab);
    docked &= window && window->DockNode && window->DockNode->TabBar;
    widgets::showTab(tab);
  }

  if (docked)
    --m_defaultTabsFrames;
}

bool EditorApp::unsaved(const Workspace& workspace) const
{
  // Without a project there's nowhere to save a scene to, nor anything to lose.
  if (!workspace.prefab.valid() && !m_context.project)
    return false;

  return workspace.history->revision() != workspace.appliedRevision;
}

void EditorApp::updateWindowTitle()
{
  std::string title = "SfsEditor";
  m_titleUnsaved = m_active && unsaved(*m_active);

  if (m_context.project)
  {
    std::string scene =
        m_document->hasPath() ? m_document->path().stem().string() : "Untitled";

    if (editingPrefab())
      if (const sfs::AssetRecord* record =
              m_assets ? m_assets->find(m_active->prefab) : nullptr)
        scene = "Prefab " + record->path.filename().string();

    title = m_context.project->name() + " - " + scene +
            (m_titleUnsaved ? "*" : "") +
            (m_mode == Mode::Playing ? " [Playing]" : "") + " - SfsEditor";
  }

  SDL_SetWindowTitle(window(), title.c_str());
}

namespace
{
// Floats as the scene files keep them (single precision), so JSON made in
// memory compares equal to the same JSON read back from a file.
nlohmann::json asStored(nlohmann::json json)
{
  if (json.is_number_float())
    return static_cast<double>(static_cast<float>(json.get<double>()));

  if (json.is_structured())
    for (auto& item : json)
      item = asStored(std::move(item));

  return json;
}

// The scene's one root entity (a prefab's top object), or an invalid entity
// if it has none or several.
sfs::Entity onlyRoot(EditorScene& scene)
{
  sfs::Entity root;

  for (const sfs::Entity& each : scene.roots())
  {
    if (root.isValid())
      return {};

    root = each;
  }

  return root;
}

// A prefab's content alone in a scene: its root no longer an instance, so it
// and everything below it are edited as themselves, keeping their prefab ids.
sfs::Entity loadPrefabContent(EditorScene& scene,
                              SceneDocument& document,
                              const sfs::AssetId& prefab)
{
  document.restore(nlohmann::json{
      {"formatVersion", sfs::SceneSerializer::SCENE_FORMAT_VERSION},
      {"entities", nlohmann::json::array()}});
  sfs::Entity root =
      scene.serializer().instantiate(prefabs::nameOf(prefab), scene);
  scene.flushEntities();

  if (root.isValid() && root.hasComponent<sfs::PrefabInstanceComponent>())
    root.removeComponent<sfs::PrefabInstanceComponent>();

  return root;
}
} // namespace

void EditorApp::activate(Workspace& workspace)
{
  if (&workspace == m_active)
    return;

  if (m_active)
  {
    m_active->selection = m_context.selection;
    m_active->viewport->setActive(false);
  }

  m_active = &workspace;
  m_context.selection = workspace.selection;
  m_context.focusRequest = {};
  bindContext();
  sceneManager().load(workspace.scene->id());
  workspace.viewport->setActive(true);
  updateWindowTitle();
}

bool EditorApp::applyPrefab(Workspace& workspace)
{
  const sfs::AssetRecord* record =
      m_assets ? m_assets->find(workspace.prefab) : nullptr;

  if (!record)
    return false;

  const sfs::Entity root = onlyRoot(*workspace.scene);

  if (!root.isValid())
  {
    LOG_ERROR("A prefab has one top object: put the others under it to apply");
    return false;
  }

  const auto heal = [&] { parts::heal(root, record->path.generic_string()); };

  if (&workspace == m_active)
    m_context.history->change(heal);
  else
    heal(); // its history only records while its tab is the active one

  const nlohmann::json prefab =
      workspace.scene->serializer().savePrefab(root, true);
  const bool written = rewritePrefab(
      workspace.prefab,
      [&]
      {
        if (!sfs::SceneSerializer::writeJsonFile(
                prefab, m_assets->absolutePath(*record)))
          return false;

        workspace.scene->assetStore().forgetPrefab(record->id);
        return true;
      },
      &workspace);

  if (!written)
    return false;

  workspace.appliedRevision = workspace.history->revision();
  LOG_INFO("Applied the prefab " + record->path.generic_string());
  return true;
}

void EditorApp::bindContext()
{
  m_context.scene = m_active ? m_active->scene : nullptr;
  m_context.render =
      m_context.scene ? m_context.scene->tryRenderSystem() : nullptr;
  m_context.document = m_active ? m_active->document : nullptr;
  m_context.history = m_active ? m_active->history : &m_history;
  m_context.editingPrefab = m_active && m_active->prefab.valid();
}

void EditorApp::checkScripts(bool baseline)
{
  if (!m_context.project)
    return;

  if (m_scriptsCheck.valid())
  {
    // One under way: a baseline makes it the new normal; a change asks for
    // another after it (the files may have changed since it read them).
    m_scriptsCheckIsBaseline |= baseline;
    m_scriptsRecheck |= !baseline;
    return;
  }

  m_scriptsCheckIsBaseline = baseline;
  // Contents, not file times (which can't be read reliably on a WSL share).
  m_scriptsCheck = std::async(
      std::launch::async,
      [folder = m_context.project->scriptsFolder()]
      {
        // FNV-1a: the UI files' apart (they build the UI Preview's module).
        uint64_t scripts = 14695981039346656037ull;
        uint64_t ui = scripts;
        bool anyUi = false;
        const auto mix = [](uint64_t& hash, std::string_view bytes)
        {
          for (const char c : bytes)
            hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
        };
        std::vector<std::filesystem::path> files;
        std::error_code error;

        for (auto it =
                 std::filesystem::recursive_directory_iterator(folder, error);
             !error && it != std::filesystem::recursive_directory_iterator();
             it.increment(error))
          if (it->is_regular_file(error))
            files.push_back(it->path());

        std::sort(files.begin(), files.end());

        for (const std::filesystem::path& file : files)
        {
          const std::string name = file.filename().string();
          const bool isUi =
              name.ends_with(".ui.h") || name.ends_with(".ui.cpp");
          anyUi |= isUi;
          uint64_t& hash = isUi ? ui : scripts;
          mix(hash, file.generic_string());
          std::ifstream in(file, std::ios::binary);
          mix(hash, std::string(std::istreambuf_iterator<char>(in), {}));
        }

        return ScriptsStamp{std::to_string(scripts),
                            anyUi ? std::to_string(ui) : std::string()};
      });
}

void EditorApp::closePrefab(Workspace& workspace)
{
  if (m_active == &workspace)
    activate(sceneWorkspace());

  if (m_closing == &workspace)
    m_closing = nullptr;

  if (workspace.scene)
    sceneManager().destroyScene(workspace.scene->id());

  std::erase_if(m_panels,
                [&](const auto& panel)
                { return panel.get() == workspace.viewport; });
  std::erase_if(
      m_workspaces, [&](const auto& open) { return open.get() == &workspace; });
}

void EditorApp::createScenes()
{
  for (const auto& workspace : m_workspaces)
  {
    workspace->scene = makeScene(workspace->prefab.valid());

    if (workspace->ownDocument)
      workspace->ownDocument->rebind(*workspace->scene);
    else if (m_document)
      m_document->rebind(*workspace->scene);
    else
      m_document.emplace(*workspace->scene);

    if (!workspace->ownDocument)
      workspace->document = &*m_document;
  }

  bindContext();
  sceneManager().load(m_active->scene->id());
  m_active->viewport->setActive(true);
}

void EditorApp::destroyScenes()
{
  // The preview's copy of a layer is the game module's too.
  if (m_uiPreview)
    m_uiPreview->dropObjects();

  m_context.selection = {};

  for (const auto& workspace : m_workspaces)
  {
    workspace->scene = nullptr;
    workspace->selection = {};
  }

  bindContext();
  sceneManager().destroyAll();
}

void EditorApp::drawClosePrefabDialog()
{
  if (!ImGui::BeginPopupModal(
          CLOSE_PREFAB_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;

  const sfs::AssetRecord* record =
      m_closing && m_assets ? m_assets->find(m_closing->prefab) : nullptr;

  if (!record)
  {
    m_closing = nullptr;
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  ImGui::Text("Apply your changes to %s before closing it?",
              record->path.filename().string().c_str());
  ImGui::TextDisabled("Applying updates every copy of it.");
  ImGui::Spacing();

  if (ImGui::Button("Apply"))
  {
    if (applyPrefab(*m_closing))
    {
      m_closeNow = std::exchange(m_closing, nullptr);
      ImGui::CloseCurrentPopup();
    }
  }

  ImGui::SameLine();

  if (ImGui::Button("Discard"))
  {
    m_closeNow = std::exchange(m_closing, nullptr);
    ImGui::CloseCurrentPopup();
  }

  ImGui::SameLine();

  if (ImGui::Button("Cancel"))
  {
    m_closing = nullptr;
    ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
}

void EditorApp::drawDeleteDialog()
{
  if (!ImGui::BeginPopupModal(
          DELETE_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;

  if (!m_context.deleteToConfirm)
  {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  const deletion::Request& request = *m_context.deleteToConfirm;
  ImGui::TextUnformatted(
      deletion::confirmation(request.doomed, request.cascade).c_str());
  ImGui::Spacing();
  // The first few that go with them, by name; the rest counted.
  constexpr std::size_t LISTED = 10;
  const std::vector<sfs::Entity>& also = request.cascade.also;

  for (std::size_t i = 0; i < also.size() && i < LISTED; ++i)
    if (also[i].isValid())
      ImGui::BulletText("%s", entityLabel(also[i]).c_str());

  if (also.size() > LISTED)
    ImGui::TextDisabled("and %zu more", also.size() - LISTED);

  ImGui::Spacing();

  if (ImGui::Button("Delete"))
  {
    deletion::destroy(m_context, request.doomed);
    m_context.deleteToConfirm.reset();
    ImGui::CloseCurrentPopup();
  }

  ImGui::SameLine();

  if (ImGui::Button("Cancel"))
  {
    m_context.deleteToConfirm.reset();
    ImGui::CloseCurrentPopup();
  }

  ImGui::EndPopup();
}

EditorScene* EditorApp::makeScene(bool forPrefab)
{
  EditorScene* scene = sceneManager().createScene<EditorScene>();
  sfs::RenderSystem* render = scene ? scene->tryRenderSystem() : nullptr;

  if (!render)
    return scene;

  // While editing, the viewport is the editor's own free view.
  render->setFollowSceneCamera(false);
  render->meshes().setMissingExpected(m_context.awaitingModule);

  // The tab's own AmbientLighting's sky, which restoring its content keeps.
  if (forPrefab)
    scene->showOnGrid();

  return scene;
}

MaterialEditorPanel* EditorApp::materialPanelWithEdit() const
{
  for (MaterialEditorPanel* panel : m_materialPanels)
    if (panel->editFocused())
      return panel;

  return nullptr;
}

void EditorApp::migrateProjectFiles(const fieldMigration::Changes& changes)
{
  const Project& project = *m_context.project;
  int updated = 0;

  for (const std::filesystem::path& folder : {project.scenesFolder(),
                                              project.prefabsFolder(),
                                              project.assetsFolder()})
  {
    std::error_code error;

    for (auto it = std::filesystem::recursive_directory_iterator(folder, error);
         !error && it != std::filesystem::recursive_directory_iterator();
         it.increment(error))
    {
      const std::filesystem::path& file = it->path();
      const std::filesystem::path extension = file.extension();
      const bool scriptableObject =
          extension == sfs::ScriptableObjects::kExtension;

      if (extension != SceneDocument::kExtension && extension != ".prefab" &&
          !scriptableObject)
        continue;

      std::optional<nlohmann::json> data =
          sfs::SceneSerializer::readJsonFile(file);

      if (!data ||
          !(scriptableObject
                ? fieldMigration::applyToScriptableObject(changes, *data)
                : fieldMigration::apply(changes, *data)) ||
          !sfs::SceneSerializer::writeJsonFile(*data, file))
        continue;

      ++updated;

      const sfs::AssetRecord* record =
          m_assets
              ? m_assets->findByPath(file.lexically_relative(m_assets->root()))
              : nullptr;

      if (!record)
        continue;

      // A prefab read before the change: read it again. (Through the
      // backend's store: the scenes may be torn down just now.) Its scenes
      // follow here, so a rescan needn't report the file again.
      renderBackend()->sceneBackends()->assetStore.forgetPrefab(record->id);
      m_assets->noteWritten(record->id);
    }
  }

  if (updated > 0)
    LOG_INFO("Updated " + std::to_string(updated) +
             " scene, prefab and scriptable object file" +
             (updated == 1 ? "" : "s"));
}

void EditorApp::openAnimatorGraph(const sfs::AssetId& controller)
{
  const sfs::AssetRecord* record =
      m_assets ? m_assets->find(controller) : nullptr;

  if (!record || record->kind != sfs::AssetKind::ScriptableObject)
    return;

  // Already open: bring its tab forward.
  for (AnimatorGraphPanel* panel : m_animatorPanels)
    if (panel->controller() == controller)
    {
      panel->open() = true;
      m_focusWindow = panel->title();
      return;
    }

  auto panel = std::make_unique<AnimatorGraphPanel>(*renderBackend(), *record);

  if (!panel->load(m_context))
    return;

  // Below the scene's viewport, which stays in view to show the preview.
  panel->dockBelow(sceneWorkspace().viewport->title());
  m_focusWindow = panel->title();
  m_animatorPanels.push_back(panel.get());
  m_panels.push_back(std::move(panel));
}

void EditorApp::openMaterial(const sfs::AssetId& material)
{
  const sfs::AssetRecord* record =
      m_assets ? m_assets->find(material) : nullptr;

  if (!record || record->kind != sfs::AssetKind::Material)
    return;

  // Already open: bring its tab forward.
  for (MaterialEditorPanel* panel : m_materialPanels)
    if (panel->material() == material)
    {
      panel->open() = true;
      m_focusWindow = panel->title();
      return;
    }

  auto panel = std::make_unique<MaterialEditorPanel>(*renderBackend(), *record);

  if (!panel->load(m_context))
    return;

  // Beside the other open materials; the first below the scene's viewport,
  // which stays in view to show the edits.
  const auto other =
      std::find_if(m_materialPanels.begin(),
                   m_materialPanels.end(),
                   [](MaterialEditorPanel* open) { return open->open(); });

  if (other != m_materialPanels.end())
    panel->dockWith((*other)->title());
  else
    panel->dockBelow(sceneWorkspace().viewport->title());

  m_focusWindow = panel->title();
  m_materialPanels.push_back(panel.get());
  m_panels.push_back(std::move(panel));
  LOG_INFO("Editing the material " + record->path.generic_string());
}

void EditorApp::openPrefab(const sfs::AssetId& prefab)
{
  const sfs::AssetRecord* record = m_assets ? m_assets->find(prefab) : nullptr;

  if (!record || record->kind != sfs::AssetKind::Prefab)
    return;

  if (m_mode == Mode::Playing)
    stop();

  // Already open: bring its tab forward.
  for (const auto& workspace : m_workspaces)
    if (workspace->prefab == prefab)
    {
      workspace->viewport->open() = true;
      m_focusWindow = workspace->viewport->title();
      activate(*workspace);
      return;
    }

  auto& workspace = *m_workspaces.emplace_back(std::make_unique<Workspace>());
  workspace.prefab = prefab;
  workspace.scene = makeScene(true);
  workspace.ownDocument = std::make_unique<SceneDocument>(*workspace.scene);
  workspace.ownDocument->setPrefabContent(true);
  workspace.ownHistory = std::make_unique<EditorHistory>(m_context);
  workspace.document = workspace.ownDocument.get();
  workspace.history = workspace.ownHistory.get();

  // A tab named after the prefab, beside the scene's.
  auto viewport = std::make_unique<ViewportPanel>(
      *renderBackend(),
      record->path.stem().string() + "###prefab-" + prefab.toString());
  viewport->dockWith(sceneWorkspace().viewport->title());
  viewport->setToolbarExtras(
      [this, &workspace](EditorContext&)
      {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(
            ImGui::ColorConvertU32ToFloat4(theme::kAccent), "Prefab");
        ImGui::SameLine();
        ImGui::BeginDisabled(workspace.history->revision() ==
                             workspace.appliedRevision);

        if (ImGui::Button("Apply"))
          applyPrefab(workspace);

        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Write the prefab (Ctrl+S): every copy of it "
                              "updates, except where a copy\n"
                              "has changed something itself");
      });
  workspace.viewport = viewport.get();
  m_focusWindow = viewport->title();
  m_panels.push_back(std::move(viewport));

  const sfs::Entity root =
      loadPrefabContent(*workspace.scene, *workspace.document, prefab);

  if (!root.isValid())
  {
    LOG_ERROR("Can't open the prefab " + record->path.generic_string());
    closePrefab(workspace);
    return;
  }

  workspace.selection = root;
  activate(workspace);
  m_context.selectedAsset = {};
  m_context.focusRequest = root;
  LOG_INFO("Editing the prefab " + record->path.generic_string());
  // Part fields a renamed model node left stale are filled again by name, as
  // an edit: the prefab then has changes to apply.
  m_context.history->change(
      [&] { parts::heal(root, record->path.generic_string()); });
}

void EditorApp::pathMoved(const std::filesystem::path& from,
                          const std::filesystem::path& to)
{
  // What moved, as it now is: the path itself, or something inside it.
  const auto follow = [&](const std::filesystem::path& path)
      -> std::optional<std::filesystem::path>
  {
    if (!paths::within(path, from))
      return std::nullopt;

    return paths::moved(path, from, to);
  };

  // Open scenes save to where their files are now.
  for (const auto& workspace : m_workspaces)
    if (workspace->document && workspace->document->hasPath())
      if (const auto now = follow(workspace->document->path()))
        workspace->document->setPath(*now);

  // The start scene, by its new path.
  if (m_context.project && !m_context.project->startScene().empty())
    if (const auto now =
            follow(m_context.project->root() / m_context.project->startScene()))
      m_context.project->setStartScene(*now);

  updateWindowTitle();
}

bool EditorApp::prefabChanged(Workspace& workspace)
{
  const sfs::AssetRecord* record =
      m_assets ? m_assets->find(workspace.prefab) : nullptr;

  if (!record)
    return false; // nothing left to apply it to

  const sfs::Entity root = onlyRoot(*workspace.scene);

  if (!root.isValid())
    return true;

  const std::optional<nlohmann::json> file =
      sfs::SceneSerializer::readJsonFile(m_assets->absolutePath(*record));
  return !file ||
         asStored(*file) !=
             asStored(workspace.scene->serializer().savePrefab(root, true));
}

void EditorApp::replaceMainScene()
{
  Workspace& scene = sceneWorkspace();
  EditorScene* old = scene.scene;

  if (m_active == &scene)
    m_context.selection = {};

  scene.selection = {};
  scene.scene = makeScene(false);
  m_document->rebind(*scene.scene);

  if (m_active == &scene)
    sceneManager().load(scene.scene->id());

  sceneManager().destroyScene(old->id());
  bindContext();
}

bool EditorApp::rewritePrefab(const sfs::AssetId& prefab,
                              const std::function<bool()>& write,
                              const Workspace* source)
{
  // During Play the main workspace is the game's scene: a reload would lose
  // its state, and what's played isn't written back.
  if (m_mode == Mode::Playing)
  {
    LOG_WARN("Prefabs aren't rewritten during Play: stop it first");
    return false;
  }

  // Each scene that may show the prefab, as it is now (with what's selected),
  // to reload once the prefab is rewritten: its instances then take the new
  // prefab, keeping their own changes.
  struct Reload
  {
    Workspace* workspace;
    std::optional<nlohmann::json> snapshot; // none: reload the prefab itself
    std::optional<std::size_t> selection;
  };
  std::vector<Reload> reloads;

  for (const auto& workspace : m_workspaces)
  {
    if (workspace.get() == source || !workspace->scene)
      continue;

    const sfs::Entity& selected = workspace.get() == m_active
                                      ? m_context.selection
                                      : workspace->selection;
    Reload reload{
        workspace.get(), std::nullopt, workspace->scene->saveOrderOf(selected)};

    if (workspace->prefab == prefab)
    {
      if (workspace->history->revision() != workspace->appliedRevision)
      {
        LOG_INFO("The prefab's tab has changes of its own, so it keeps them "
                 "(Apply there would replace this)");
        continue;
      }
    }
    else
    {
      bool hasInstances = false;

      for (const sfs::Entity& entity : workspace->scene->entities())
        hasInstances |= entity.hasComponent<sfs::PrefabInstanceComponent>();

      if (!hasInstances)
        continue;

      reload.snapshot = workspace->document->snapshot();
    }

    reloads.push_back(std::move(reload));
  }

  if (!write())
    return false;

  // Its scenes are reloaded here, so a rescan needn't report it again.
  if (m_assets)
    m_assets->noteWritten(prefab);

  for (Reload& reload : reloads)
  {
    Workspace& workspace = *reload.workspace;
    // Reloading is about the scene's contents, not where it's seen from.
    sfs::RenderSystem* render = workspace.scene->tryRenderSystem();
    const sfs::Camera camera = render ? render->camera() : sfs::Camera();

    if (reload.snapshot)
      workspace.document->restore(*reload.snapshot);
    else
    {
      loadPrefabContent(
          *workspace.scene, *workspace.document, workspace.prefab);
      workspace.history->clear();
      workspace.appliedRevision = workspace.history->revision();
    }

    if (render)
      render->camera() = camera;

    (&workspace == m_active ? m_context.selection : workspace.selection) =
        reload.selection ? workspace.scene->atSaveOrder(*reload.selection)
                         : sfs::Entity();
  }

  return true;
}

bool EditorApp::swapModule()
{
  const std::filesystem::path module = m_builder.modulePath(*m_context.project);
  const std::string moduleName = m_context.project->moduleName();
  std::vector<nlohmann::json> snapshots;

  for (const auto& workspace : m_workspaces)
    snapshots.push_back(workspace->document->snapshot());

  // The module's types as they were, to tell what the new build changed.
  const fieldMigration::Layouts before =
      fieldMigration::layoutsOf(sfs::reflect::types(), moduleName);

  // The scenes can't outlive the code behind their components: tear them
  // down, swap the module, then rebuild them from the snapshots.
  destroyScenes();
  scriptableObjects()
      .clear(); // objects of the module's types go before its code does
  m_module.unload();
  const bool loaded =
      m_module.load(module, moduleName, sfs::ModuleHost::Load::FromCopy);
  m_context.awaitingModule = !loaded;

  // Fields renamed or removed: the scenes (their history too) and the
  // project's files follow, so values move to the new names.
  const fieldMigration::Changes changes = fieldMigration::diff(
      before, fieldMigration::layoutsOf(sfs::reflect::types(), moduleName));

  if (!changes.empty())
  {
    LOG_INFO("Code changed (" + changes.describe() +
             "): updating scenes and prefabs");

    for (nlohmann::json& snapshot : snapshots)
      fieldMigration::apply(changes, snapshot);

    for (const auto& workspace : m_workspaces)
      workspace->history->rewrite([&](nlohmann::json& scene)
                                  { fieldMigration::apply(changes, scene); });

    migrateProjectFiles(changes);
  }

  createScenes();

  for (std::size_t i = 0; i < m_workspaces.size(); ++i)
    m_workspaces[i]->document->restore(snapshots[i]);

  return loaded;
}

namespace
{
// Which build of the engine this editor runs: a hash of the engine
// libraries beside it, to save and compare. (Their contents, not file times:
// those can't be read on a WSL share seen from Windows.)
std::string engineBuildStamp()
{
  char* base = SDL_GetBasePath();

  if (!base)
    return "unknown";

  const std::filesystem::path folder(base);
  SDL_free(base);

  uint64_t hash = 14695981039346656037ull; // FNV-1a
  bool found = false;
  std::vector<char> chunk(1 << 16);

  for (const char* name : {"libengine.dll",
                           "libengine-core.dll",
                           "libengine-webgpu.dll",
                           "libengine.so",
                           "libengine-core.so",
                           "libengine-webgpu.so"})
  {
    std::ifstream in(folder / name, std::ios::binary);

    if (!in)
      continue;

    found = true;

    while (in.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) ||
           in.gcount() > 0)
      for (std::streamsize i = 0; i < in.gcount(); ++i)
        hash = (hash ^ static_cast<unsigned char>(chunk[i])) * 1099511628211ull;
  }

  if (!found)
  {
    LOG_INFO("Can't find the engine libraries (looked in " + folder.string() +
             "), so a game module built for another engine won't be noticed");
    return "unknown";
  }

  return std::to_string(hash);
}

} // namespace

std::filesystem::path EditorApp::gameFolder() const
{
  return m_context.project ? m_context.project->root()
                           : std::filesystem::current_path();
}

void EditorApp::onEvent(const SDL_Event& event)
{
  if (event.type != SDL_DROPFILE)
    return;

  // SDL hands over the path string; it must be freed.
  const std::unique_ptr<char, decltype(&SDL_free)> file(
      event.drop.file, SDL_free);

  if (!m_assets || !file)
    return;

  const std::filesystem::path folder =
      m_assetPanel ? m_assetPanel->importFolder() : std::filesystem::path();

  if (const std::optional<sfs::AssetId> id =
          m_assets->import(file.get(), folder))
  {
    LOG_INFO("Imported " + m_assets->find(*id)->path.generic_string());
    m_context.selectedAsset = *id;
    m_context.selection = {};
  }
}

void EditorApp::onFatalError(const std::string& message)
{
  LOG_ERROR(message);

  if (m_mode != Mode::Edit)
  {
    LOG_ERROR("Play stopped because of the error above");
    stop();
  }
}

void EditorApp::onLoadScene(const std::filesystem::path& file)
{
  if (m_mode != Mode::Playing || !m_context.project)
    return;

  // As in an exported game. The scene being edited is untouched: it isn't
  // the document's file that's replaced, and Stop restores it.
  if (playScene(file))
    LOG_INFO("Playing " + file.generic_string());
  else
    stop();
}

void EditorApp::onQuit()
{
  if (m_mode == Mode::Playing)
  {
    LOG_INFO("The game quit");
    stop();
  }
}

sfs::StandardScene* EditorApp::replaceScene()
{
  replaceMainScene();
  m_context.render->setFollowSceneCamera(
      true); // only played into, never edited
  return m_context.scene;
}

sfs::SceneView EditorApp::sceneView() const
{
  const glm::ivec4& rect = m_context.viewportRect;
  return sfs::SceneView{.rect = SDL_Rect{rect.x, rect.y, rect.z, rect.w},
                        .windowId = m_context.viewportWindowId};
}

void EditorApp::drawExportDialog()
{
  if (!ImGui::BeginPopupModal(
          EXPORT_DIALOG, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    return;

  if (!m_context.project)
  {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }

  const Project& project = *m_context.project;

  ImGui::TextUnformatted(
      "Builds the scripts, then writes a playable copy of the game.");
  ImGui::Spacing();

  // Desktop: this platform's player and the module. Web: a page that plays it
  // in a browser (the engine compiled for it too; the first export is slow).
  int platform = m_exportWeb ? 1 : 0;
  ImGui::RadioButton("Desktop", &platform, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Web", &platform, 1);
  ImGui::SetItemTooltip(
      "A folder to put on a web server (index.html): plays in browsers with "
      "WebGPU.\nNeeds Emscripten (emsdk) where the editor builds.");
  m_exportWeb = platform == 1;

  ImGui::SetNextItemWidth(320.0f);

  if (ImGui::BeginCombo(
          "Start scene",
          m_exportStartScene.empty() ? "(choose)" : m_exportStartScene.c_str()))
  {
    for (const std::filesystem::path& scene : sceneFiles(project))
    {
      const std::string relative =
          (std::filesystem::path("scenes") / scene.filename()).generic_string();

      if (ImGui::Selectable(relative.c_str(), relative == m_exportStartScene))
        m_exportStartScene = relative;
    }

    ImGui::EndCombo();
  }

  ImGui::SetNextItemWidth(320.0f);
  widgets::inputText("##folder", m_exportFolder);
  ImGui::SameLine();

  if (ImGui::Button("Browse..."))
    if (const auto folder = fileDialog::pickFolder(
            window(), "Export the game into", m_exportFolder))
      m_exportFolder = folder->string();

  ImGui::SameLine();
  ImGui::TextUnformatted("Folder");
  // The game gets a folder of its own inside the chosen one.
  ImGui::TextDisabled("Creates %s", exportTarget().string().c_str());
  ImGui::SetNextItemWidth(320.0f);
  ImGui::InputInt2("Window size", m_exportWindowSize);
  m_exportWindowSize[0] = std::clamp(m_exportWindowSize[0], 320, 7680);
  m_exportWindowSize[1] = std::clamp(m_exportWindowSize[1], 240, 4320);

  if (!m_exportWeb)
  {
    ImGui::Checkbox("Development build", &m_exportDevelopment);
    ImGui::SetItemTooltip(
        "For trying the game out, not for shipping: its development keys "
        "work\n(F8 / Shift+F8 switch between the project's visual styles).");
  }

  ImGui::Spacing();
  ImGui::BeginDisabled(m_exportStartScene.empty() || m_exportFolder.empty());

  if (ImGui::Button("Export"))
  {
    // Everything as it's being edited goes into the game: open prefabs'
    // changes applied, then the scene saved.
    if (m_mode == Mode::Edit)
    {
      for (const auto& workspace : m_workspaces)
        if (workspace->prefab.valid() &&
            workspace->history->revision() != workspace->appliedRevision)
          applyPrefab(*workspace);

      if (m_document->hasPath())
        saveSceneFile();
    }

    m_context.project->setStartScene(m_exportStartScene);
    m_lastExportFolder = m_exportFolder;

    if (m_exportWeb)
    {
      // The web build compiles the scripts itself.
      m_webExport = exportTarget();
      m_builder.startWeb(*m_context.project,
                         m_webExport,
                         m_exportWindowSize[0],
                         m_exportWindowSize[1]);
    }
    else
    {
      requestBuild(false);
      m_exportAfterBuild = moduleBuilding();
    }

    ImGui::CloseCurrentPopup();
  }

  ImGui::EndDisabled();
  ImGui::SameLine();

  if (ImGui::Button("Cancel"))
    ImGui::CloseCurrentPopup();

  ImGui::EndPopup();
}

void EditorApp::exportGame()
{
  if (!m_context.project)
    return;

  const char* base = SDL_GetBasePath();
  const GameExporter exporter(base ? std::filesystem::path(base)
                                   : std::filesystem::current_path());

  GameExporter::Options options;
  options.output = exportTarget();
  options.startScene = m_context.project->startScene();
  options.module = m_builder.modulePath(*m_context.project);
  options.windowWidth = m_exportWindowSize[0];
  options.windowHeight = m_exportWindowSize[1];
  options.development = m_exportDevelopment;

  if (!exporter.run(*m_context.project, options).empty())
    shell::openExternally(options.output);
}

std::filesystem::path EditorApp::exportTarget() const
{
  const std::string name =
      m_context.project ? m_context.project->name() : std::string("Game");
  const std::filesystem::path executable = GameExporter::executableName(name);
  return std::filesystem::path(m_exportFolder) / executable.stem();
}

void EditorApp::loadExistingModule()
{
  const std::filesystem::path module = m_builder.modulePath(*m_context.project);

  if (!std::filesystem::exists(module))
  {
    destroyScenes();
    scriptableObjects()
        .clear(); // objects of the module's types go before its code does
    m_module.unload();
    m_context.awaitingModule = true;
    createScenes();
    LOG_INFO("No game module built yet: press Play or Build (Ctrl+B)");
    return;
  }

  // A module built for another build of the engine may not match its types
  // (a crash, not an error): build it afresh instead of loading it. The scene
  // opens meanwhile, keeping the module's meshes and components by name until
  // the build swaps it in. (A stamp rather than file times: those don't
  // compare reliably across a WSL share.)
  std::string builtFor;
  std::ifstream(stampPath(module)) >> builtFor;
  const std::string engine = m_engineStamp.get();

  if (engine != "unknown" && builtFor != engine)
  {
    destroyScenes();
    scriptableObjects()
        .clear(); // objects of the module's types go before its code does
    m_module.unload();
    m_context.awaitingModule = true;
    createScenes();
    LOG_INFO("The game module was built for an older engine: rebuilding it "
             "(its meshes show once it's built)");
    requestBuild(false);
    return;
  }

  // Drop anything that used the previous project's module.
  destroyScenes();
  m_context.awaitingModule = !m_module.load(
      module, m_context.project->moduleName(), sfs::ModuleHost::Load::FromCopy);
  createScenes();
}

void EditorApp::play()
{
  activate(sceneWorkspace()); // the scene plays, not a prefab
  m_editSnapshot = m_document->snapshot();
  // The game sees through its camera entity, if it has one (Stop restores the
  // editor's view with the snapshot).
  m_context.render->setFollowSceneCamera(true);
  // Scriptable objects load into the playing scene's meshes, fresh each Play.
  scriptableObjects().setMeshes(&m_context.render->meshes());

  // The scene plays as edited, not reloaded: a model node moved by hand since
  // it loaded rests where it now is.
  for (const sfs::Entity& entity :
       m_context.scene->query<sfs::RestPoseComponent>())
    sfs::hierarchy::recordRestPose(entity);

  sfs::startScripts(*m_context.scene,
                    m_context.scene->sceneScripts(),
                    &m_context.render->meshes());
  setPlaying(true);
  m_context.focusViewport = true; // the game has the keyboard straight away
  LOG_INFO("Playing");
  updateWindowTitle();
}

void EditorApp::setPlaying(bool playing)
{
  m_mode = playing ? Mode::Playing : Mode::Edit;
  m_context.playing = playing;
  // No asset is reloaded or destroyed while the game's jobs may read it.
  scriptableObjects().setHeld(playing);
  m_history.setEnabled(!playing); // play-mode changes are discarded on Stop
}

void EditorApp::stampModule()
{
  const std::filesystem::path module = m_builder.modulePath(*m_context.project);
  sfs::writeFileAtomically(stampPath(module), m_engineStamp.get());
  sfs::writeFileAtomically(scriptsStampPath(module), m_buildScriptsStamp);
}

void EditorApp::stop()
{
  if (m_mode != Mode::Playing)
    return;

  // Everything that happened in Play is discarded, as in other engines.
  replaceMainScene();
  scriptableObjects().setMeshes(
      nullptr); // what Play loaded, gone with its scene
  m_document->restore(m_editSnapshot);
  setPlaying(false);
  LOG_INFO("Stopped");
  updateWindowTitle();

  // Back to the tab that was showing beside the Console before Play.
  if (m_tabBeforePlay && !m_tabBeforePlay->empty())
    widgets::showTab(*m_tabBeforePlay);

  m_tabBeforePlay.reset();
}
