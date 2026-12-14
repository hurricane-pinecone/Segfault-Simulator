#include "panels/animatorGraphPanel.h"

#include "assets/scriptableObjectFiles.h"
#include "editorContext.h"
#include "engine/core/animation/animationName.h"
#include "engine/core/animation/animatorGraph.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/camera.h"
#include "engine/runtime/animation/animationSystem.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/picking.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/sceneManager/sceneManager.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "panels/reflectedFields.h"
#include "scene/editorScene.h"
#include "widgets/widgets.h"

#include <glm/glm/geometric.hpp>
#include <imgui.h>
#include <imgui_internal.h> // FindWindowByName, DockBuilderSplitNode

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace
{

// Any State's box: no state's id comes near it.
constexpr board::BoxId ANY_BOX = board::BoxId{1} << 40;
// How near (screen pixels) a click must be to an arrow to pick it.
constexpr float PICK_DISTANCE = 6.0f;
// How far apart (canvas units) a pair of arrows each way is drawn.
constexpr float PAIR_SPREAD = 5.0f;
// How far (canvas units) Any State sits above the states.
constexpr float ANY_GAP = 90.0f;
// The preview's camera: how far it turns a pixel dragged (radians), how far
// up or down it may look, how much a scroll step brings it closer, and how it
// first looks at the model (its distance in the model's sizes).
constexpr float ORBIT_SPEED = 0.01f;
constexpr float PITCH_LIMIT = 1.4f;
constexpr float ZOOM_STEP = 0.9f;
constexpr float FRAME_DISTANCE = 1.4f;
constexpr float FRAME_YAW = 0.6f;
constexpr float FRAME_PITCH = 0.2f;
// Unplaced states' layout: how many to a row, and how far apart (canvas
// units).
constexpr std::size_t LAYOUT_COLUMNS = 3;
const ImVec2 LAYOUT_STEP(260.0f, 150.0f);

const ImU32 STATE_HEADER = IM_COL32(70, 92, 120, 255);
const ImU32 START_HEADER = IM_COL32(176, 110, 40, 255);
const ImU32 ANY_HEADER = IM_COL32(60, 120, 100, 255);
const ImU32 PLAYING = IM_COL32(110, 210, 120, 255);
const ImU32 ARROW = IM_COL32(200, 202, 196, 255);
const ImU32 ARROW_SELECTED = IM_COL32(255, 196, 80, 255);
const ImU32 ARROW_TAKEN = IM_COL32(110, 210, 120, 255);

const sfs::reflect::TypeInfo* controllerType()
{
  const sfs::reflect::TypeInfo* type =
      sfs::reflect::types().find("AnimatorController");
  return type ? type : sfs::reflect::types().find("sfs::AnimatorController");
}

// Where the segment from a box's centre towards `towards` leaves the box.
ImVec2 edgeOf(const board::Box& box, ImVec2 towards)
{
  const ImVec2 centre(
      (box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f);
  const ImVec2 half(
      (box.max.x - box.min.x) * 0.5f, (box.max.y - box.min.y) * 0.5f);
  const float dx = towards.x - centre.x;
  const float dy = towards.y - centre.y;

  if (std::abs(dx) < 1e-4f && std::abs(dy) < 1e-4f)
    return centre;

  const float scale =
      std::min(std::abs(dx) > 1e-4f ? half.x / std::abs(dx) : FLT_MAX,
               std::abs(dy) > 1e-4f ? half.y / std::abs(dy) : FLT_MAX);
  return {centre.x + dx * scale, centre.y + dy * scale};
}

ImVec2 centreOf(const board::Box& box)
{
  return {(box.min.x + box.max.x) * 0.5f, (box.min.y + box.max.y) * 0.5f};
}

// A state's body lines: what it plays.
std::vector<std::string> linesOf(const sfs::AnimatorState& state)
{
  std::vector<std::string> lines;

  if (!state.blend.empty())
  {
    std::string clips;

    for (const sfs::BlendPoint& point : state.blend)
      clips += (clips.empty() ? "" : ", ") + point.clip;

    lines.push_back("Blend: " + clips);
    lines.push_back("by " + (state.blendParameter.empty()
                                 ? std::string("(no parameter)")
                                 : state.blendParameter));
  }
  else
    lines.push_back(state.clip.empty() ? std::string("(no clip)") : state.clip);

  if (!state.loop)
    lines.push_back("Once");

  return lines;
}

// Renames what refers to a parameter or a state, after it's renamed.
void renameParameter(sfs::AnimatorController& controller,
                     const std::string& from,
                     const std::string& to)
{
  for (sfs::AnimatorState& state : controller.states)
  {
    if (state.blendParameter == from)
      state.blendParameter = to;

    if (state.speedParameter == from)
      state.speedParameter = to;
  }

  for (sfs::AnimatorTransition& transition : controller.transitions)
    for (sfs::AnimatorCondition& condition : transition.conditions)
      if (condition.parameter == from)
        condition.parameter = to;
}

void renameState(sfs::AnimatorController& controller,
                 const std::string& from,
                 const std::string& to)
{
  for (sfs::AnimatorTransition& transition : controller.transitions)
  {
    if (!from.empty() && transition.from == from)
      transition.from = to;

    if (transition.to == from)
      transition.to = to;
  }
}

std::string freeName(const sfs::AnimatorController& controller,
                     const std::string& base)
{
  for (int n = 1;; ++n)
  {
    const std::string name = n == 1 ? base : base + " " + std::to_string(n);
    const bool taken = std::any_of(controller.states.begin(),
                                   controller.states.end(),
                                   [&name](const sfs::AnimatorState& state)
                                   { return state.name == name; });

    if (!taken)
      return name;
  }
}

} // namespace

AnimatorGraphPanel::AnimatorGraphPanel(sfs::IRenderBackend& backend,
                                       const sfs::AssetRecord& record)
    : Panel(record.path.stem().string() + " (Animator)##animator" +
            record.id.toString()),
      m_backend(backend), m_controller(record.id),
      m_name(record.path.filename().string())
{
}

// The scene goes before the renderer it draws with.
AnimatorGraphPanel::~AnimatorGraphPanel()
{
  m_previewScene = nullptr;
  m_previewScenes.reset();
}

void AnimatorGraphPanel::beforeBegin()
{
  if (m_dockBelow.empty())
    return;

  // Split the viewport's dock space, as dragging a tab to its bottom edge
  // would: the scene stays in view above, showing the preview.
  if (const ImGuiWindow* other = ImGui::FindWindowByName(m_dockBelow.c_str());
      other && other->DockId)
  {
    ImGuiID below = 0;
    ImGui::DockBuilderSplitNode(
        other->DockId, ImGuiDir_Down, 0.45f, &below, nullptr);
    ImGui::SetNextWindowDockID(below, ImGuiCond_Always);
  }

  m_dockBelow.clear();
}

void AnimatorGraphPanel::drawContents(EditorContext& context)
{
  if (!context.assets || !context.assets->find(m_controller))
  {
    ImGui::TextDisabled("%s is gone", m_name.c_str());
    return;
  }

  const float width = ImGui::GetContentRegionAvail().x;
  const float boardWidth = std::max(width - m_sidebarWidth, 120.0f);

  if (ImGui::BeginChild("board", ImVec2(boardWidth, 0.0f)))
    drawBoard(context);

  ImGui::EndChild();
  ImGui::SameLine();

  if (ImGui::BeginChild("sidebar", ImVec2(0.0f, 0.0f)))
    drawSidebar(context);

  ImGui::EndChild();
  saveChanges(context);
}

int AnimatorGraphPanel::windowFlags() const
{
  return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
}

bool AnimatorGraphPanel::load(EditorContext& context)
{
  const sfs::AssetRecord* record =
      context.assets ? context.assets->find(m_controller) : nullptr;
  const std::optional<nlohmann::json> data =
      record ? scriptableObjectFiles::read(*context.assets, *record)
             : std::nullopt;
  const sfs::reflect::TypeInfo* type = controllerType();

  if (!data || !type ||
      data->value("type", std::string()) != "AnimatorController")
  {
    LOG_ERROR("Animator graph: " + m_name + " isn't an animator controller");
    return false;
  }

  const sfs::SceneSerializer serializer(sfs::reflect::types(), nullptr);
  serializer.loadObject(
      *type, &m_asset, data->value("fields", nlohmann::json::object()));
  m_saved = serializer.saveObject(*type, &m_asset);

  // States never placed (all at one spot, as a controller written by a
  // script has them) are laid out in rows, the starting state first; the
  // layout is saved with the first edit.
  const bool unplaced =
      m_asset.states.size() > 1 &&
      std::all_of(m_asset.states.begin(),
                  m_asset.states.end(),
                  [this](const sfs::AnimatorState& state) {
                    return state.position == m_asset.states.front().position;
                  });

  if (unplaced)
    for (std::size_t i = 0; i < m_asset.states.size(); ++i)
      m_asset.states[i].position = {
          static_cast<float>(i % LAYOUT_COLUMNS) * LAYOUT_STEP.x,
          static_cast<float>(i / LAYOUT_COLUMNS) * LAYOUT_STEP.y};

  m_board.frame();
  return true;
}

void AnimatorGraphPanel::drawBoard(EditorContext& context)
{
  if (!m_board.begin("states"))
    return;

  // What the previewed animator plays: its newest state, fading in or not,
  // and the states fading out.
  std::string playing;
  std::vector<std::string> fading;
  float played = 0.0f;

  if (const Shown on = shown(context); on.rig.isValid())
  {
    const auto* animator = on.rig.getComponent<const sfs::AnimatorComponent>();
    const sfs::AnimatorGraph* graph = animator->binding.graph.get();

    if (graph)
      for (const sfs::AnimationPlayback::Layer& layer :
           animator->playback.layers())
        if (layer.motion < graph->motions.size())
        {
          if (&layer == animator->playback.current())
          {
            playing = graph->motions[layer.motion].name;
            played = layer.time;
          }
          else
            fading.push_back(graph->motions[layer.motion].name);
        }
  }

  // The boxes, laid out: Any State above the rest, so its arrows don't
  // cross them.
  m_boxes.clear();
  std::vector<std::vector<std::string>> lines;
  lines.reserve(m_asset.states.size() + 1);
  ImVec2 least(FLT_MAX, FLT_MAX);

  for (std::size_t i = 0; i < m_asset.states.size(); ++i)
  {
    const sfs::AnimatorState& state = m_asset.states[i];
    lines.push_back(linesOf(state));

    if (state.name == playing)
      lines.back().push_back(
          "Playing " +
          std::to_string(static_cast<int>(std::round(played * 100.0f))) + "%");

    const ImVec2 size =
        board::boxSize(m_board.style(), state.name, lines.back());
    const ImVec2 min(state.position.x, state.position.y);
    m_boxes.push_back({boxOf(i), min, ImVec2(min.x + size.x, min.y + size.y)});
    least = ImVec2(std::min(least.x, min.x), std::min(least.y, min.y));
  }

  if (m_asset.states.empty())
    least = ImVec2(0.0f, 0.0f);

  lines.push_back({"From any state"});
  const ImVec2 anySize =
      board::boxSize(m_board.style(), "Any State", lines.back());
  const ImVec2 anyMin(least.x, least.y - anySize.y - ANY_GAP);
  m_boxes.push_back(
      {ANY_BOX, anyMin, ImVec2(anyMin.x + anySize.x, anyMin.y + anySize.y)});
  m_board.applyFrame(m_boxes);

  const auto boxFor = [this](const std::string& state) -> const board::Box*
  {
    if (state.empty())
      return &m_boxes.back();

    const std::ptrdiff_t index = stateNamed(state);
    return index >= 0 ? &m_boxes[static_cast<std::size_t>(index)] : nullptr;
  };

  // Each transition's ends, on its boxes' edges (canvas units); a pair each
  // way is drawn side by side.
  const auto endsOf =
      [&](const sfs::AnimatorTransition& transition, ImVec2& from, ImVec2& to)
  {
    const board::Box* a = boxFor(transition.from);
    const board::Box* b = boxFor(transition.to);

    if (!a || !b || a == b)
      return false;

    const ImVec2 start = centreOf(*a);
    const ImVec2 end = centreOf(*b);
    const float dx = end.x - start.x;
    const float dy = end.y - start.y;
    const float length = std::max(std::sqrt(dx * dx + dy * dy), 1e-3f);
    const ImVec2 side(-dy / length * PAIR_SPREAD, dx / length * PAIR_SPREAD);
    from = edgeOf(*a, ImVec2(end.x + side.x, end.y + side.y));
    to = edgeOf(*b, ImVec2(start.x + side.x, start.y + side.y));
    from = ImVec2(from.x + side.x, from.y + side.y);
    to = ImVec2(to.x + side.x, to.y + side.y);
    return true;
  };

  // A press: the end of a transition being made, or an arrow picked.
  const auto claim = [&](ImVec2 mouse) -> board::Press
  {
    const ImVec2 at = m_board.view().toCanvas(mouse);
    const board::Box* box = board::boxAt(m_boxes, at);

    if (m_linkFrom)
    {
      if (box && box->id != ANY_BOX)
      {
        sfs::AnimatorTransition made;
        made.from =
            *m_linkFrom >= 0
                ? m_asset.states[static_cast<std::size_t>(*m_linkFrom)].name
                : std::string();
        made.to = m_asset.states[box->id - 1].name;

        if (made.from != made.to)
        {
          m_asset.transitions.push_back(made);
          m_selectedTransition =
              static_cast<std::ptrdiff_t>(m_asset.transitions.size()) - 1;
          m_board.clearSelection();
        }
      }

      m_linkFrom.reset();
      return board::Press::Handled;
    }

    if (box)
      return board::Press::Unhandled;

    for (std::size_t i = 0; i < m_asset.transitions.size(); ++i)
    {
      ImVec2 from, to;

      if (endsOf(m_asset.transitions[i], from, to) &&
          board::linkDistance(mouse,
                              m_board.view().toScreen(from),
                              m_board.view().toScreen(to),
                              board::LinkShape::Straight,
                              m_board.zoom()) < PICK_DISTANCE)
      {
        m_selectedTransition = static_cast<std::ptrdiff_t>(i);
        m_board.clearSelection();
        return board::Press::Handled;
      }
    }

    return board::Press::Unhandled;
  };

  const board::Input input = m_board.handleMouse(m_boxes, claim);

  for (const board::BoxMove& move : input.moved)
    if (move.id != ANY_BOX && move.id - 1 < m_asset.states.size())
      m_asset.states[move.id - 1].position = {move.min.x, move.min.y};

  if (!m_board.selection().empty())
    m_selectedTransition = kNone;

  if (input.rightClicked)
  {
    m_menuAt = m_board.view().toCanvas(ImGui::GetMousePos());
    ImGui::OpenPopup(input.rightClickedBox ? "state menu" : "board menu");
  }

  if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape))
    m_linkFrom.reset();

  ImDrawList* draw = m_board.beginDraw();

  for (std::size_t i = 0; i < m_asset.transitions.size(); ++i)
  {
    const sfs::AnimatorTransition& transition = m_asset.transitions[i];
    ImVec2 from, to;

    if (!endsOf(transition, from, to))
      continue;

    board::LinkLook look;
    look.arrow = true;
    look.shape = board::LinkShape::Straight;
    const bool taken =
        !fading.empty() && transition.to == playing &&
        std::find(fading.begin(), fading.end(), transition.from) !=
            fading.end();
    look.color = static_cast<std::ptrdiff_t>(i) == m_selectedTransition
                     ? ARROW_SELECTED
                 : taken ? ARROW_TAKEN
                         : ARROW;
    look.width =
        static_cast<std::ptrdiff_t>(i) == m_selectedTransition ? 3.0f : 2.0f;
    m_board.drawLink(draw, from, to, look);
  }

  // A transition being made follows the mouse.
  if (m_linkFrom)
  {
    const board::Box& from =
        *m_linkFrom >= 0 ? m_boxes[static_cast<std::size_t>(*m_linkFrom)]
                         : m_boxes.back();
    board::LinkLook look;
    look.arrow = true;
    look.shape = board::LinkShape::Straight;
    look.color = ARROW_SELECTED;
    m_board.drawScreenLink(draw,
                           m_board.view().toScreen(centreOf(from)),
                           ImGui::GetMousePos(),
                           look);
  }

  for (std::size_t i = 0; i < m_boxes.size(); ++i)
  {
    const board::Box& box = m_boxes[i];
    const bool any = box.id == ANY_BOX;
    static const std::string NONE;
    const std::string& name = any ? NONE : m_asset.states[i].name;
    board::BoxLook look;
    look.title = any ? std::string_view("Any State") : std::string_view(name);
    look.lines = lines[i];
    look.header = any ? ANY_HEADER : i == 0 ? START_HEADER : STATE_HEADER;
    look.emphasis = !any && name == playing ? PLAYING : 0;
    look.dimmed = !any && !playing.empty() && name != playing &&
                  std::find(fading.begin(), fading.end(), name) == fading.end();
    look.hovered = m_board.hoveredBox() == box.id;
    look.selected = m_board.isSelected(box.id);
    m_board.drawBox(draw, box, look);
  }

  m_board.endDraw(draw);

  if (ImGui::BeginPopup("state menu"))
  {
    const board::BoxId id =
        m_board.selection().empty() ? 0 : m_board.selection().front();
    const bool any = id == ANY_BOX;
    const std::size_t state = any ? 0 : static_cast<std::size_t>(id - 1);

    if (id != 0 && ImGui::MenuItem("Make Transition"))
      m_linkFrom =
          any ? std::ptrdiff_t{-1} : static_cast<std::ptrdiff_t>(state);

    ImGui::SetItemTooltip("Then click the state it goes to (Esc: none)");

    if (id != 0 && !any && state < m_asset.states.size())
    {
      if (ImGui::MenuItem("Set as Starting State", nullptr, false, state != 0))
      {
        std::rotate(
            m_asset.states.begin(),
            m_asset.states.begin() + static_cast<std::ptrdiff_t>(state),
            m_asset.states.begin() + static_cast<std::ptrdiff_t>(state) + 1);
        m_board.select(boxOf(0));
      }

      if (ImGui::MenuItem("Delete State"))
      {
        const std::string name = m_asset.states[state].name;
        std::erase_if(m_asset.transitions,
                      [&name](const sfs::AnimatorTransition& transition) {
                        return transition.from == name || transition.to == name;
                      });
        m_asset.states.erase(m_asset.states.begin() +
                             static_cast<std::ptrdiff_t>(state));
        m_board.clearSelection();
        m_selectedTransition = kNone;
      }
    }

    ImGui::EndPopup();
  }

  if (ImGui::BeginPopup("board menu"))
  {
    if (ImGui::MenuItem("Add State"))
    {
      sfs::AnimatorState state;
      state.name = freeName(m_asset, "State");
      state.position = {m_menuAt.x, m_menuAt.y};
      m_asset.states.push_back(state);
      m_board.select(boxOf(m_asset.states.size() - 1));
    }

    if (ImGui::MenuItem("Frame All"))
    {
      m_board.clearSelection();
      m_board.frame();
    }

    ImGui::EndPopup();
  }

  // Delete: the selected arrow or states.
  if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete) &&
      !m_board.busy())
  {
    if (m_selectedTransition != kNone &&
        static_cast<std::size_t>(m_selectedTransition) <
            m_asset.transitions.size())
      m_asset.transitions.erase(m_asset.transitions.begin() +
                                m_selectedTransition);

    m_selectedTransition = kNone;
  }
}

