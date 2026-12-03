#include "widgets/widgets.h"

#include "widgets/theme.h"

#include <imgui.h>
#include <imgui_internal.h> // dock nodes' tab bars

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <string>
#include <utility>

namespace widgets
{

namespace
{
bool clamped(bool changed, float* values, int count)
{
  if (changed)
    for (int i = 0; i < count; ++i)
      values[i] = std::clamp(values[i], 0.0f, 1.0f);

  return changed;
}

// A property row's label (propertyLabel()), with a fold arrow before it when
// `fold` (a click on either opens or closes it: whether it's open is the
// result). Then the widget's place.
bool labelColumn(const char* label, float width, bool fold)
{
  const ImGuiStyle& style = ImGui::GetStyle();
  const float rowX = ImGui::GetCursorPosX();
  const float row = ImGui::GetContentRegionAvail().x;
  const float column = std::clamp(row * 0.4f, 80.0f, 220.0f);

  // The label, as ImGui shows one (up to any "##"), clipped to its column.
  const char* end = label;

  while (*end && !(end[0] == '#' && end[1] == '#'))
    ++end;

  ImGui::AlignTextToFramePadding();
  const ImVec2 start = ImGui::GetCursorScreenPos();
  const float room = column - style.ItemInnerSpacing.x;
  const float textWidth = ImGui::CalcTextSize(label, end).x;
  ImGui::PushClipRect(
      start, ImVec2(start.x + room, start.y + ImGui::GetFrameHeight()), true);

  bool open = false;

  if (fold)
    open = ImGui::TreeNodeEx(label,
                             ImGuiTreeNodeFlags_NoTreePushOnOpen,
                             "%.*s",
                             static_cast<int>(end - label),
                             label);
  else
    ImGui::TextUnformatted(label, end);

  ImGui::PopClipRect();

  if (textWidth > room && ImGui::IsItemHovered())
    ImGui::SetTooltip("%.*s", static_cast<int>(end - label), label);

  // Then the widget: filling the rest, or flush right.
  ImGui::SameLine(0.0f, 0.0f);

  if (width > 0.0f)
  {
    ImGui::SetCursorPosX(std::max(rowX + row - width, rowX + column));
    ImGui::SetNextItemWidth(width);
  }
  else
  {
    ImGui::SetCursorPosX(rowX + column);
    ImGui::SetNextItemWidth(-FLT_MIN);
  }

  return open;
}
} // namespace

void propertyLabel(const char* label, float width)
{
  labelColumn(label, width, false);
}

bool propertyFoldLabel(const char* label, float width)
{
  return labelColumn(label, width, true);
}

bool propertyCheckbox(const char* label, bool* value)
{
  propertyLabel(label, ImGui::GetFrameHeight());
  return ImGui::Checkbox("##value", value);
}

bool colorEdit3(const char* label, float* rgb)
{
  return clamped(ImGui::ColorEdit3(label, rgb), rgb, 3);
}

bool colorEdit4(const char* label, float* rgba)
{
  return clamped(ImGui::ColorEdit4(label, rgba), rgba, 4);
}

namespace
{
// ImGui asks to grow the buffer as the text outgrows it.
int resizeCallback(ImGuiInputTextCallbackData* data)
{
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
  {
    auto* value = static_cast<std::string*>(data->UserData);
    value->resize(static_cast<std::size_t>(data->BufTextLen));
    data->Buf = value->data();
  }

  return 0;
}
} // namespace

bool inputText(const char* label, std::string& value, int flags)
{
  return ImGui::InputText(label,
                          value.data(),
                          value.capacity() + 1,
                          flags | ImGuiInputTextFlags_CallbackResize,
                          resizeCallback,
                          &value);
}

bool inputTextOnCommit(const char* label, std::string& value, int flags)
{
  // What's been typed in the one field being typed in, kept from frame to
  // frame while it's active: every other field shows its value.
  static ImGuiID typingIn = 0;
  static std::string typed;
  const bool typing = typingIn != 0 && typingIn == ImGui::GetID(label);
  std::string shown = typing ? typed : value;
  inputText(label, shown, flags);
  const ImGuiID id = ImGui::GetItemID();

  if (ImGui::IsItemActive())
  {
    typingIn = id;
    typed = shown;
    return false;
  }

  if (typingIn == id)
    typingIn = 0;

  if (!ImGui::IsItemDeactivatedAfterEdit() || shown == value)
    return false;

  value = std::move(shown);
  return true;
}

namespace
{
// A square icon button a frame high, drawn like the hierarchy's: the icon in
// faint ink, accent on hover over a soft circle; `lit`, accent always.
template <typename Draw>
bool iconButton(const char* id, Draw&& drawIcon, bool lit = false)
{
  const float side = ImGui::GetFrameHeight();
  const bool clicked = ImGui::InvisibleButton(id, ImVec2(side, side));
  const bool hovered = ImGui::IsItemHovered() || lit;
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 centre(min.x + side * 0.5f, min.y + side * 0.5f);
  ImDrawList* draw = ImGui::GetWindowDrawList();

  if (hovered)
    draw->AddCircleFilled(centre, side * 0.4f, theme::kAccentSoft);

  drawIcon(
      draw,
      centre,
      side * 0.8f,
      hovered ? theme::kAccent : ImGui::GetColorU32(ImGuiCol_TextDisabled));
  return clicked;
}
} // namespace

void drawTarget(ImDrawList* draw, ImVec2 centre, float size, ImU32 color)
{
  draw->AddCircle(centre, size * 0.28f, color, 0, 1.5f);

  for (const ImVec2 direction :
       {ImVec2(1, 0), ImVec2(-1, 0), ImVec2(0, 1), ImVec2(0, -1)})
    draw->AddLine(ImVec2(centre.x + direction.x * size * 0.18f,
                         centre.y + direction.y * size * 0.18f),
                  ImVec2(centre.x + direction.x * size * 0.45f,
                         centre.y + direction.y * size * 0.45f),
                  color,
                  1.5f);
}

void drawPencil(ImDrawList* draw, ImVec2 centre, float size, ImU32 color)
{
  // Lying from its tip at bottom-left to its end at top-right.
  const float reach = size * 0.32f, half = size * 0.08f;
  const auto along = [&](float t, float across)
  {
    const float d = -reach + 2.0f * reach * t; // tip (t = 0) to end (t = 1)
    return ImVec2(centre.x + d - across, centre.y - d - across);
  };
  draw->AddQuadFilled(along(0.32f, half),
                      along(1.0f, half),
                      along(1.0f, -half),
                      along(0.32f, -half),
                      color);
  draw->AddTriangleFilled(
      along(0.32f, half), along(0.32f, -half), along(0.0f, 0.0f), color);
}

void drawEyedropper(ImDrawList* draw, ImVec2 centre, float size, ImU32 color)
{
  // A dropper lying from its tip at bottom-left to its bulb at top-right.
  const float reach = size * 0.34f;
  const ImVec2 tip(centre.x - reach, centre.y + reach);
  const ImVec2 neck(centre.x + reach * 0.25f, centre.y - reach * 0.25f);
  const ImVec2 bulb(centre.x + reach * 0.62f, centre.y - reach * 0.62f);
  draw->AddLine(tip, neck, color, 2.0f);
  draw->AddLine(ImVec2(neck.x - size * 0.13f, neck.y - size * 0.13f),
                ImVec2(neck.x + size * 0.13f, neck.y + size * 0.13f),
                color,
                1.5f);
  draw->AddCircleFilled(bulb, size * 0.14f, color);
}

bool editButton(const char* id) { return iconButton(id, drawPencil); }

bool eyedropperButton(const char* id, bool armed)
{
  return iconButton(id, drawEyedropper, armed);
}

bool targetButton(const char* id) { return iconButton(id, drawTarget); }

bool searchInput(const char* id,
                 std::string& value,
                 const char* hint,
                 float width)
{
  ImGui::PushID(id);
  // The clear button sits on top of the box, so the box lets it take clicks.
  ImGui::SetNextItemAllowOverlap();
  ImGui::SetNextItemWidth(width);
  bool changed =
      inputText("##search", value, ImGuiInputTextFlags_EscapeClearsAll);
  const bool active = ImGui::IsItemActive();
  const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
  const ImGuiStyle& style = ImGui::GetStyle();
  ImDrawList* draw = ImGui::GetWindowDrawList();

  if (value.empty() && !active)
    draw->AddText(
        ImVec2(min.x + style.FramePadding.x, min.y + style.FramePadding.y),
        ImGui::GetColorU32(ImGuiCol_TextDisabled),
        hint);

  if (!value.empty())
  {
    const float size = max.y - min.y;
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(max.x - size, min.y));

    if (ImGui::InvisibleButton("clear", ImVec2(size, size)))
    {
      value.clear();
      changed = true;
    }

    const bool hovered = ImGui::IsItemHovered();
    ImGui::SetItemTooltip("Clear");
    ImGui::SetCursorScreenPos(cursor);

    const ImVec2 centre(max.x - size * 0.5f, min.y + size * 0.5f);

    if (hovered)
      draw->AddCircleFilled(
          centre, size * 0.32f, ImGui::GetColorU32(ImGuiCol_ButtonHovered));

    const float arm = size * 0.14f;
    const ImU32 color =
        ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    draw->AddLine(ImVec2(centre.x - arm, centre.y - arm),
                  ImVec2(centre.x + arm, centre.y + arm),
                  color,
                  1.5f);
    draw->AddLine(ImVec2(centre.x - arm, centre.y + arm),
                  ImVec2(centre.x + arm, centre.y - arm),
                  color,
                  1.5f);
  }