void AnimatorGraphPanel::drawParameters(EditorContext& context)
{
  ImGui::SeparatorText("Parameters");
  const Shown on = shown(context);
  const sfs::Entity& rig = on.rig;
  sfs::AnimationSystem* animation = on.system;
  const bool preview = rig.isValid() && animation;

  for (std::size_t i = 0; i < m_asset.parameters.size(); ++i)
  {
    sfs::AnimatorParameter& parameter = m_asset.parameters[i];
    ImGui::PushID(static_cast<int>(i));
    const std::string before = parameter.name;
    const bool open = ImGui::TreeNodeEx(
        "##parameter", ImGuiTreeNodeFlags_AllowOverlap, "%s", before.c_str());

    // Its value on the previewed animator, set from here.
    if (preview)
    {
      const sfs::AnimationName id = sfs::animationName(parameter.name);
      float value = animation->parameter(rig, id);
      ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.45f);
      ImGui::SetNextItemWidth(-FLT_MIN);

      switch (parameter.type)
      {
      case sfs::AnimatorParameterType::Float:
        if (ImGui::DragFloat("##value", &value, 0.02f))
          animation->setParameter(rig, id, value);

        break;
      case sfs::AnimatorParameterType::Bool:
      {
        bool on = value > 0.5f;

        if (ImGui::Checkbox("##value", &on))
          animation->setParameter(rig, id, on ? 1.0f : 0.0f);

        break;
      }
      case sfs::AnimatorParameterType::Trigger:
        if (ImGui::SmallButton(value > 0.5f ? "Set" : "Trigger"))
          animation->setParameter(rig, id, 1.0f);

        break;
      }
    }

    if (open)
    {
      drawReflectedFields(context, "AnimatorParameter", &parameter);

      if (parameter.name != before)
        renameParameter(m_asset, before, parameter.name);

      if (ImGui::SmallButton("Remove Parameter"))
      {
        m_asset.parameters.erase(m_asset.parameters.begin() +
                                 static_cast<std::ptrdiff_t>(i));
        ImGui::TreePop();
        ImGui::PopID();
        break;
      }

      ImGui::TreePop();
    }

    ImGui::PopID();
  }

  if (ImGui::Button("Add Parameter"))
  {
    sfs::AnimatorParameter made;
    made.name = "parameter" + std::to_string(m_asset.parameters.size() + 1);
    m_asset.parameters.push_back(made);
  }
}

void AnimatorGraphPanel::drawPreview(EditorContext& context)
{
  ImGui::SeparatorText("Preview");

  if (context.playing)
  {
    ImGui::TextWrapped(shown(context).rig.isValid()
                           ? "Showing the selected character as the game "
                             "drives it."
                           : "Select a character using this controller in "
                             "the game to show it here.");
    return;
  }

  if (!ensurePreview(context))
  {
    ImGui::TextDisabled("No preview on this render backend");
    return;
  }

  const sfs::AssetRecord* shownModel = context.assets->find(m_previewModel);
  const std::string label =
      shownModel ? shownModel->path.stem().string() : std::string("(none)");
  widgets::propertyLabel("Model");
  ImGui::SetNextItemWidth(-FLT_MIN);

  if (ImGui::BeginCombo("##model", label.c_str()))
  {
    for (const sfs::AssetRecord& record : context.assets->records())
      if (record.kind == sfs::AssetKind::Model &&
          ImGui::Selectable(
              record.path.stem().string().c_str(), record.id == m_previewModel))
        previewModel(record.id);

    ImGui::EndCombo();
  }

  ImGui::SetItemTooltip("The model the preview plays this controller on");
  const float width = std::max(ImGui::GetContentRegionAvail().x, 32.0f);
  const glm::ivec2 pixels(
      static_cast<int>(width), static_cast<int>(width * 0.85f));
  m_previewScene->update(ImGui::GetIO().DeltaTime);
  frameModel();
  m_previewTarget->resize(pixels);

  if (!m_previewTarget->valid())
    return;

  m_backend.drawInto(*m_previewTarget,
                     *m_previewRenderer,
                     [this] { m_previewScene->render(); });
  const ImVec2 size(static_cast<float>(pixels.x), static_cast<float>(pixels.y));
  ImGui::Image(static_cast<ImTextureID>(m_previewTarget->imguiTexture()), size);

  // Drag to orbit, scroll to come closer.
  ImGui::SetCursorScreenPos(ImGui::GetItemRectMin());
  ImGui::InvisibleButton("##orbit", size);
  sfs::Camera& camera = m_previewScene->tryRenderSystem()->camera();

  if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
  {
    const ImVec2 delta = ImGui::GetIO().MouseDelta;
    camera.yaw -= delta.x * ORBIT_SPEED;
    camera.pitch = std::clamp(
        camera.pitch + delta.y * ORBIT_SPEED, -PITCH_LIMIT, PITCH_LIMIT);
  }

  if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0.0f)
    camera.distance *= std::pow(ZOOM_STEP, ImGui::GetIO().MouseWheel);

  ImGui::SetItemTooltip("Drag to turn round the model, scroll to zoom");
}