  ImGui::PopID();
  return changed;
}

void trackFocus(bool& owns)
{
  const ImGuiWindow* focused = ImGui::GetCurrentContext()->NavWindow;

  if (!focused ||
      (focused->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_ChildMenu |
                         ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_Tooltip)))
    return;

  // RootWindow stops at a docked window (RootWindowDockTree would be the dock
  // host every docked panel shares).
  owns = focused->RootWindow == ImGui::GetCurrentWindow()->RootWindow;
}

bool itemReleasedWithoutDrag(ImGuiMouseButton button)
{
  if (!ImGui::IsMouseReleased(button) ||
      ImGui::IsMouseDragPastThreshold(button) ||
      !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
    return false;

  // Pressed on it too.
  const ImVec2 pressed = ImGui::GetIO().MouseClickedPos[button];
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  return pressed.x >= min.x && pressed.y >= min.y && pressed.x < max.x &&
         pressed.y < max.y;
}

float splitter(const char* id, ImVec2 size)
{
  ImGui::InvisibleButton(id, size);
  const bool sideways = size.y > size.x;

  if (ImGui::IsItemHovered() || ImGui::IsItemActive())
    ImGui::SetMouseCursor(sideways ? ImGuiMouseCursor_ResizeEW
                                   : ImGuiMouseCursor_ResizeNS);

  if (!ImGui::IsItemActive())
    return 0.0f;

  const ImVec2 delta = ImGui::GetIO().MouseDelta;
  return sideways ? delta.x : delta.y;
}

std::string shownTab(const char* window)
{
  const ImGuiWindow* found = ImGui::FindWindowByName(window);
  const ImGuiDockNode* node = found ? found->DockNode : nullptr;

  if (!node || !node->TabBar)
    return {};

  for (const ImGuiWindow* tab : node->Windows)
    if (tab->TabId == node->TabBar->SelectedTabId)
      return tab->Name;

  return {};
}

void showTab(const std::string& window)
{
  ImGuiWindow* found = ImGui::FindWindowByName(window.c_str());

  if (found && found->DockNode && found->DockNode->TabBar)
    found->DockNode->TabBar->NextSelectedTabId = found->TabId;
}

bool progress(const char* label, float fraction, bool stoppable)
{
  constexpr float BAR_WIDTH = 140.0f;
  const float height = ImGui::GetTextLineHeight();
  ImGui::TextUnformatted(label);
  ImGui::SameLine();
  // A negative fraction sweeps (ImGui's "busy" bar) while the amount is
  // unknown.
  const float shown =
      fraction < 0.0f ? -static_cast<float>(ImGui::GetTime()) : fraction;
  ImGui::PushStyleColor(
      ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(theme::kAccent));
  ImGui::ProgressBar(shown, ImVec2(BAR_WIDTH, height), "");
  ImGui::PopStyleColor();

  if (!stoppable)
    return false;

  // An x in the bar's right end stops it.
  const ImVec2 barMin = ImGui::GetItemRectMin();
  const ImVec2 barMax = ImGui::GetItemRectMax();
  const float side = barMax.y - barMin.y;
  const ImVec2 at(barMax.x - side, barMin.y);
  const ImVec2 after = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(at);
  ImGui::PushID(label);
  const bool stop = ImGui::InvisibleButton("stop", ImVec2(side, side));
  const bool hovered = ImGui::IsItemHovered();
  ImGui::SetItemTooltip("Stop");
  ImGui::PopID();
  ImGui::SetCursorScreenPos(after);

  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 middle(at.x + side * 0.5f, at.y + side * 0.5f);

  if (hovered)
    draw->AddCircleFilled(
        middle, side * 0.5f, ImGui::GetColorU32(ImGuiCol_ButtonHovered));

  const float arm = side * 0.2f;
  const ImU32 colour =
      ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled);
  draw->AddLine(ImVec2(middle.x - arm, middle.y - arm),
                ImVec2(middle.x + arm, middle.y + arm),
                colour,
                1.5f);
  draw->AddLine(ImVec2(middle.x - arm, middle.y + arm),
                ImVec2(middle.x + arm, middle.y - arm),
                colour,
                1.5f);
  return stop;
}

} // namespace widgets