void AnimatorGraphPanel::drawSelection(EditorContext& context)
{
  const std::vector<board::BoxId>& selected = m_board.selection();

  if (selected.size() == 1 && selected.front() != ANY_BOX &&
      selected.front() - 1 < m_asset.states.size())
  {
    sfs::AnimatorState& state = m_asset.states[selected.front() - 1];
    ImGui::SeparatorText("State");
    const std::string before = state.name;
    drawReflectedFields(context, "AnimatorState", &state);

    if (state.name != before)
      renameState(m_asset, before, state.name);

    return;
  }

  if (m_selectedTransition != kNone &&
      static_cast<std::size_t>(m_selectedTransition) <
          m_asset.transitions.size())
  {
    sfs::AnimatorTransition& transition =
        m_asset.transitions[static_cast<std::size_t>(m_selectedTransition)];
    ImGui::SeparatorText("Transition");
    ImGui::TextDisabled(
        "%s -> %s",
        transition.from.empty() ? "Any State" : transition.from.c_str(),
        transition.to.c_str());
    drawReflectedFields(context, "AnimatorTransition", &transition);

    if (ImGui::Button("Delete Transition"))
    {
      m_asset.transitions.erase(m_asset.transitions.begin() +
                                m_selectedTransition);
      m_selectedTransition = kNone;
    }

    return;
  }

  ImGui::TextDisabled("Select a state or an arrow to edit it.");
  ImGui::TextDisabled("Right-click: add a state, or make a transition.");
}

void AnimatorGraphPanel::drawSidebar(EditorContext& context)
{
  drawPreview(context);
  drawSelection(context);
  drawParameters(context);
}

bool AnimatorGraphPanel::ensurePreview(EditorContext& context)
{
  if (m_previewScene)
    return true;

  if (m_previewFailed || !context.assets)
    return false;

  m_previewRenderer = m_backend.createRenderer(1024);
  m_previewTarget = m_backend.createRenderTarget();
  const sfs::SceneBackends* editor = m_backend.sceneBackends();

  if (m_previewRenderer && m_previewTarget && editor)
  {
    m_previewBackends = std::make_unique<sfs::SceneBackends>(
        sfs::SceneBackends{.assetStore = editor->assetStore,
                           .renderer = m_previewRenderer.get(),
                           .workers = editor->workers});
    m_previewScenes = std::make_unique<sfs::SceneManager>();
    m_previewScenes->setSceneBackends(m_previewBackends.get());
    m_previewScene = m_previewScenes->createScene<EditorScene>();
  }

  sfs::RenderSystem* render =
      m_previewScene ? m_previewScene->tryRenderSystem() : nullptr;

  if (!render)
  {
    LOG_WARN("Animator graph: this render backend can't draw a preview");
    m_previewFailed = true;
    m_previewScene = nullptr;
    m_previewScenes.reset();
    m_previewRenderer.reset();
    m_previewTarget.reset();
    return false;
  }

  // The model alone on a grid, played as a game plays it: nothing here is
  // saved, so its joints can move.
  m_previewScene->clear(true);
  m_previewScene->showOnGrid();
  render->setFollowSceneCamera(false);
  m_previewScene->getSystem<sfs::AnimationSystem>().setLive(true);
  previewModel(modelToPreview(context));
  return true;
}

void AnimatorGraphPanel::frameModel()
{
  if (!m_previewFraming || !m_previewRig.isValid())
    return;

  sfs::RenderSystem* render = m_previewScene->tryRenderSystem();
  sfs::Aabb bounds;

  for (const sfs::Entity& part : sfs::hierarchy::descendants(m_previewRig))
    if (const auto box = sfs::entityBounds(part, render->meshes(), render))
      bounds.expand(*box);

  // Its meshes aren't drawn yet: tried again next frame.
  if (bounds.empty())
    return;

  sfs::Camera& camera = render->camera();
  camera.target = bounds.center();
  camera.distance =
      std::max(glm::length(bounds.max - bounds.min), 0.5f) * FRAME_DISTANCE;
  camera.yaw = FRAME_YAW;
  camera.pitch = FRAME_PITCH;
  m_previewFraming = false;
}

sfs::AssetId AnimatorGraphPanel::modelToPreview(EditorContext& context) const
{
  // A character in the scene that plays it: its model.
  if (context.scene)
    for (const sfs::Entity& entity :
         context.scene->query<sfs::AnimatorComponent>())
    {
      const auto* animator =
          entity.getComponent<const sfs::AnimatorComponent>();

      if (animator->controller.asset() == m_controller)
        if (const std::optional<sfs::AssetId> model =
                sfs::AssetId::parseReference(animator->source))
          return *model;
    }

  // Or the model with most of the clips its states play.
  std::vector<std::string> wanted;

  for (const sfs::AnimatorState& state : m_asset.states)
  {
    if (!state.clip.empty())
      wanted.push_back(state.clip);

    for (const sfs::BlendPoint& point : state.blend)
      wanted.push_back(point.clip);
  }

  sfs::AssetId best;
  std::size_t bestFound = 0;
  sfs::AssetStore& store = m_previewBackends->assetStore;

  for (const sfs::AssetRecord& record : context.assets->records())
  {
    if (record.kind != sfs::AssetKind::Model)
      continue;

    const sfs::ModelData* model = store.model(record.id);

    if (!model || !model->animations || model->animations->clips.empty())
      continue;

    std::size_t found = 1; // any model with clips beats none

    for (const std::string& clip : wanted)
      found += std::any_of(model->animations->clips.begin(),
                           model->animations->clips.end(),
                           [&clip](const sfs::AnimationClip& has)
                           { return has.name == clip; })
                   ? 1
                   : 0;

    if (found > bestFound)
    {
      best = record.id;
      bestFound = found;
    }

    if (found == wanted.size() + 1)
      break;
  }

  return best;
}

void AnimatorGraphPanel::previewModel(const sfs::AssetId& model)
{
  if (m_previewRig.isValid())
    m_previewScene->destroyBranch(m_previewRig);

  m_previewRig = {};
  m_previewModel = model;

  if (!model.valid())
    return;

  const std::string prefab = "asset:" + model.toString();
  m_previewRig =
      m_previewScene->serializer().instantiate(prefab, *m_previewScene);
  m_previewScene->flushEntities();

  if (!m_previewRig.isValid())
    return;

  sfs::AnimatorComponent animator;
  animator.source = prefab;
  animator.controller.setAsset(m_controller);

  if (auto* has = m_previewRig.getComponent<sfs::AnimatorComponent>())
    *has = animator;
  else
    m_previewRig.addComponent<sfs::AnimatorComponent>(animator);

  m_previewFraming = true;
}

void AnimatorGraphPanel::saveChanges(EditorContext& context)
{
  if (m_board.busy())
    return; // a drag: saved once it's let go

  const sfs::reflect::TypeInfo* type = controllerType();
  const sfs::AssetRecord* record =
      context.assets ? context.assets->find(m_controller) : nullptr;

  if (!type || !record)
    return;

  const sfs::SceneSerializer serializer(sfs::reflect::types(), nullptr);
  nlohmann::json fields = serializer.saveObject(*type, &m_asset);

  if (fields == m_saved ||
      !scriptableObjectFiles::write(
          *context.assets, *record, "AnimatorController", fields))
    return;

  m_saved = std::move(fields);
  context.assets->noteWritten(m_controller);

  if (context.scriptableObjects)
    context.scriptableObjects->forget(m_controller);
}

AnimatorGraphPanel::Shown AnimatorGraphPanel::shown(EditorContext& context)
{
  if (!context.playing)
    return m_previewScene && m_previewRig.isValid()
               ? Shown{m_previewRig,
                       &m_previewScene->getSystem<sfs::AnimationSystem>()}
               : Shown{};

  const sfs::Entity selected = context.selection;
  sfs::AnimationSystem* system =
      context.scene ? context.scene->tryGetSystem<sfs::AnimationSystem>()
                    : nullptr;

  if (!selected.isValid() || !system)
    return {};

  const auto uses = [this](const sfs::Entity& entity)
  {
    const auto* animator = entity.getComponent<const sfs::AnimatorComponent>();
    return animator && animator->controller.asset() == m_controller;
  };

  if (uses(selected))
    return {selected, system};

  // A character's root: its model's animator below it.
  const sfs::Entity below =
      sfs::hierarchy::findDescendant<sfs::AnimatorComponent>(selected);
  return below.isValid() && uses(below) ? Shown{below, system} : Shown{};
}

std::ptrdiff_t AnimatorGraphPanel::stateNamed(const std::string& name) const
{
  for (std::size_t i = 0; i < m_asset.states.size(); ++i)
    if (m_asset.states[i].name == name)
      return static_cast<std::ptrdiff_t>(i);

  return -1;
}
