#include "panels/inspectorPanel.h"

#include "assets/assetDrop.h"
#include "assets/materialFiles.h"
#include "assets/scriptableObjectFiles.h"
#include "editorContext.h"
#include "engine/core/animation/animation.h"
#include "engine/core/animation/animatorController.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/components/boxCollider2D.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/scriptComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/spriteComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/enumSet.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/emissionLights.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/util/atomicFile.h"
#include "engine/core/util/string.h"
#include "engine/runtime/animation/animationSystem.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/assetStore/modelImporter.h"
#include "engine/runtime/assetStore/textureImporter.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/space2D.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/scripting/scriptRegistry.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "engine/runtime/serialization/unresolvedComponents.h"
#include "engine/runtime/systems/colliderFit.h"
#include "panels/inspectable.h"
#include "panels/reflectedFields.h"
#include "platform/shell.h"
#include "scene/editorScene.h"
#include "scene/entityLabel.h"
#include "scene/fieldEdits.h"
#include "scene/parts.h"
#include "scene/prefabs.h"
#include "scene/references.h"
#include "scene/unusedOverrides.h"
#include "scripting/scriptFiles.h"
#include "widgets/lookWidgets.h"
#include "widgets/theme.h"
#include "widgets/widgets.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/gtc/quaternion.hpp>
#include <glm/glm/trigonometric.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

using sfs::reflect::FieldInfo;
using sfs::reflect::FieldKind;
using sfs::reflect::TypeInfo;

// What a list item's handle carries while it's dragged (ListDrag).
constexpr const char* LIST_ITEM_PAYLOAD = "SFS_LIST_ITEM";

// A list item being dragged by its handle: its list (the list's ImGui id) and
// its index.
struct ListDrag
{
  ImGuiID list = 0;
  std::size_t item = 0;
};

// A [[sfs::script]] string: pick one of the game object scripts.
// What can be done with a script from its field: open it in the code panel,
// or show it in the Assets panel.
struct ScriptActions
{
  std::function<void(const std::string& script)> edit;
  std::function<void(const std::string& script)> reveal;
};

// What an entity reference slot needs beyond its value: the entity and the
// component holding it, the editor (to select a target, and whether a
// prefab's content is edited on its own), and its picker's search. For a
// relationship's target, `relation` is set, `type` is the relationship's and
// `others` the rest of a multi-selection, set with it.
struct RefSlot
{
  EditorContext& context;
  sfs::Entity holder;
  const TypeInfo& type;
  EntityPickerSearch& search;
  bool relation = false;
  std::span<const sfs::Entity> others = {};
};

// How an entity slot is drawn: with an "x" that clears it (a list's rows have
// their own), several selected objects' differing values as "Mixed", read-only
// (Play: its target can still be selected), its picker opened at once, and
// as one being made (a relationship being added: its "x" drops it).
struct SlotLook
{
  bool clear = true;
  bool mixed = false;
  bool readOnly = false;
  bool openPicker = false;
  bool pending = false;
  /** A relationship's saved target that didn't resolve, shown as missing. */
  const std::string* missing = nullptr;
};

// What a slot was given this frame: an entity, or none ("x").
struct SlotChoice
{
  sfs::Entity target;
  bool cleared = false;
};

// What a material slot's icons do with its material asset: edit it (a graph
// in the node editor; a standard one in the Inspector) and find it in the
// Assets panel.
struct MaterialActions
{
  std::function<void(const sfs::AssetRecord& material)> edit;
  std::function<void(const sfs::AssetRecord& material)> reveal;
};

/** What drawing a field's widget needs besides the field and its object. */
struct FieldDraw
{
  /** The mesh library a mesh field picks from; may be null. */
  sfs::MeshLibrary* meshes = nullptr;
  /** The project's catalogue, which assets are dropped from; may be null. */
  const sfs::AssetDatabase* assets = nullptr;
  /** The scriptable objects AssetRef fields pick from; may be null. */
  sfs::ScriptableObjects* scriptableObjects = nullptr;
  /** Where edits are recorded; null: not recorded. */
  EditorHistory* history = nullptr;
  /** What a script field's icons do; may be null. */
  const ScriptActions* scriptActions = nullptr;
  /** What a material field's icons do; may be null. */
  const MaterialActions* materialActions = nullptr;
  /**
   * What an Entity or EntityList field's slot needs; null where there are
   * none (only components have them).
   */
  const RefSlot* refs = nullptr;
  /**
   * A prefab instance's overrides of these fields, by path ("top",
   * "top/angle"; prefabs::overridesOf()); null if none.
   */
  const std::set<std::string>* overridden = nullptr;
  /** Reverts one overridden path to the prefab's. */
  std::function<void(const std::string& path)> revert;
};

void fieldWidget(const FieldInfo& field,
                 void* object,
                 const FieldDraw& draw,
                 const std::string& path,
                 bool labelled = true);

// Whose a component's entity reference fields are: the entity, the
// component's type, and whether the scene is a prefab's content (a prefab's
// tab).
struct RefHolder
{
  sfs::Entity entity;
  const TypeInfo* type = nullptr;
  bool prefabContent = false;
};

// What the Inspector's widgets draw on besides the object: the meshes in the
// scene a collider is fitted to (or, in a 2D game, the sprites), and the
// project's catalogue and scriptable objects.
struct MeshScene
{
  const sfs::MeshLibrary* meshes = nullptr;
  sfs::AssetDatabase* assets = nullptr; // where Extract writes materials
  const sfs::RenderSystem* render = nullptr;
  sfs::AssetStore* store = nullptr;          // sprites' images
  sfs::AnimationSystem* animation = nullptr; // animators' previews
  sfs::ScriptableObjects* scriptableObjects =
      nullptr;                // what AssetRef fields pick from
  bool prefabContent = false; // a prefab's content, edited in its own tab
};

// What an Add button lists: components, tags, or relationship types.
enum class AddKind
{
  Component,
  Tag,
  Relationship,
};

// What a relationship row is of: a relationship the entity has, one being
// added (no target yet), or one kept from its file because its target
// didn't resolve (sfs::UnresolvedComponents).
enum class RowKind
{
  Has,
  Fresh,
  Kept,
};

void meshField(const FieldInfo& field,
               void* object,
               sfs::MeshLibrary* meshes,
               EditorHistory* history,
               const sfs::AssetDatabase* assets)
{
  sfs::MeshHandle& mesh = field.in<sfs::MeshHandle>(object);
  std::string current = meshes && mesh.valid()
                            ? meshes->label(meshes->nameOf(mesh))
                            : std::string();

  // A stand-in: usually a mesh the game module provides, before it's built.
  if (meshes && meshes->isMissing(mesh))
    current += " (missing)";

  const char* preview =
      mesh.valid() ? (current.empty() ? "(unnamed)" : current.c_str()) : "None";

  const auto choose = [&](sfs::MeshHandle chosen)
  {
    if (history)
      history->change([&] { mesh = chosen; });
    else
      mesh = chosen;
  };

  if (ImGui::BeginCombo("##value", preview))
  {
    if (ImGui::Selectable("None", !mesh.valid()))
      choose({});

    if (meshes)
    {
      for (const auto& [handle, name] : meshes->named())
        if (ImGui::Selectable(meshes->label(name).c_str(), handle == mesh))
          choose(handle);

      // Meshes that load when picked (model assets).
      const auto available = meshes->available();

      if (!available.empty())
        ImGui::SeparatorText("Assets");

      for (const auto& [name, label] : available)
      {
        ImGui::PushID(name.c_str());

        if (ImGui::Selectable(label.c_str()))
          if (const sfs::MeshHandle loaded = meshes->resolve(name);
              loaded.valid())
            choose(loaded);

        ImGui::PopID();
      }
    }

    ImGui::EndCombo();
  }

  // Or a model dropped from the Assets panel: the whole model.
  if (meshes && assets && ImGui::BeginDragDropTarget())
  {
    const sfs::AssetRecord* dragged =
        assetDrop::draggedAsset(ImGui::GetDragDropPayload(), *assets);

    if (dragged && dragged->kind == sfs::AssetKind::Model &&
        ImGui::AcceptDragDropPayload(assetDrop::kAssetPayload))
      if (const sfs::MeshHandle loaded =
              meshes->resolve("asset:" + dragged->id.toString());
          loaded.valid())
        choose(loaded);

    ImGui::EndDragDropTarget();
  }
}

// A [[sfs::texture]] string: pick one of the project's textures (or none:
// the mesh's own).
void textureField(const FieldInfo& field,
                  void* object,
                  sfs::MeshLibrary* meshes,
                  EditorHistory* history)
{
  std::string& texture = field.in<std::string>(object);
  const std::string current = texture.empty() ? "None"
                              : meshes        ? meshes->label(texture)
                                              : texture;

  if (!ImGui::BeginCombo("##value", current.c_str()))
    return;

  const auto choose = [&](const std::string& chosen)
  {
    if (history)
      history->change([&] { texture = chosen; });
    else
      texture = chosen;
  };

  if (ImGui::Selectable("None", texture.empty()))
    choose({});

  if (meshes)
    for (const auto& [name, label] : meshes->availableTextures())
    {
      ImGui::PushID(name.c_str());

      if (ImGui::Selectable(label.c_str(), name == texture))
        choose(name);

      ImGui::PopID();
    }

  ImGui::EndCombo();
}

void scriptField(const FieldInfo& field,
                 void* object,
                 EditorHistory* history,
                 const ScriptActions* actions)
{
  std::string& script = field.in<std::string>(object);
  const char* preview = script.empty() ? "None" : script.c_str();

  // The label, the picker, then (with a script picked) icons at the right
  // edge to edit it and find it: the picker leaves room for them.
  const ImGuiStyle& style = ImGui::GetStyle();
  const bool icons = actions && !script.empty();
  const float iconsWidth =
      icons ? 2.0f * (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x)
            : 0.0f;
  ImGui::SetNextItemWidth(std::max(
      ImGui::GetContentRegionAvail().x - iconsWidth, ImGui::GetFrameHeight()));
  const bool picking = ImGui::BeginCombo("##script", preview);
  const std::string picked =
      script; // what the icons act on, before any pick below
  const auto iconsAfter = [&]
  {
    if (icons)
    {
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

      if (widgets::editButton("edit"))
        actions->edit(picked);

      ImGui::SetItemTooltip("Edit %s", picked.c_str());
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

      if (widgets::targetButton("reveal"))
        actions->reveal(picked);

      ImGui::SetItemTooltip("Show %s in the Assets panel", picked.c_str());
    }
  };

  if (!picking)
  {
    iconsAfter();
    return;
  }

  const auto choose = [&](const std::string& chosen)
  {
    if (history)
      history->change([&] { script = chosen; });
    else
      script = chosen;
  };

  if (ImGui::Selectable("None", script.empty()))
    choose({});

  for (const sfs::ScriptType& type : sfs::scripts().types())
    if (type.kind == sfs::ScriptType::Kind::GameObject &&
        ImGui::Selectable(type.key.c_str(), type.key == script))
      choose(type.key);

  ImGui::EndCombo();
  iconsAfter();
}

// A pick of the project's scriptable objects of `type` (or none), from the
// catalogue and its scriptable objects (either may be null: nothing to pick).
// True when one's picked. Drawn every frame for every reference, so the list
// is only made while the combo is open or something's dragged over it.
bool assetRefCombo(const char* label,
                   const std::string& type,
                   sfs::AssetRefBase& asset,
                   const sfs::AssetDatabase* catalogue,
                   sfs::ScriptableObjects* scriptableObjects)
{
  std::string preview = "None";

  if (!asset.empty())
  {
    const sfs::AssetRecord* record =
        catalogue ? catalogue->find(asset.asset()) : nullptr;
    preview = record && record->kind == sfs::AssetKind::ScriptableObject
                  ? record->path.stem().string()
                  : "Missing";
  }

  bool picked = false;

  if (ImGui::BeginCombo(label, preview.c_str()))
  {
    if (ImGui::Selectable("None", asset.empty()))
    {
      asset.setAsset({});
      picked = true;
    }

    const std::vector<sfs::ScriptableObjects::Entry> entries =
        scriptableObjects ? scriptableObjects->list(type)
                          : std::vector<sfs::ScriptableObjects::Entry>();

    for (std::size_t i = 0; i < entries.size(); ++i)
    {
      ImGui::PushID(static_cast<int>(i));

      if (ImGui::Selectable(
              entries[i].name.c_str(), entries[i].asset == asset.asset()))
      {
        asset.setAsset(entries[i].asset);
        picked = true;
      }

      ImGui::PopID();
    }

    if (entries.empty())
      ImGui::TextDisabled(
          "No %s assets yet (Assets: New Scriptable Object)", type.c_str());

    ImGui::EndCombo();
  }

  // Or dropped from the Assets panel: one of this type.
  if (catalogue && scriptableObjects && ImGui::BeginDragDropTarget())
  {
    if (const sfs::AssetRecord* dragged =
            assetDrop::draggedAsset(ImGui::GetDragDropPayload(), *catalogue))
    {
      const std::vector<sfs::ScriptableObjects::Entry> entries =
          scriptableObjects->list(type);
      const bool fits =
          std::any_of(entries.begin(),
                      entries.end(),
                      [&](const auto& e) { return e.asset == dragged->id; });

      if (fits && ImGui::AcceptDragDropPayload(assetDrop::kAssetPayload))
      {
        asset.setAsset(dragged->id);
        picked = true;
      }
    }

    ImGui::EndDragDropTarget();
  }

  return picked;
}

// A PrefabRef: a pick of the project's prefabs and models (or none), or one
// dropped from the Assets panel. True when one's picked. The choices are made
// again only when the catalogue changes, so an open picker costs nothing
// more a frame.
bool prefabCombo(const char* label,
                 sfs::PrefabRef& prefab,
                 const sfs::AssetDatabase* catalogue)
{
  bool picked = false;
  const std::string preview = fieldEdits::prefabPreview(prefab, catalogue);

  if (ImGui::BeginCombo(label, preview.c_str()))
  {
    if (ImGui::Selectable("None", prefab.empty()))
    {
      prefab.setAsset({});
      picked = true;
    }

    static std::vector<const sfs::AssetRecord*> choices;
    static const sfs::AssetDatabase* chosenFrom = nullptr;
    static uint64_t chosenAt = 0;

    if (!catalogue)
    {
      choices.clear();
      chosenFrom = nullptr;
    }
    else if (catalogue != chosenFrom || catalogue->version() != chosenAt)
    {
      fieldEdits::prefabChoices(*catalogue, choices);
      chosenFrom = catalogue;
      chosenAt = catalogue->version();
    }

    sfs::AssetKind group = sfs::AssetKind::Other;

    for (const sfs::AssetRecord* record : choices)
    {
      if (record->kind != group)
      {
        group = record->kind;
        ImGui::SeparatorText(group == sfs::AssetKind::Prefab ? "Prefabs"
                                                             : "Models");
      }

      ImGui::PushID(record);

      if (ImGui::Selectable(record->path.stem().string().c_str(),
                            record->id == prefab.asset()))
      {
        prefab.setAsset(record->id);
        picked = true;
      }

      ImGui::SetItemTooltip("%s", record->path.generic_string().c_str());
      ImGui::PopID();
    }

    if (choices.empty())
      ImGui::TextDisabled("No prefabs or models in the project yet");

    ImGui::EndCombo();
  }

  // Or dropped from the Assets panel: a prefab or a model.
  if (catalogue && ImGui::BeginDragDropTarget())
  {
    const sfs::AssetRecord* dragged =
        assetDrop::draggedAsset(ImGui::GetDragDropPayload(), *catalogue);

    if (dragged && sfs::isPrefabKind(dragged->kind) &&
        ImGui::AcceptDragDropPayload(assetDrop::kAssetPayload))
    {
      prefab.setAsset(dragged->id);
      picked = true;
    }

    ImGui::EndDragDropTarget();
  }

  return picked;
}

/**
 * The handle at the start of a list item's row: dragged onto another item's
 * row, it moves the item there; clicked, it opens the item's menu.
 *
 * @param list the list's ImGui id, so an item is only dropped in its own list
 * @param i the item
 * @param count how many items the list holds
 * @return the edit its menu chose this frame, if any
 */
std::optional<fieldEdits::ListEdit>
itemHandle(ImGuiID list, std::size_t i, std::size_t count)
{
  using fieldEdits::ListOp;
  std::optional<fieldEdits::ListEdit> edit;
  const float height = ImGui::GetFrameHeight();

  if (ImGui::Button(":", ImVec2(height * 0.6f, height)))
    ImGui::OpenPopup("item");

  ImGui::SetItemTooltip("Drag it to another row to move it, or click for more");

  if (ImGui::BeginDragDropSource())
  {
    const ListDrag drag{list, i};
    ImGui::SetDragDropPayload(LIST_ITEM_PAYLOAD, &drag, sizeof drag);
    ImGui::Text("Item %zu", i);
    ImGui::EndDragDropSource();
  }

  if (!ImGui::BeginPopup("item"))
    return edit;

  if (ImGui::MenuItem("Duplicate"))
    edit = fieldEdits::ListEdit{ListOp::Duplicate, i};

  if (ImGui::MenuItem("Insert Above"))
    edit = fieldEdits::ListEdit{ListOp::InsertAbove, i};

  if (ImGui::MenuItem("Move Up", nullptr, false, i > 0))
    edit = fieldEdits::ListEdit{ListOp::Move, i, i - 1};

  if (ImGui::MenuItem("Move Down", nullptr, false, i + 1 < count))
    edit = fieldEdits::ListEdit{ListOp::Move, i, i + 1};

  ImGui::Separator();

  if (ImGui::MenuItem("Remove"))
    edit = fieldEdits::ListEdit{ListOp::Remove, i};

  ImGui::EndPopup();
  return edit;
}

/**
 * Whether a list item's handle was dropped on the row just drawn (the last
 * item), from the same list.
 *
 * @param list the list's ImGui id
 * @param i the row's item
 * @return the move, if one was dropped here this frame
 */
std::optional<fieldEdits::ListEdit> itemDrop(ImGuiID list, std::size_t i)
{
  std::optional<fieldEdits::ListEdit> edit;

  if (!ImGui::BeginDragDropTarget())
    return edit;

  const ImGuiPayload* dragged = ImGui::GetDragDropPayload();
  ListDrag drag;

  if (dragged && dragged->IsDataType(LIST_ITEM_PAYLOAD) &&
      dragged->DataSize == sizeof drag)
  {
    std::memcpy(&drag, dragged->Data, sizeof drag);

    if (drag.list == list && drag.item != i &&
        ImGui::AcceptDragDropPayload(LIST_ITEM_PAYLOAD))
      edit = fieldEdits::ListEdit{fieldEdits::ListOp::Move, drag.item, i};
  }

  ImGui::EndDragDropTarget();
  return edit;
}

/**
 * A list's rows, as the Inspector edits a list field: the label on its first
 * row, then a row per item in its own ID scope (a handle to drag it to
 * another row or open its menu of Duplicate, Insert Above, Move Up, Move Down
 * and Remove; its widget; an "x" that takes it out), then a "+" row that
 * adds one at the end. A fixed list (a std::array) has its rows' widgets
 * alone: no handle, "x" or "+". A list of one-row items is clipped to what's
 * in view. Edits are made after every row is drawn.
 *
 * @param label the field's label
 * @param count how many items it holds
 * @param fixed its length and order never change (a std::array)
 * @param uniform every item is one row with nothing below it, so the rows can
 *        be clipped
 * @param item draws item i's widget in the room left for it (its width set
 *        for the next item)
 * @param below draws any rows below item i's (a struct item's fields)
 * @param edit makes a list edit, as one undo step
 */
template <typename Item, typename Below, typename Edit>
void listRows(const char* label,
              std::size_t count,
              bool fixed,
              bool uniform,
              Item&& item,
              Below&& below,
              Edit&& edit)
{
  const ImGuiID list = ImGui::GetID("list");
  const float button = ImGui::GetFrameHeight();
  const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
  std::optional<fieldEdits::ListEdit> pending;

  const auto row = [&](std::size_t i)
  {
    ImGui::PushID(static_cast<int>(i));
    widgets::propertyLabel(i == 0 ? label : "##item");
    const float right =
        ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::BeginGroup();

    if (fixed)
    {
      ImGui::SetNextItemWidth(std::max(right - ImGui::GetCursorPosX(), 1.0f));
      item(i);
      ImGui::EndGroup();
      below(i);
      ImGui::PopID();
      return;
    }

    if (const auto chosen = itemHandle(list, i, count))
      pending = chosen;

    ImGui::SameLine(0.0f, spacing);
    ImGui::SetNextItemWidth(
        std::max(right - button - spacing - ImGui::GetCursorPosX(), 1.0f));
    item(i);
    ImGui::SameLine(0.0f, spacing);
    ImGui::SetCursorPosX(std::max(right - button, ImGui::GetCursorPosX()));

    if (ImGui::Button("x", ImVec2(button, button)))
      pending = fieldEdits::ListEdit{fieldEdits::ListOp::Remove, i};

    ImGui::SetItemTooltip("Take it out of the list");
    ImGui::EndGroup();

    if (const auto dropped = itemDrop(list, i))
      pending = dropped;

    below(i);
    ImGui::PopID();
  };

  if (uniform)
  {
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(count));

    while (clipper.Step())
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        row(static_cast<std::size_t>(i));
  }
  else
    for (std::size_t i = 0; i < count; ++i)
      row(i);

  if (fixed)
    return;

  widgets::propertyLabel(count == 0 ? label : "##add");

  if (ImGui::Button("+"))
    pending = fieldEdits::ListEdit{fieldEdits::ListOp::Add};

  ImGui::SetItemTooltip("Add one to the end");

  if (pending)
    edit(*pending);
}

/** listRows()'s `below` for items that are one row. */
void noRowsBelow(std::size_t) {}

// A list of the project's scriptable objects of `type`, in order: a row each,
// picked (or dropped) as an AssetRef is, and edited as every list is
// (listRows()). Each change is an undo step.
void assetRefList(const char* label,
                  const std::string& type,
                  std::vector<sfs::AssetRefBase>& assets,
                  EditorHistory* history,
                  const sfs::AssetDatabase* catalogue,
                  sfs::ScriptableObjects* scriptableObjects)
{
  listRows(
      label,
      assets.size(),
      false,
      true,
      [&](std::size_t i)
      {
        widgets::undoable(
            history,
            assets[i],
            [&](sfs::AssetRefBase& asset)
            {
              return assetRefCombo(
                  "##asset", type, asset, catalogue, scriptableObjects);
            });
      },
      noRowsBelow,
      [&](const fieldEdits::ListEdit& edit)
      {
        fieldEdits::asOneStep(
            history, [&] { fieldEdits::applyListEdit(assets, edit); });
      });
}

// The root a slot's references are named from (references::contextRoot()).
sfs::Entity contextOf(const RefSlot& slot)
{
  return references::contextRoot(slot.holder, slot.context.editingPrefab);
}

// Whether a slot may name `target` (references::refusal()): in a prefab's
// tab only the prefab's own entities, in a scene any of its own; a
// relationship's target also not its source, nor a one_to_one target another
// source has. Empty if it may, else why not.
std::string refusal(const RefSlot& slot, const sfs::Entity& target)
{
  if (!slot.context.scene)
    return "There's no scene open";

  std::vector<sfs::Entity> holders{slot.holder};

  if (slot.relation)
    holders.insert(holders.end(), slot.others.begin(), slot.others.end());

  return references::refusal(*slot.context.scene,
                             holders,
                             target,
                             slot.context.editingPrefab,
                             slot.relation ? &slot.type : nullptr);
}

// A choice of target for a slot, if it may name it (refusal()); else logged,
// and nothing.
std::optional<SlotChoice> allowed(const RefSlot& slot,
                                  const sfs::Entity& target)
{
  const std::string why = refusal(slot, target);

  if (why.empty())
    return SlotChoice{target};

  LOG_WARN(why + "; " + entityLabel(target) + " wasn't set");
  return std::nullopt;
}

// Whether a slot (none: nothing is refused) refuses the entity of the picker
// row just drawn, worked out only while it's hovered (as it is when clicked),
// its tooltip then saying why.
bool refusedHere(const RefSlot* slot, const sfs::Entity& entity)
{
  if (!slot || !ImGui::IsItemHovered())
    return false;

  const std::string why = refusal(*slot, entity);

  if (why.empty())
    return false;

  ImGui::SetTooltip("%s", why.c_str());
  return true;
}

// A pick list row: the entity's name, then where it is, dimmed. True when
// it's picked (one the slot refuses can't be).
bool pickRow(const RefSlot& slot,
             const sfs::Entity& entity,
             const sfs::Entity& base,
             const sfs::Entity& current)
{
  ImGui::PushID(static_cast<int>(entity.getId()));
  const bool clicked =
      ImGui::Selectable(entityLabel(entity).c_str(),
                        entity == current,
                        ImGuiSelectableFlags_NoAutoClosePopups);
  const bool picked = !refusedHere(&slot, entity) && clicked;
  const std::string where =
      references::namePath(sfs::hierarchy::parentOf(entity), base);

  if (!where.empty())
  {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", where.c_str());
  }

  ImGui::PopID();
  return picked;
}

// An entity and what's below it as a tree to pick from: a click on a name
// picks it (unless `slot`, if given, refuses it), the arrow opens it.
void pickTree(const sfs::Entity& entity,
              const sfs::Entity& current,
              std::optional<sfs::Entity>& picked,
              const RefSlot* slot = nullptr)
{
  const bool leaf = !sfs::hierarchy::hasChildren(entity);
  ImGuiTreeNodeFlags flags =
      ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;

  if (leaf)
    flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

  if (entity == current)
    flags |= ImGuiTreeNodeFlags_Selected;

  ImGui::PushID(static_cast<int>(entity.getId()));
  const bool open =
      ImGui::TreeNodeEx("##node", flags, "%s", entityLabel(entity).c_str());

  const bool clicked = ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen();

  if (!refusedHere(slot, entity) && clicked)
    picked = entity;

  if (open && !leaf)
  {
    for (const sfs::Entity& child : sfs::hierarchy::childrenOf(entity))
      pickTree(child, current, picked, slot);

    ImGui::TreePop();
  }

  ImGui::PopID();
}

// Look the picker's lists up again if what they were made for has changed.
// `field`: the entity field's slot, or null for a relationship's.
void refreshSearch(const RefSlot& slot,
                   const FieldInfo* field,
                   const sfs::Entity& own)
{
  EntityPickerSearch& search = slot.search;
  const std::string text = toLower(search.filter);
  const uint64_t revision =
      slot.context.history ? slot.context.history->revision() : 0;

  if (search.madeFor == text && search.revision == revision &&
      search.holder == slot.holder && search.field == field)
    return;

  search.madeFor = text;
  search.revision = revision;
  search.holder = slot.holder;
  search.field = field;
  search.named.clear();
  search.own.clear();
  search.scene.clear();
  search.more = false;

  const auto found = [&](const sfs::Entity& entity)
  { return toLower(entityLabel(entity)).find(text) != std::string::npos; };

  if (field && parts::isPart(*field))
    for (const sfs::Entity& entity : sfs::hierarchy::descendants(slot.holder))
      if (parts::fits(entity, *field) && found(entity))
        search.named.push_back(entity);

  if (text.empty())
    return; // the trees are drawn instead

  constexpr std::size_t MAX_FOUND = 200;
  std::size_t room = MAX_FOUND;
  const auto collect =
      [&](const sfs::Entity& top, std::vector<sfs::Entity>& out)
  {
    const auto visit = [&](const sfs::Entity& entity)
    {
      if (!found(entity))
        return;

      if (room == 0)
      {
        search.more = true;
        return;
      }

      --room;
      out.push_back(entity);
    };
    visit(top);

    for (const sfs::Entity& entity : sfs::hierarchy::descendants(top))
      visit(entity);
  };

  if (own.isValid())
    collect(own, search.own);

  if (!slot.context.editingPrefab && slot.context.scene)
    for (const sfs::Entity& root : slot.context.scene->roots())
      collect(root, search.scene);
}

/**
 * What a part field's matches are listed under in its picker: the name
 * pattern and the component its parts have, as it says them.
 *
 * @param field an [[sfs::part]] field (parts::isPart())
 * @return e.g. "Named \"blade-*\"", "With WheelComponent", or both
 */
std::string partHeading(const FieldInfo& field)
{
  const std::string& name = field.attributes.part;
  const std::string& component = field.attributes.partType;

  if (name.empty())
    return "With " + component;

  const std::string named = "Named \"" + name + "\"";

  if (component.empty())
    return named;

  return named + " with " + component;
}

// The pick button's popup: the holder's [[sfs::part]] matches first (an
// entity field's, `field`; null for a relationship), then the prefab's or
// instance's entities as a tree and, in a scene, the whole scene; with a
// search, the entities whose names have it. Nothing until one's picked.
std::optional<sfs::Entity> entityPicker(const RefSlot& slot,
                                        const FieldInfo* field,
                                        const sfs::Entity& current)
{
  std::optional<sfs::Entity> picked;

  if (!ImGui::BeginPopup("pick"))
    return picked;

  if (ImGui::IsWindowAppearing())
  {
    slot.search.filter.clear();
    slot.search.revision = ~0ull;
    ImGui::SetKeyboardFocusHere();
  }

  // The search box stays put; the lists scroll below it, in a region of
  // their own about 18 rows high (less on a short screen).
  const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
  const ImVec2 list(
      std::max(360.0f, rowHeight * 18.0f),
      std::min(rowHeight * 18.0f, ImGui::GetIO().DisplaySize.y * 0.5f));
  widgets::searchInput("search", slot.search.filter, "Search", list.x);
  ImGui::BeginChild("list", list);
  // The prefab (its tab), or the instance holding the component.
  const sfs::Entity own = slot.context.editingPrefab
                              ? sfs::hierarchy::rootOf(slot.holder)
                              : sfs::SceneSerializer::entryRootOf(slot.holder);
  refreshSearch(slot, field, own);
  const EntityPickerSearch& search = slot.search;
  const bool searching = !search.madeFor.empty();
  const auto rows =
      [&](const std::vector<sfs::Entity>& entities, const sfs::Entity& base)
  {
    for (const sfs::Entity& entity : entities)
      if (entity.isValid() && pickRow(slot, entity, base, current))
        picked = entity;
  };

  if (field && parts::isPart(*field))
  {
    ImGui::SeparatorText(partHeading(*field).c_str());
    rows(search.named, slot.holder);

    if (search.named.empty())
      ImGui::TextDisabled("Nothing below it is its part");
  }

  if (own.isValid())
  {
    ImGui::SeparatorText(slot.context.editingPrefab ? "Prefab" : "Instance");

    if (searching)
      rows(search.own, own);
    else
      pickTree(own, current, picked, &slot);
  }

  if (!slot.context.editingPrefab && slot.context.scene)
  {
    ImGui::SeparatorText("Scene");

    if (searching)
      rows(search.scene, {});
    else
      for (const sfs::Entity& root : slot.context.scene->roots())
        pickTree(root, current, picked, &slot);
  }

  if (search.more)
    ImGui::TextDisabled("More found: search for more of the name");

  ImGui::EndChild();

  if (picked)
    ImGui::CloseCurrentPopup();

  ImGui::EndPopup();
  return picked;
}

// The eyedropper beside a slot: armed, the viewport's next click on an entity
// (EditorContext::Eyedropper) is the slot's; Esc, or a click on it again,
// disarms it. What it picked, once.
std::optional<sfs::Entity> eyedropper(const RefSlot& slot)
{
  EditorContext& context = slot.context;
  const ImGuiID id = ImGui::GetID("##eye");
  const bool armed = context.eyedropper.slot == id;

  if (widgets::eyedropperButton("##eye", armed))
  {
    context.eyedropper = {};

    if (!armed)
    {
      context.eyedropper.slot = id;
      context.eyedropper.holders.push_back(slot.holder);

      if (slot.relation)
      {
        context.eyedropper.holders.insert(context.eyedropper.holders.end(),
                                          slot.others.begin(),
                                          slot.others.end());
        context.eyedropper.relation = slot.type.key;
      }
    }
  }

  ImGui::SetItemTooltip(armed ? "Click an entity in the viewport (Esc cancels)"
                              : "Pick an entity in the viewport");

  if (context.eyedropper.slot != id)
    return std::nullopt;

  if (ImGui::IsKeyPressed(ImGuiKey_Escape))
  {
    context.eyedropper = {};
    return std::nullopt;
  }

  if (!context.eyedropper.pick)
    return std::nullopt;

  const sfs::Entity picked = *context.eyedropper.pick;
  context.eyedropper = {};
  return picked;
}

// One entity reference, beside its label (drawn by the caller): its target's
// name and, dimmed, where that is; a click selects the target. An entity can
// be dropped on it from the Hierarchy, picked with the target button, or
// clicked in the viewport after the eyedropper; with `look.clear`, an "x"
// empties it. `field` is the entity field's (with `item`, its list's item),
// null for a relationship's target: a field's reference whose saved target
// was missing shows that until it's set or cleared. What it was given this
// frame, if anything (a refused target is logged, and not given).
std::optional<SlotChoice> slotWidget(const RefSlot& slot,
                                     const FieldInfo* field,
                                     uint32_t item,
                                     const sfs::Entity& value,
                                     const SlotLook& look)
{
  const ImGuiStyle& style = ImGui::GetStyle();
  const float button = ImGui::GetFrameHeight();
  // Room for the pick and eyedropper buttons, and the clear "x" (a list row's
  // own "x" has room left by listRows()).
  // The eyedropper picks from the viewport while editing only.
  const bool eye = !slot.context.playing;
  const float editButtons = (look.clear ? 2.0f : 1.0f) + (eye ? 1.0f : 0.0f);
  const float buttons = look.readOnly ? 0.0f : editButtons;
  const float width = std::max(
      button,
      ImGui::CalcItemWidth() - buttons * (button + style.ItemInnerSpacing.x));
  const bool alive = value.isValid();
  // A part field's target that isn't its part (not named so, or without its
  // component): code reading it may find nothing there.
  const bool stray =
      alive && field && parts::isPart(*field) && !parts::fits(value, *field);
  const std::string* kept = nullptr;

  if (!alive)
    kept = field ? references::keptValue(slot.holder, slot.type, *field, item)
                 : look.missing;

  std::optional<SlotChoice> next;

  // The name (and where it is), drawn into a button's frame.
  const bool clicked = ImGui::Button("##slot", ImVec2(width, 0.0f));
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->PushClipRect(ImVec2(min.x + style.FramePadding.x, min.y),
                     ImVec2(max.x - style.FramePadding.x, max.y),
                     true);
  const ImVec2 text(min.x + style.FramePadding.x, min.y + style.FramePadding.y);

  if (look.mixed)
    draw->AddText(text, ImGui::GetColorU32(ImGuiCol_TextDisabled), "Mixed");
  else if (alive)
  {
    const std::string name = entityLabel(value);
    const ImU32 color =
        stray ? theme::kMissing : ImGui::GetColorU32(ImGuiCol_Text);
    draw->AddText(text, color, name.c_str());
    const std::string where =
        references::namePath(sfs::hierarchy::parentOf(value), contextOf(slot));

    if (!where.empty())
      draw->AddText(ImVec2(text.x + ImGui::CalcTextSize(name.c_str()).x +
                               style.ItemInnerSpacing.x * 2.0f,
                           text.y),
                    ImGui::GetColorU32(ImGuiCol_TextDisabled),
                    where.c_str());
  }
  else if (kept)
    draw->AddText(
        text, theme::kMissing, ("Missing (was " + *kept + ")").c_str());
  else
    draw->AddText(text, ImGui::GetColorU32(ImGuiCol_TextDisabled), "None");

  draw->PopClipRect();

  if (ImGui::BeginItemTooltip())
  {
    if (look.mixed)
      ImGui::TextUnformatted(
          "Differs between the selected objects: setting it sets them all");
    else if (stray)
      ImGui::Text("%s\nIsn't its part (%s): code reading it may find nothing "
                  "there. Click to select it",
                  references::namePath(value, {}).c_str(),
                  partHeading(*field).c_str());
    else if (alive)
      ImGui::Text(
          "%s\nClick to select it", references::namePath(value, {}).c_str());
    else if (kept)
      ImGui::TextUnformatted(
          "What it named when it was saved isn't there (a model node "
          "renamed?): set it again, or clear it");
    else if (!look.readOnly)
      ImGui::TextUnformatted("Drop an entity from the Hierarchy here, pick "
                             "one, or click one in the viewport");
    else
      ImGui::TextUnformatted("None");

    ImGui::EndTooltip();
  }

  if (alive && !look.mixed && clicked)
    slot.context.selection = value;

  if (look.readOnly)
    return next;

  if (ImGui::BeginDragDropTarget())
  {
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();

    if (payload && payload->IsDataType(assetDrop::kEntityPayload) &&
        slot.context.scene)
    {
      const sfs::Entity dragged = slot.context.scene->getEntity(
          *static_cast<const sfs::Entity::EntityId*>(payload->Data));
      const std::string why = refusal(slot, dragged);

      if (!why.empty())
        ImGui::SetTooltip("%s", why.c_str());
      else if (ImGui::AcceptDragDropPayload(assetDrop::kEntityPayload))
        next = SlotChoice{dragged};
    }

    ImGui::EndDragDropTarget();
  }

  ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

  if (widgets::targetButton("##pick") || look.openPicker)
    ImGui::OpenPopup("pick");

  ImGui::SetItemTooltip("Pick an entity");

  if (const std::optional<sfs::Entity> picked =
          entityPicker(slot, field, value))
    next = allowed(slot, *picked);

  if (eye)
  {
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

    if (const std::optional<sfs::Entity> picked = eyedropper(slot))
      next = allowed(slot, *picked);
  }

  if (look.clear)
  {
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    ImGui::BeginDisabled(!alive && !kept && !look.mixed && !look.pending);

    if (ImGui::Button("x", ImVec2(button, button)))
      next = SlotChoice{sfs::Entity(), true};

    ImGui::EndDisabled();
    ImGui::SetItemTooltip(slot.relation ? "Remove the relationship"
                                        : "Clear it");
  }

  return next;
}

// An entity field's slot (slotWidget()), setting the field: each change is an
// undo step. True when it's changed.
bool entitySlot(const RefSlot& slot,
                const FieldInfo& field,
                uint32_t item,
                sfs::Entity& value,
                EditorHistory* history,
                bool clear)
{
  const std::optional<SlotChoice> next =
      slotWidget(slot, &field, item, value, SlotLook{.clear = clear});

  if (!next || (next->target == value && !next->cleared))
    return false;

  if (history)
    history->beginChange();

  value = next->target;

  if (next->cleared)
    references::forgetKept(slot.holder, slot.type, field, item);

  if (history)
    history->endChange();

  return true;
}

// An entity list: a row per item, set as an Entity field is, and edited as
// every list is (listRows()), the values kept for its items going with them.
// Each change is an undo step.
void entityList(const char* label,
                const RefSlot& slot,
                const FieldInfo& field,
                void* object,
                EditorHistory* history)
{
  std::vector<sfs::Entity>& targets =
      field.in<std::vector<sfs::Entity>>(object);
  const std::size_t count = targets.size();

  listRows(
      label,
      count,
      false,
      true,
      [&](std::size_t i)
      {
        entitySlot(
            slot, field, static_cast<uint32_t>(i), targets[i], history, false);
      },
      noRowsBelow,
      [&](const fieldEdits::ListEdit& edit)
      {
        fieldEdits::editList(history,
                             field,
                             object,
                             edit,
                             [&] {
                               references::editKeptItems(
                                   slot.holder, slot.type, field, edit, count);
                             });
      });
}

// A material's variants: another material to draw instead while the scene's
// visual style has the tag (see sfs::MaterialAsset::variants). Each row a tag
// and its material; the last row adds one. True if they changed.
bool materialVariants(sfs::MaterialAsset& material,
                      sfs::MeshLibrary& meshes,
                      std::string& newTag)
{
  ImGui::SeparatorText("Variants");
  ImGui::TextDisabled("Drawn instead while a visual style has the tag");
  bool changed = false;
  const auto materials = meshes.availableMaterials();
  const auto labelOf = [&](const std::string& name)
  {
    for (const auto& [candidate, label] : materials)
      if (candidate == name)
        return std::filesystem::path(label).stem().string();

    return name;
  };
  std::optional<std::string> removed;

  for (auto& [tag, name] : material.variants)
  {
    ImGui::PushID(tag.c_str());
    widgets::propertyLabel(tag.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN - ImGui::GetFrameHeight() -
                            ImGui::GetStyle().ItemSpacing.x);

    if (ImGui::BeginCombo("##variant", labelOf(name).c_str()))
    {
      for (const auto& [candidate, label] : materials)
        if (ImGui::Selectable(label.c_str(), candidate == name))
        {
          name = candidate;
          changed = true;
        }

      ImGui::EndCombo();
    }

    ImGui::SameLine();

    if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0.0f)))
      removed = tag;

    ImGui::SetItemTooltip("Remove this variant");
    ImGui::PopID();
  }

  if (removed)
  {
    material.variants.erase(*removed);
    changed = true;
  }

  // A new tag, and the material for it.
  widgets::propertyLabel("Add Variant");
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
  widgets::inputText("##newTag", newTag);
  ImGui::SetItemTooltip("The visual style's Material Variant tag, e.g. "
                        "realistic");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::BeginDisabled(newTag.empty() || material.variants.contains(newTag));

  if (ImGui::BeginCombo("##newMaterial", "Material..."))
  {
    for (const auto& [candidate, label] : materials)
      if (ImGui::Selectable(label.c_str()))
      {
        material.variants[newTag] = candidate;
        newTag.clear();
        changed = true;
      }

    ImGui::EndCombo();
  }

  ImGui::EndDisabled();
  return changed;
}

// The material asset a slot's material name ("asset:<id>") is, if it is one.
const sfs::AssetRecord* materialAsset(const std::string& name,
                                      const sfs::AssetDatabase* assets)
{
  const std::optional<sfs::AssetMeshName> asset =
      assets ? sfs::parseAssetMeshName(name) : std::nullopt;
  const sfs::AssetRecord* record =
      asset && asset->part.empty() ? assets->find(asset->model) : nullptr;
  return record && record->kind == sfs::AssetKind::Material ? record : nullptr;
}

// A material picker: none ("emptyLabel"), or one of the project's materials.
// Returns true with `name` changed when one is picked.
bool materialCombo(const char* label,
                   const std::string& emptyLabel,
                   std::string& name,
                   sfs::MeshLibrary& meshes)
{
  const std::string preview = name.empty() ? emptyLabel : meshes.label(name);
  bool picked = false;

  if (ImGui::BeginCombo(label, preview.c_str()))
  {
    if (ImGui::Selectable(emptyLabel.c_str(), name.empty()))
    {
      name.clear();
      picked = true;
    }

    for (const auto& [option, optionLabel] : meshes.availableMaterials())
    {
      ImGui::PushID(option.c_str());

      if (ImGui::Selectable(optionLabel.c_str(), option == name))
      {
        name = option;
        picked = true;
      }

      ImGui::PopID();
    }

    ImGui::EndCombo();
  }

  return picked;
}

// A [[sfs::material]] string: pick one of the project's material assets (or
// none), with icons to edit and find it, as a material slot has.
void materialField(const FieldInfo& field,
                   void* object,
                   sfs::MeshLibrary* meshes,
                   EditorHistory* history,
                   const MaterialActions* actions,
                   const sfs::AssetDatabase* assets)
{
  std::string& material = field.in<std::string>(object);
  const sfs::AssetRecord* picked =
      actions ? materialAsset(material, assets) : nullptr;
  const ImGuiStyle& style = ImGui::GetStyle();
  const float iconsWidth =
      picked ? 2.0f * (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x)
             : 0.0f;
  ImGui::SetNextItemWidth(std::max(
      ImGui::GetContentRegionAvail().x - iconsWidth, ImGui::GetFrameHeight()));
  std::string chosen = material;

  if (meshes && materialCombo("##value", "None", chosen, *meshes))
  {
    if (history)
      history->change([&] { material = chosen; });
    else
      material = chosen;
  }

  if (picked)
  {
    const std::string file = picked->path.filename().string();
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

    if (widgets::editButton("edit"))
      actions->edit(*picked);

    ImGui::SetItemTooltip("Edit %s", file.c_str());
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

    if (widgets::targetButton("reveal"))
      actions->reveal(*picked);

    ImGui::SetItemTooltip("Show %s in the Assets panel", file.c_str());
  }
}

// Whether a field's [[sfs::showIf(field)]] switch is on (or it has none).
bool fieldShown(const TypeInfo& type, void* object, const FieldInfo& field)
{
  std::string_view name = field.attributes.showIf;

  if (name.empty())
    return true;

  const bool whenOff = name.starts_with('!'); // "!field": while it's off

  if (whenOff)
    name.remove_prefix(1);

  const auto other =
      std::find_if(type.fields.begin(),
                   type.fields.end(),
                   [&](const FieldInfo& f) { return f.name == name; });
  return other == type.fields.end() || other->kind != FieldKind::Bool ||
         other->in<bool>(object) != whenOff;
}

/**
 * Marks the row just drawn (the last item) as a prefab instance's override:
 * a sage bar at the window's edge, `tooltip` on hover, and Revert to Prefab
 * on right-click.
 *
 * @param tooltip what the hover says
 * @return true when Revert to Prefab is chosen
 */
bool overrideMark(const char* tooltip)
{
  const float x = ImGui::GetWindowPos().x + 3.0f;
  ImGui::GetWindowDrawList()->AddRectFilled(
      ImVec2(x, ImGui::GetItemRectMin().y),
      ImVec2(x + 3.0f, ImGui::GetItemRectMax().y),
      theme::kAccent,
      1.5f);
  bool revert = false;

  if (ImGui::BeginPopupContextItem("override"))
  {
    revert = ImGui::MenuItem("Revert to Prefab");
    ImGui::EndPopup();
  }

  ImGui::SetItemTooltip("%s", tooltip);
  return revert;
}

/**
 * Marks the field just drawn (the last item) as a prefab instance's override,
 * if it's one, with Revert to Prefab on right-click.
 *
 * @param draw the overrides and how to revert one
 * @param path the field's path; empty for a list's item, never marked
 */
void markOverride(const FieldDraw& draw, const std::string& path)
{
  if (path.empty() || !draw.overridden || !draw.overridden->contains(path))
    return;

  if (overrideMark("Changed on this copy of the prefab (right-click to "
                   "revert)") &&
      draw.revert)
    draw.revert(path);
}

/**
 * An enum's dropdown: each value once, by its display name; a value no
 * enumerator names shows as its number. One undo step per pick.
 *
 * @param field the Enum field
 * @param object the object holding it
 * @param history where the pick is recorded; may be null
 */
void enumCombo(const FieldInfo& field, void* object, EditorHistory* history)
{
  const sfs::reflect::EnumInfo& info = *field.enumType;
  void* address = field.address(object);
  const int64_t value = info.read(address);
  const sfs::reflect::EnumValue* named = info.byValue(value);
  // A value no enumerator names (rare) is shown as its number.
  const std::string number = named ? std::string() : std::to_string(value);

  if (!ImGui::BeginCombo(
          "##value", named ? named->displayName.c_str() : number.c_str()))
    return;

  for (const sfs::reflect::EnumValue& option : info.values)
    if (fieldEdits::shown(info, option) &&
        ImGui::Selectable(option.displayName.c_str(), option.value == value) &&
        option.value != value)
      fieldEdits::asOneStep(
          history, [&] { info.write(address, option.value); });

  ImGui::EndCombo();
}

/**
 * An EnumSet's dropdown: a checkbox per value, the closed combo reading the
 * values set ("Inward, Outward", "None" or "All"). One undo step per click.
 *
 * @param field the EnumSet field
 * @param object the object holding it
 * @param history where each click is recorded; may be null
 */
void enumSetCombo(const FieldInfo& field, void* object, EditorHistory* history)
{
  uint64_t& bits = field.in<sfs::EnumSetBase>(object).bits;
  // Drawn every frame: one buffer, grown once.
  static std::string preview;
  fieldEdits::setPreview(*field.enumType, bits, preview);

  if (!ImGui::BeginCombo("##value", preview.c_str()))
    return;

  for (const sfs::reflect::EnumValue& option : field.enumType->values)
  {
    if (!fieldEdits::shown(*field.enumType, option) || option.value < 0 ||
        option.value > 63)
      continue;

    const uint64_t bit = uint64_t{1} << option.value;
    bool on = (bits & bit) != 0;

    if (ImGui::Checkbox(option.displayName.c_str(), &on))
      fieldEdits::asOneStep(history, [&] { bits ^= bit; });
  }

  ImGui::EndCombo();
}

/**
 * A value struct's fields as indented rows below its own, each with the
 * widget its kind calls for. Its fields' overrides are marked one by one,
 * since an instance patches a nested struct field by field.
 *
 * @param field the Struct field (or a list's struct item)
 * @param object the object holding it (the item itself for a list's item)
 * @param draw what the widgets need
 * @param path the struct's path ("top"); empty for a list's item, whose
 *        fields are never marked
 */
void structRows(const FieldInfo& field,
                void* object,
                const FieldDraw& draw,
                const std::string& path)
{
  const TypeInfo& type = *field.structType;
  void* inner = field.address(object);
  ImGui::Indent();

  for (const FieldInfo& member : type.fields)
  {
    if (!fieldShown(type, inner, member))
      continue;

    // Paths only matter where something can be overridden.
    const std::string memberPath =
        path.empty() || !draw.overridden || draw.overridden->empty()
            ? std::string()
            : fieldEdits::fieldPath(path, member.name);
    ImGui::PushID(member.name.c_str());
    ImGui::BeginGroup();
    fieldWidget(member, inner, draw, memberPath);
    ImGui::EndGroup();

    if (member.kind != FieldKind::Struct)
      markOverride(draw, memberPath);

    ImGui::PopID();
  }

  ImGui::Unindent();
}

/**
 * A compact value struct's fields side by side in the width set for the next
 * item (fieldEdits::compactStruct()), each named by its tooltip.
 *
 * @param type the struct
 * @param item the struct's address
 * @param draw what the widgets need
 */
void compactRow(const TypeInfo& type, void* item, const FieldDraw& draw)
{
  const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
  const float room = ImGui::CalcItemWidth() -
                     spacing * static_cast<float>(type.fields.size() - 1);
  float shares = 0.0f;

  for (const FieldInfo& member : type.fields)
    shares += fieldEdits::compactShare(member);

  for (std::size_t i = 0; i < type.fields.size(); ++i)
  {
    const FieldInfo& member = type.fields[i];

    if (i > 0)
      ImGui::SameLine(0.0f, spacing);

    ImGui::PushID(member.name.c_str());
    ImGui::SetNextItemWidth(
        std::max(room * fieldEdits::compactShare(member) / shares, 1.0f));
    fieldWidget(member, item, draw, {}, false);
    ImGui::SetItemTooltip("%s", member.displayName.c_str());
    ImGui::PopID();
  }
}

/**
 * A List field: its items as listRows() edits them, each drawn as its kind
 * calls for (a struct as a foldout labelled by its first string field, or
 * on one row when it's compact). Each add, remove, move or duplicate is one
 * undo step; the whole list is one override. A std::array shows its N rows,
 * with nothing to add, remove or move.
 *
 * @param field the List field
 * @param object the object holding it
 * @param draw what the widgets need
 */
void listField(const FieldInfo& field, void* object, const FieldDraw& draw)
{
  const FieldInfo& element = *field.element;
  const sfs::reflect::ListOps& ops = *field.list;
  void* list = field.address(object);
  const bool foldouts = element.kind == FieldKind::Struct &&
                        !fieldEdits::compactStruct(*element.structType);
  // The item drawn last: whether it's open, for the rows below it.
  bool open = false;

  listRows(
      field.displayName.c_str(),
      ops.size(list),
      ops.fixedSize != 0,
      !foldouts,
      [&](std::size_t i)
      {
        void* item = ops.item(list, i);

        if (!foldouts && element.kind == FieldKind::Struct)
          compactRow(*element.structType, item, draw);
        else if (!foldouts)
          fieldWidget(element, item, draw, {}, false);
        else
        {
          const std::string* name = fieldEdits::itemName(element, item);
          open = name ? ImGui::TreeNodeEx("##item",
                                          ImGuiTreeNodeFlags_NoTreePushOnOpen,
                                          "%s",
                                          name->c_str())
                      : ImGui::TreeNodeEx("##item",
                                          ImGuiTreeNodeFlags_NoTreePushOnOpen,
                                          "Item %zu",
                                          i);
        }
      },
      [&](std::size_t i)
      {
        if (foldouts && open)
          structRows(element, ops.item(list, i), draw, {});
      },
      [&](const fieldEdits::ListEdit& edit)
      { fieldEdits::editList(draw.history, field, object, edit); });
}

/**
 * One field, with the widget its kind and attributes call for. Every edit is
 * recorded for undo.
 *
 * @param field the field
 * @param object the object holding it
 * @param draw what the widgets need
 * @param path the field's path for a prefab instance's overrides ("top",
 *        "top/angle"): a struct marks its own row and its fields' by it;
 *        empty for a list's item
 * @param labelled draw the label column first; without it, just the widget,
 *        in the width set for the next item (a list's item, a compact
 *        struct's field), for kinds that fit a row
 */
void fieldWidget(const FieldInfo& field,
                 void* object,
                 const FieldDraw& draw,
                 const std::string& path,
                 bool labelled)
{
  const char* label = field.displayName.c_str();
  const auto& attributes = field.attributes;
  EditorHistory* history = draw.history;
  sfs::MeshLibrary* meshes = draw.meshes;
  using widgets::undoable;
  // The label on the left, the widget (with this hidden id) on the right.
  const char* id = "##value";
  const auto row = [label, labelled]
  {
    if (labelled)
      widgets::propertyLabel(label);
  };

  switch (field.kind)
  {
  case FieldKind::Bool:
    undoable(history,
             field.in<bool>(object),
             [&](bool& v)
             {
               return labelled ? widgets::propertyCheckbox(label, &v)
                               : ImGui::Checkbox(id, &v);
             });
    break;
  case FieldKind::Int:
    row();
    undoable(history,
             field.in<int32_t>(object),
             [&](int32_t& v)
             {
               return attributes.hasRange
                          ? ImGui::SliderInt(id,
                                             &v,
                                             static_cast<int>(attributes.min),
                                             static_cast<int>(attributes.max))
                          : ImGui::DragInt(id, &v);
             });
    break;
  case FieldKind::UInt:
    row();
    undoable(history,
             field.in<uint32_t>(object),
             [&](uint32_t& v)
             { return ImGui::DragScalar(id, ImGuiDataType_U32, &v); });
    break;
  case FieldKind::Float:
    row();
    undoable(history,
             field.in<float>(object),
             [&](float& v)
             {
               return attributes.hasRange
                          ? ImGui::SliderFloat(
                                id, &v, attributes.min, attributes.max)
                          : ImGui::DragFloat(id, &v, 0.05f);
             });
    break;
  case FieldKind::String:
    row();

    if (attributes.script)
      scriptField(field, object, history, draw.scriptActions);
    else if (attributes.material)
      materialField(
          field, object, meshes, history, draw.materialActions, draw.assets);
    else if (attributes.texture)
      textureField(field, object, meshes, history);
    else
      undoable(history,
               field.in<std::string>(object),
               [&](std::string& v) { return widgets::inputText(id, v); });

    break;
  case FieldKind::Vec2:
    row();
    undoable(history,
             field.in<glm::vec2>(object),
             [&](glm::vec2& v) { return ImGui::DragFloat2(id, &v.x, 0.05f); });
    break;
  case FieldKind::Vec3:
    row();
    undoable(history,
             field.in<glm::vec3>(object),
             [&](glm::vec3& v)
             {
               return attributes.color ? widgets::colorEdit3(id, &v.x)
                                       : ImGui::DragFloat3(id, &v.x, 0.05f);
             });
    break;
  case FieldKind::Vec4:
    row();
    undoable(history,
             field.in<glm::vec4>(object),
             [&](glm::vec4& v)
             {
               return attributes.color ? widgets::colorEdit4(id, &v.x)
                                       : ImGui::DragFloat4(id, &v.x, 0.05f);
             });
    break;
  case FieldKind::Quat:
    // Edited as Euler angles in degrees; stored as a quaternion.
    row();
    undoable(history,
             field.in<glm::quat>(object),
             [&](glm::quat& rotation)
             {
               glm::vec3 degrees = glm::degrees(glm::eulerAngles(rotation));

               if (!ImGui::DragFloat3(id, &degrees.x, 0.5f))
                 return false;

               rotation = glm::quat(glm::radians(degrees));
               return true;
             });
    break;
  case FieldKind::Mesh:
    row();
    meshField(field, object, meshes, history, draw.assets);
    break;
  case FieldKind::Json:
    break; // free-form data, edited by whatever owns it (e.g. scriptFields)
  case FieldKind::Enum:
    row();
    enumCombo(field, object, history);
    break;
  case FieldKind::EnumSet:
    row();
    enumSetCombo(field, object, history);
    break;
  case FieldKind::Struct:
  {
    ImGui::BeginGroup();
    const bool open = widgets::propertyFoldLabel(label);
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetFrameHeight()));
    ImGui::EndGroup();
    markOverride(draw, path);

    if (open)
      structRows(field, object, draw, path);

    break;
  }
  case FieldKind::List:
    listField(field, object, draw);
    break;
  case FieldKind::AssetRef:
    undoable(history,
             field.in<sfs::AssetRefBase>(object),
             [&](sfs::AssetRefBase& asset)
             {
               row();
               return assetRefCombo(id,
                                    attributes.assetType,
                                    asset,
                                    draw.assets,
                                    draw.scriptableObjects);
             });
    break;
  case FieldKind::Prefab:
    undoable(history,
             field.in<sfs::PrefabRef>(object),
             [&](sfs::PrefabRef& prefab)
             {
               row();
               return prefabCombo(id, prefab, draw.assets);
             });
    break;
  case FieldKind::AssetRefList:
    assetRefList(label,
                 attributes.assetType,
                 field.in<sfs::AssetRefListBase>(object).assets,
                 history,
                 draw.assets,
                 draw.scriptableObjects);
    break;
  case FieldKind::Entity:
    row();

    if (draw.refs)
      entitySlot(*draw.refs,
                 field,
                 references::NO_ITEM,
                 field.in<sfs::Entity>(object),
                 history,
                 true);

    break;
  case FieldKind::EntityList:
    if (draw.refs)
      entityList(label, *draw.refs, field, object, history);

    break;
  }
}

// A field's value as JSON (a mesh by its handle's id; a reference as
// references::comparable() gives it for its holder), to compare and copy
// between objects of a type.
nlohmann::json fieldValue(const FieldInfo& field,
                          void* object,
                          const RefHolder* holder = nullptr)
{
  using Kind = FieldKind;

  switch (field.kind)
  {
  case Kind::Bool:
    return field.in<bool>(object);
  case Kind::Int:
    return field.in<int>(object);
  case Kind::UInt:
    return field.in<uint32_t>(object);
  case Kind::Float:
    return field.in<float>(object);
  case Kind::String:
    return field.in<std::string>(object);
  case Kind::Vec2:
  {
    const glm::vec2& v = field.in<glm::vec2>(object);
    return {v.x, v.y};
  }
  case Kind::Vec3:
  {
    const glm::vec3& v = field.in<glm::vec3>(object);
    return {v.x, v.y, v.z};
  }
  case Kind::Vec4:
  {
    const glm::vec4& v = field.in<glm::vec4>(object);
    return {v.x, v.y, v.z, v.w};
  }
  case Kind::Quat:
  {
    const glm::quat& q = field.in<glm::quat>(object);
    return {q.w, q.x, q.y, q.z};
  }
  case Kind::Mesh:
    return field.in<sfs::MeshHandle>(object).id;
  case Kind::Json:
    return field.in<nlohmann::json>(object);
  case Kind::AssetRef:
    return field.in<sfs::AssetRefBase>(object).asset().reference();
  case Kind::AssetRefList:
  {
    nlohmann::json assets = nlohmann::json::array();

    for (const sfs::AssetRefBase& asset :
         field.in<sfs::AssetRefListBase>(object).assets)
      assets.push_back(asset.asset().reference());

    return assets;
  }
  case Kind::Prefab:
    return field.in<sfs::PrefabRef>(object).asset().reference();
  case Kind::Enum:
    return field.enumType->read(field.address(object));
  case Kind::EnumSet:
    return field.in<sfs::EnumSetBase>(object).bits;
  case Kind::Struct:
  {
    void* inner = field.address(object);
    nlohmann::json fields = nlohmann::json::object();

    for (const FieldInfo& member : field.structType->fields)
      fields[member.name] = fieldValue(member, inner);

    return fields;
  }
  case Kind::List:
  {
    void* list = field.address(object);
    const std::size_t count = field.list->size(list);
    nlohmann::json items = nlohmann::json::array();

    for (std::size_t i = 0; i < count; ++i)
      items.push_back(fieldValue(*field.element, field.list->item(list, i)));

    return items;
  }
  case Kind::Entity:
  case Kind::EntityList:
    return holder ? references::comparable(holder->entity,
                                           *holder->type,
                                           field,
                                           object,
                                           holder->prefabContent)
                  : nlohmann::json();
  }

  return nullptr;
}

// Copy a field from one object of a type to another. A reference (on
// components: `fromHolder` holds the source, `toEntity` the other) is copied
// relatively, with its kept values (references::copy()); where the other has
// no such part, the field is left as it was.
void copyField(const FieldInfo& field,
               void* from,
               void* to,
               const RefHolder* fromHolder = nullptr,
               const sfs::Entity& toEntity = {})
{
  using Kind = FieldKind;

  switch (field.kind)
  {
  case Kind::Bool:
    field.in<bool>(to) = field.in<bool>(from);
    break;
  case Kind::Int:
    field.in<int>(to) = field.in<int>(from);
    break;
  case Kind::UInt:
    field.in<uint32_t>(to) = field.in<uint32_t>(from);
    break;
  case Kind::Float:
    field.in<float>(to) = field.in<float>(from);
    break;
  case Kind::String:
    field.in<std::string>(to) = field.in<std::string>(from);
    break;
  case Kind::Vec2:
    field.in<glm::vec2>(to) = field.in<glm::vec2>(from);
    break;
  case Kind::Vec3:
    field.in<glm::vec3>(to) = field.in<glm::vec3>(from);
    break;
  case Kind::Vec4:
    field.in<glm::vec4>(to) = field.in<glm::vec4>(from);
    break;
  case Kind::Quat:
    field.in<glm::quat>(to) = field.in<glm::quat>(from);
    break;
  case Kind::Mesh:
    field.in<sfs::MeshHandle>(to) = field.in<sfs::MeshHandle>(from);
    break;
  case Kind::Json:
    field.in<nlohmann::json>(to) = field.in<nlohmann::json>(from);
    break;
  case Kind::AssetRef:
    field.in<sfs::AssetRefBase>(to) = field.in<sfs::AssetRefBase>(from);
    break;
  case Kind::AssetRefList:
    field.in<sfs::AssetRefListBase>(to) = field.in<sfs::AssetRefListBase>(from);
    break;
  case Kind::Prefab:
    field.in<sfs::PrefabRef>(to) = field.in<sfs::PrefabRef>(from);
    break;
  case Kind::Enum:
    field.enumType->write(
        field.address(to), field.enumType->read(field.address(from)));
    break;
  case Kind::EnumSet:
    field.in<sfs::EnumSetBase>(to) = field.in<sfs::EnumSetBase>(from);
    break;
  case Kind::Struct:
    for (const FieldInfo& member : field.structType->fields)
      copyField(member, field.address(from), field.address(to));

    break;
  case Kind::List:
  {
    void* source = field.address(from);
    void* target = field.address(to);
    const std::size_t count = field.list->size(source);
    field.list->resize(target, count);

    for (std::size_t i = 0; i < count; ++i)
      copyField(*field.element,
                field.list->item(source, i),
                field.list->item(target, i));

    break;
  }
  case Kind::Entity:
  case Kind::EntityList:
    if (fromHolder)
      references::copy(*fromHolder->type,
                       field,
                       fromHolder->entity,
                       from,
                       toEntity,
                       to,
                       fromHolder->prefabContent);

    break;
  }
}

// The attached script's own fields: a game object script's reflected fields,
// with this entity's values (kept in ScriptComponent::fields). Edited through a
// scratch instance of the script, so its widgets are the components' ones.
void scriptFields(sfs::ScriptComponent& component,
                  sfs::MeshLibrary* meshes,
                  const MeshScene& scene,
                  EditorHistory* history,
                  std::span<sfs::ScriptComponent* const> others = {})
{
  if (component.script.empty())
    return;

  const TypeInfo* type = sfs::reflect::types().find(component.script);
  const sfs::ScriptType* script = sfs::scripts().find(component.script);

  if (!type || !script || !script->createObject)
  {
    ImGui::TextDisabled(
        "Build the scripts (Ctrl+B) to edit this script's fields");
    return;
  }

  if (type->fields.empty())
    return;

  // The class's defaults, overridden by what this entity has saved.
  const std::unique_ptr<sfs::GameObject> object = script->createObject();
  const sfs::SceneSerializer serializer(sfs::reflect::types(), meshes);
  serializer.loadObject(*type, object.get(), component.fields);
  nlohmann::json current = serializer.saveObject(*type, object.get());
  // Several selected (all running it): theirs, the same way.
  std::vector<std::unique_ptr<sfs::GameObject>> otherObjects;
  std::vector<nlohmann::json> otherValues;

  for (const sfs::ScriptComponent* other : others)
  {
    otherObjects.push_back(script->createObject());
    serializer.loadObject(*type, otherObjects.back().get(), other->fields);
    otherValues.push_back(
        serializer.saveObject(*type, otherObjects.back().get()));
  }

  ImGui::SeparatorText(type->displayName.c_str());
  // A derived type's fields come level by level, its bases' first, each
  // level under its type's name.
  std::string level = type->key;

  for (const FieldInfo& field : type->fields)
  {
    if (!type->base.empty() && field.owner != level)
    {
      level = field.owner;
      const TypeInfo* owner = sfs::reflect::types().find(level);
      ImGui::TextDisabled(
          "%s", owner ? owner->displayName.c_str() : level.c_str());
    }

    ImGui::PushID(field.name.c_str());
    // Dimmed while theirs differ (see componentSection()).
    const bool mixed =
        std::any_of(otherValues.begin(),
                    otherValues.end(),
                    [&](const nlohmann::json& values)
                    {
                      return values.value(field.name, nlohmann::json()) !=
                             current.value(field.name, nlohmann::json());
                    });

    if (mixed)
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55f);

    ImGui::BeginGroup();
    fieldWidget(field,
                object.get(),
                FieldDraw{.meshes = meshes,
                          .assets = scene.assets,
                          .scriptableObjects = scene.scriptableObjects},
                {});
    ImGui::EndGroup();

    if (mixed)
    {
      ImGui::PopStyleVar();
      ImGui::SetItemTooltip("Differs between the selected objects: "
                            "editing it sets it on them all");
    }

    // Bracketed like widgets::undoable: a drag is one undo step.
    const nlohmann::json edited = serializer.saveObject(*type, object.get());
    const bool changed = edited != current;

    if (history && (ImGui::IsItemActivated() || changed))
      history->beginChange();

    if (changed)
    {
      component.fields = edited;
      current = edited;

      // The same value on every other one running it.
      for (std::size_t i = 0; i < others.size(); ++i)
      {
        copyField(field, object.get(), otherObjects[i].get());
        others[i]->fields = serializer.saveObject(*type, otherObjects[i].get());
        otherValues[i] = others[i]->fields;
      }
    }

    if (history &&
        (ImGui::IsItemDeactivated() || (changed && !ImGui::IsItemActive())))
      history->endChange();

    ImGui::PopID();
  }
}

// A [[sfs::materials]] list: a material picker for each section (material
// slot) of the component's mesh, and Extract to turn a mesh's own material
// into a material asset that can be edited.
void materialsField(const TypeInfo& type,
                    const FieldInfo& field,
                    void* object,
                    sfs::MeshLibrary* meshes,
                    sfs::AssetDatabase* assets,
                    EditorHistory* history,
                    const MaterialActions* actions)
{
  ImGui::SeparatorText(field.displayName.c_str());
  const auto meshField = std::find_if(type.fields.begin(),
                                      type.fields.end(),
                                      [](const FieldInfo& f)
                                      { return f.kind == FieldKind::Mesh; });
  const sfs::MeshHandle mesh = meshField != type.fields.end()
                                   ? meshField->in<sfs::MeshHandle>(object)
                                   : sfs::MeshHandle{};
  const std::vector<sfs::MeshSection> slots =
      meshes ? meshes->sections(mesh) : std::vector<sfs::MeshSection>{};

  if (slots.empty())
  {
    ImGui::TextDisabled("Pick a mesh to give it materials");
    return;
  }

  std::vector<std::string>& list = field.in<std::vector<std::string>>(object);
  const auto assign = [&](std::size_t slot, const std::string& name)
  {
    const auto apply = [&]
    {
      if (list.size() <= slot)
        list.resize(slot + 1);

      list[slot] = name;

      while (!list.empty() && list.back().empty())
        list.pop_back(); // trailing "own" slots aren't saved
    };

    if (history)
      history->change(apply);
    else
      apply();
  };

  // "models/house.glb : Roof" -> "house", to name extracted materials.
  const std::string meshLabel = meshes->label(meshes->nameOf(mesh));
  const std::string modelName =
      std::filesystem::path(meshLabel.substr(0, meshLabel.find(" : ")))
          .stem()
          .string();

  for (std::size_t slot = 0; slot < slots.size(); ++slot)
  {
    ImGui::PushID(static_cast<int>(slot));
    const std::string own = slots[slot].name.empty()
                                ? "Material " + std::to_string(slot + 1)
                                : slots[slot].name;
    std::string name = slot < list.size() ? list[slot] : std::string();
    // The label, the picker, then (with a material asset picked) icons at
    // the right edge to edit it and find it, as a script field lays them out.
    // The label is the slot: its own material's name, which reads as the
    // material only while that's what it uses.
    const sfs::AssetRecord* picked =
        actions ? materialAsset(name, assets) : nullptr;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float iconsWidth =
        picked ? 2.0f * (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x)
               : 0.0f;
    const std::string slotLabel = name.empty() ? own : "in place of " + own;
    widgets::propertyLabel(slotLabel.c_str());

    if (!name.empty())
      ImGui::SetItemTooltip(
          "This slot's own material (from the mesh) is %s", own.c_str());

    ImGui::SetNextItemWidth(
        std::max(ImGui::GetContentRegionAvail().x - iconsWidth,
                 ImGui::GetFrameHeight()));

    if (materialCombo("##material", "Mesh's own", name, *meshes))
      assign(slot, name);

    // Drop a texture or material from the Assets panel onto the slot.
    if (assets && ImGui::BeginDragDropTarget())
    {
      const sfs::AssetRecord* dragged =
          assetDrop::draggedAsset(ImGui::GetDragDropPayload(), *assets);

      if (dragged && assetDrop::fitsMaterialSlot(*dragged) &&
          ImGui::AcceptDragDropPayload(assetDrop::kAssetPayload))
        if (const std::string material =
                assetDrop::materialFor(*assets, *dragged);
            !material.empty())
          assign(slot, material);

      ImGui::EndDragDropTarget();
    }

    // Extract: rarely needed (to edit a material a model came with), so it
    // lives in the slot's right-click menu.
    if (ImGui::BeginPopupContextItem("slot"))
    {
      if (ImGui::MenuItem("Use Mesh's Own", nullptr, false, !name.empty()))
        assign(slot, {});

      if (ImGui::MenuItem("Extract to Edit", nullptr, false, assets != nullptr))
        if (const auto id = materialFiles::extract(
                *assets, slots[slot].material, modelName + "_" + own))
          assign(slot, "asset:" + id->toString());

      ImGui::SetItemTooltip("Save the mesh's own material, with its textures, "
                            "as a material asset in "
                            "materials/, and use it here");
      ImGui::EndPopup();
    }

    ImGui::SetItemTooltip(
        "Drop a texture or material here. Right-click for more");

    if (picked)
    {
      const std::string file = picked->path.filename().string();
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

      if (widgets::editButton("edit"))
        actions->edit(*picked);

      ImGui::SetItemTooltip("Edit %s", file.c_str());
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);

      if (widgets::targetButton("reveal"))
        actions->reveal(*picked);

      ImGui::SetItemTooltip("Show %s in the Assets panel", file.c_str());
    }

    ImGui::PopID();
  }
}

// Whether any of a component's materials can glow (see sfs::canGlow): those
// in its [[sfs::materials]] field's slots, or its mesh's own where a slot has
// none. Its [[sfs::emissionLight]] settings are shown only then.
bool materialsCanGlow(const TypeInfo& type,
                      void* object,
                      sfs::MeshLibrary* meshes)
{
  if (!meshes)
    return true; // can't tell: show them

  const auto meshField = std::find_if(type.fields.begin(),
                                      type.fields.end(),
                                      [](const FieldInfo& f)
                                      { return f.kind == FieldKind::Mesh; });
  const auto materialsField = std::find_if(
      type.fields.begin(),
      type.fields.end(),
      [](const FieldInfo& f)
      { return f.attributes.materials && sfs::reflect::isStringList(f); });

  if (meshField == type.fields.end())
    return true;

  const sfs::MeshHandle mesh = meshField->in<sfs::MeshHandle>(object);
  const std::vector<std::string>* picked =
      materialsField != type.fields.end()
          ? &materialsField->in<std::vector<std::string>>(object)
          : nullptr;

  for (std::size_t slot = 0; slot < meshes->sectionCount(mesh); ++slot)
  {
    const sfs::MeshMaterial* material = nullptr;

    if (picked && slot < picked->size() && !(*picked)[slot].empty())
      material = meshes->materialData(meshes->material((*picked)[slot]));

    if (!material)
      material = meshes->sectionMaterial(mesh, slot);

    if (material && sfs::canGlow(*material))
      return true;
  }

  return false;
}

// An AnimatorComponent's clip: none (its model as bound), or one of its
// model's clips (listed once it has loaded).
void animatorClipField(const FieldInfo& field,
                       void* object,
                       const sfs::Entity& entity,
                       const MeshScene& scene,
                       EditorHistory* history)
{
  const std::vector<std::string> clips =
      scene.animation ? scene.animation->clipNames(entity)
                      : std::vector<std::string>{};
  widgets::propertyLabel(field.displayName.c_str());
  widgets::undoable(
      history,
      field.in<std::string>(object),
      [&](std::string& clip)
      {
        bool changed = false;

        if (ImGui::BeginCombo(
                "##value", clip.empty() ? "(none)" : clip.c_str()))
        {
          if (ImGui::Selectable("(none)", clip.empty()))
          {
            clip.clear();
            changed = true;
          }

          for (const std::string& name : clips)
            if (ImGui::Selectable(name.c_str(), name == clip))
            {
              clip = name;
              changed = true;
            }

          if (clips.empty())
            ImGui::TextDisabled("No clips (yet): its model "
                                "has none, or is loading");

          ImGui::EndCombo();
        }

        return changed;
      });

  if (const float length =
          scene.animation ? scene.animation->length(entity) : 0.0f;
      length > 0.0f)
    ImGui::SetItemTooltip("%.2f s", length);
}

// An AnimatorComponent's source: its skinned meshes' own model (empty), or
// another model asset whose clips it plays (one with its joints' names).
void animatorSourceField(const FieldInfo& field,
                         void* object,
                         const MeshScene& scene,
                         EditorHistory* history)
{
  widgets::propertyLabel(field.displayName.c_str());
  const sfs::AssetDatabase* assets = scene.assets;
  widgets::undoable(
      history,
      field.in<std::string>(object),
      [&](std::string& source)
      {
        const sfs::AssetRecord* picked = nullptr;

        if (const std::optional<sfs::AssetMeshName> named =
                sfs::parseAssetMeshName(source);
            named && assets)
          picked = assets->find(named->model);

        const std::string shown = source.empty() ? "(its own model)"
                                  : picked ? picked->path.filename().string()
                                           : source;
        bool changed = false;

        if (ImGui::BeginCombo("##value", shown.c_str()))
        {
          if (ImGui::Selectable("(its own model)", source.empty()))
          {
            source.clear();
            changed = true;
          }

          if (assets)
            for (const sfs::AssetRecord& record : assets->records())
            {
              if (record.kind != sfs::AssetKind::Model)
                continue;

              const std::string name = sfs::assetMeshName(record.id);

              if (ImGui::Selectable(
                      record.path.generic_string().c_str(), name == source))
              {
                source = name;
                changed = true;
              }
            }

          ImGui::EndCombo();
        }

        return changed;
      });
}

// While editing: play an animator's clip in the viewport (its time runs
// without entering Play), and put its time back when stopped.
void animatorPreview(const sfs::Entity& entity,
                     void* object,
                     const MeshScene& scene)
{
  auto& animator = *static_cast<sfs::AnimatorComponent*>(object);

  if (!scene.animation || scene.animation->live())
    return;

  // Where it was (its time and, with a controller, its state), put back
  // when stopped.
  static std::unordered_map<sfs::Entity::EntityId,
                            std::pair<float, std::string>>
      startedAt;
  const bool previewing = scene.animation->previewing(entity);
  widgets::propertyLabel("Preview");
  ImGui::BeginDisabled(animator.clip.empty() && animator.controller.empty());

  if (ImGui::Button(previewing ? "Stop##preview" : "Play##preview",
                    ImVec2(-FLT_MIN, 0.0f)))
  {
    scene.animation->setPreview(entity, !previewing);

    if (!previewing)
      startedAt[entity.getId()] = {animator.time, animator.clip};
    else if (const auto it = startedAt.find(entity.getId());
             it != startedAt.end())
    {
      animator.time = it->second.first;
      animator.clip = it->second.second;
      startedAt.erase(it);
    }
  }

  ImGui::EndDisabled();
  ImGui::SetItemTooltip(
      previewing ? "Stop, back where it started"
                 : "Play the clip in the viewport without entering Play "
                   "(drag Time to scrub it)");
}

// A 2D game's sprite's box on its plane, about the entity (its pixels over the
// pixels per unit, scaled, off its anchor), for a BoxCollider2D to fit. Empty
// unless the game is flat and the sprite's image is there.
std::optional<std::pair<glm::vec2, glm::vec2>>
spriteBox(const sfs::Entity& entity, const MeshScene& scene)
{
  const auto* sprite = entity.getComponent<const sfs::SpriteComponent>();
  const auto* transform = entity.getComponent<const sfs::TransformComponent>();

  if (!scene.render || !scene.store || !sprite || !transform)
    return std::nullopt;

  const std::optional<sfs::Space2D>& space = scene.render->space2D();

  if (!space || space->projection != sfs::Space2D::Projection::Flat)
    return std::nullopt;

  const std::optional<sfs::AssetStore::SpriteFrame> frame =
      sprite->image.empty()
          ? std::nullopt
          : scene.store->spriteFrame(sprite->image, sprite->frame);

  if (!frame)
    return std::nullopt;

  const float pixelsPerUnit =
      frame->pixelsPerUnit > 0.0f ? frame->pixelsPerUnit : space->pixelsPerUnit;
  const glm::vec2 size =
      frame->pixels * glm::abs(transform->scale2D()) / pixelsPerUnit;
  // As SpriteModule draws it: its centre off the anchor (image y down), on
  // the game's plane (its y down too, if the game's runs down).
  const glm::vec2 pivot(sprite->anchor.x - 0.5f, 0.5f - sprite->anchor.y);
  const glm::vec2 centre = -pivot * size + glm::vec2(sprite->renderOffset.x,
                                                     -sprite->renderOffset.y) /
                                               pixelsPerUnit;
  return std::pair(size * 0.5f, glm::vec2(centre.x, centre.y * space->ySign()));
}

// The bounds, in the entity's local space, of its mesh (or, with
// `includeChildren` or none of its own, its descendants' too: a collider on a
// group covers the group). Empty if there are none (or only stand-ins).
sfs::Aabb meshBounds(const sfs::Entity& entity,
                     const MeshScene& scene,
                     bool includeChildren = false)
{
  if (!scene.meshes)
    return {};

  return sfs::entityMeshBounds(entity, *scene.meshes, includeChildren);
}

bool isCollider(const TypeInfo& type)
{
  return type.key == sfs::reflect::keyOf<sfs::BoxCollider2D>() ||
         type.key == sfs::reflect::keyOf<sfs::BoxCollider3DComponent>() ||
         type.key == sfs::reflect::keyOf<sfs::SphereCollider3DComponent>() ||
         type.key == sfs::reflect::keyOf<sfs::CapsuleCollider3DComponent>();
}

// Size a collider to the entity's meshes (sfs::fitColliderToMesh) or, a 2D
// box, its sprite. Does nothing if it isn't a collider or there's nothing to
// fit.
void fitCollider(const TypeInfo& type,
                 const sfs::Entity& entity,
                 const MeshScene& scene,
                 bool includeChildren = false)
{
  if (type.key == sfs::reflect::keyOf<sfs::BoxCollider2D>())
  {
    if (const auto box = spriteBox(entity, scene))
    {
      auto& collider =
          *static_cast<sfs::BoxCollider2D*>(type.component.get(entity));
      collider.half = box->first;
      collider.offset = box->second;
    }

    return;
  }

  if (!scene.meshes)
    return;

  if (type.key == sfs::reflect::keyOf<sfs::BoxCollider3DComponent>())
    sfs::fitColliderToMesh<sfs::BoxCollider3DComponent>(
        entity, *scene.meshes, includeChildren);
  else if (type.key == sfs::reflect::keyOf<sfs::SphereCollider3DComponent>())
    sfs::fitColliderToMesh<sfs::SphereCollider3DComponent>(
        entity, *scene.meshes, includeChildren);
  else if (type.key == sfs::reflect::keyOf<sfs::CapsuleCollider3DComponent>())
    sfs::fitColliderToMesh<sfs::CapsuleCollider3DComponent>(
        entity, *scene.meshes, includeChildren);
}

// A 3D collider's Fit to Mesh row (one undo step, on every selected object),
// and Include Children above it when the entity has a mesh and so do some of
// its children (with no mesh of its own, its children's are what it fits).
void colliderFitRows(const TypeInfo& type,
                     const sfs::Entity& entity,
                     std::span<const sfs::Entity> others,
                     const MeshScene& scene,
                     EditorHistory* history)
{
  static bool includeChildren = false;
  const auto* ownRenderer =
      entity.getComponent<const sfs::MeshRendererComponent>();
  const bool hasOwn =
      ownRenderer && scene.meshes && scene.meshes->bounds(ownRenderer->mesh);

  if (hasOwn && sfs::hierarchy::hasChildren(entity))
  {
    widgets::propertyCheckbox("Include Children", &includeChildren);
    ImGui::SetItemTooltip(
        "Fit around the children's meshes too, not just this object's");
  }

  widgets::propertyLabel("Mesh Bounds");

  if (ImGui::Button("Fit to Mesh", ImVec2(-FLT_MIN, 0.0f)) && history)
    history->change(
        [&]
        {
          fitCollider(type, entity, scene, includeChildren);

          for (const sfs::Entity& other : others)
            fitCollider(type, other, scene, includeChildren);
        });

  ImGui::SetItemTooltip("Size and centre the collider to the mesh's bounds "
                        "(after the model changes)");
}

// One edit of the 2D transform widgets below: `edit` changes a copy, `apply`
// copies the part it edited onto another (so several selected keep the rest
// of theirs). One undo step, as widgets::undoable.
template <typename Edit, typename Apply>
void planarEdit(EditorHistory* history,
                const std::vector<sfs::TransformComponent*>& all,
                Edit&& edit,
                Apply&& apply)
{
  sfs::TransformComponent copy = *all.front();
  const bool changed = edit(copy);

  if (history && (ImGui::IsItemActivated() || changed))
    history->beginChange();

  if (changed)
    for (sfs::TransformComponent* transform : all)
      apply(copy, *transform);

  if (history &&
      (ImGui::IsItemDeactivated() || (changed && !ImGui::IsItemActive())))
    history->endChange();
}

// A 2D game's TransformComponent: where it is on the plane, its height above
// it, how far it's turned (a flat game's; an isometric sprite always faces
// the view) and its size.
void planarTransform(const sfs::Entity& entity,
                     std::span<const sfs::Entity> others,
                     EditorHistory* history,
                     bool isometric)
{
  sfs::TransformComponent* own = entity.getComponent<sfs::TransformComponent>();

  if (!own)
    return;

  std::vector<sfs::TransformComponent*> all{own};

  for (const sfs::Entity& other : others)
    if (sfs::TransformComponent* transform =
            other.getComponent<sfs::TransformComponent>())
      all.push_back(transform);

  widgets::propertyLabel("Position");
  ImGui::SetNextItemWidth(-FLT_MIN);
  planarEdit(
      history,
      all,
      [](sfs::TransformComponent& t)
      {
        glm::vec2 xy = t.position2D();

        if (!ImGui::DragFloat2("##position", &xy.x, 0.05f))
          return false;

        t.setPosition2D(xy);
        return true;
      },
      [](const sfs::TransformComponent& from, sfs::TransformComponent& to)
      { to.setPosition2D(from.position2D()); });
  ImGui::SetItemTooltip("Where it is on the game's plane");

  widgets::propertyLabel("Height");
  ImGui::SetNextItemWidth(-FLT_MIN);
  planarEdit(
      history,
      all,
      [](sfs::TransformComponent& t)
      { return ImGui::DragFloat("##height", &t.position.z, 0.05f); },
      [](const sfs::TransformComponent& from, sfs::TransformComponent& to)
      { to.position.z = from.position.z; });
  ImGui::SetItemTooltip(isometric ? "How high above the ground (levels)"
                                  : "How high up the screen it's lifted");

  if (!isometric)
  {
    widgets::propertyLabel("Rotation");
    ImGui::SetNextItemWidth(-FLT_MIN);
    planarEdit(
        history,
        all,
        [](sfs::TransformComponent& t)
        {
          float degrees = glm::degrees(t.yaw());

          if (!ImGui::DragFloat(
                  "##rotation", &degrees, 0.5f, 0.0f, 0.0f, "%.1f deg"))
            return false;

          t.setYaw(glm::radians(degrees));
          return true;
        },
        [](const sfs::TransformComponent& from, sfs::TransformComponent& to)
        { to.rotation = from.rotation; });
  }

  widgets::propertyLabel("Scale");
  ImGui::SetNextItemWidth(-FLT_MIN);
  planarEdit(
      history,
      all,
      [](sfs::TransformComponent& t)
      {
        glm::vec2 scale = t.scale2D();

        if (!ImGui::DragFloat2("##scale", &scale.x, 0.01f))
          return false;

        t.scale.x = scale.x;
        t.scale.y = scale.y;
        return true;
      },
      [](const sfs::TransformComponent& from, sfs::TransformComponent& to)
      {
        to.scale.x = from.scale.x;
        to.scale.y = from.scale.y;
      });
  ImGui::SetItemTooltip("Negative mirrors it");
}

/**
 * The rows of a component's fields (or a relationship's data), each with the
 * widget its kind and attributes call for, every edit an undo step.
 *
 * @param type the component's type
 * @param entity the entity shown
 * @param object its component
 * @param meshes the mesh library a mesh field picks from; may be null
 * @param scene what the special fields (animator, materials) need
 * @param history where edits are recorded
 * @param overridden the fields a prefab instance overrides here (marked, with
 *        Revert to Prefab on right-click, which calls `revert`); null if none
 * @param revert reverts one field to the prefab's, by its path (a nested
 *        struct's fields: "top/angle")
 * @param scriptActions what a script field's icons do
 * @param materialActions what a material field's icons do
 * @param others the rest of a multi-selection: edits go to them too, and
 *        fields whose values differ between them are dimmed
 * @param refs what entity reference slots need; null: none drawn
 * @param prefabContent the scene is a prefab's content (a prefab's tab)
 */
void fieldRows(const TypeInfo& type,
               const sfs::Entity& entity,
               void* object,
               sfs::MeshLibrary* meshes,
               const MeshScene& scene,
               EditorHistory* history,
               const std::set<std::string>* overridden,
               const std::function<void(const std::string& field)>& revert,
               const ScriptActions* scriptActions,
               const MaterialActions* materialActions,
               std::span<const sfs::Entity> others,
               const RefSlot* refs,
               bool prefabContent)
{
  const RefHolder holder{entity, &type, prefabContent};
  const bool glows = materialsCanGlow(type, object, meshes);
  const FieldDraw draw{.meshes = meshes,
                       .assets = scene.assets,
                       .scriptableObjects = scene.scriptableObjects,
                       .history = history,
                       .scriptActions = scriptActions,
                       .materialActions = materialActions,
                       .refs = refs,
                       .overridden = overridden,
                       .revert = revert};

  for (const FieldInfo& field : type.fields)
  {
    if (field.attributes.emissionLight && !glows)
      continue; // nothing of it glows: no light to set

    if (!fieldShown(type, object, field))
      continue; // its switch is off

    // Each field in its own ID scope: a label may repeat the header's (the
    // Script component's "Script" field) and must not share its ID.
    ImGui::PushID(field.name.c_str());
    // Several selected: what it was, and whether theirs differ.
    nlohmann::json before;
    bool mixed = false;

    if (!others.empty())
    {
      before = fieldValue(field, object, &holder);

      for (const sfs::Entity& other : others)
      {
        const RefHolder theirs{other, &type, prefabContent};
        mixed = mixed ||
                fieldValue(field, type.component.get(other), &theirs) != before;
      }
    }

    if (mixed)
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55f);

    ImGui::BeginGroup();

    if (type.key == sfs::reflect::keyOf<sfs::AnimatorComponent>() &&
        field.name == "clip")
      animatorClipField(field, object, entity, scene, history);
    else if (type.key == sfs::reflect::keyOf<sfs::AnimatorComponent>() &&
             field.name == "source")
      animatorSourceField(field, object, scene, history);
    else if (field.attributes.materials && sfs::reflect::isStringList(field))
      materialsField(
          type, field, object, meshes, scene.assets, history, materialActions);
    else
      fieldWidget(field, object, draw, field.name);

    ImGui::EndGroup();

    if (mixed)
    {
      ImGui::PopStyleVar();
      ImGui::SetItemTooltip("Differs between the selected objects: "
                            "editing it sets it on them all");
    }

    // Edited: the same on every selected object, in the same undo step
    // (folded into one just recorded, if the edit made its own).
    if (!others.empty() && fieldValue(field, object, &holder) != before)
    {
      for (const sfs::Entity& other : others)
        copyField(field, object, type.component.get(other), &holder, other);

      if (history && !history->changing())
        history->amendLast();
    }

    // A struct marks its own row, and its fields' (fieldWidget()).
    if (field.kind != FieldKind::Struct)
      markOverride(draw, field.name);

    ImGui::PopID();
  }
}

// A collapsible section for one component, with Remove (and, with
// [[sfs::part]] fields, Fill Parts) in its context menu.
// `overridden`: the fields a prefab instance overrides here (marked, with
// Revert to Prefab on right-click, which calls `revert`); null if none.
// `entity`'s component of a type, with every field it shows; with `others`
// (several selected), edits to a field go to all of them, and fields whose
// values differ between them are dimmed. `context` and `pickSearch`: what
// entity reference slots need (the editor, and their picker's search).
void componentSection(
    const TypeInfo& type,
    const sfs::Entity& entity,
    sfs::MeshLibrary* meshes,
    const MeshScene& scene,
    EditorHistory* history,
    const std::set<std::string>* overridden = nullptr,
    const std::function<void(const std::string& field)>& revert = {},
    const ScriptActions* scriptActions = nullptr,
    const MaterialActions* materialActions = nullptr,
    std::span<const sfs::Entity> others = {},
    EditorContext* context = nullptr,
    EntityPickerSearch* pickSearch = nullptr)
{
  ImGui::PushID(type.key.c_str());
  const bool expanded = ImGui::CollapsingHeader(
      type.displayName.c_str(), ImGuiTreeNodeFlags_DefaultOpen);

  bool remove = false;
  bool fill = false;

  if (ImGui::BeginPopupContextItem())
  {
    remove = ImGui::MenuItem("Remove Component");

    if (parts::hasParts(type))
    {
      fill = ImGui::MenuItem("Fill Parts");
      ImGui::SetItemTooltip(
          "Set its part fields from the names of the entities below it");
    }

    ImGui::EndPopup();
  }

  if (remove)
    history->change(
        [&]
        {
          type.component.remove(entity);

          for (const sfs::Entity& other : others)
            type.component.remove(other);
        });
  else if (fill)
    history->change(
        [&]
        {
          parts::fill(entity, type, scene.prefabContent);

          for (const sfs::Entity& other : others)
            parts::fill(other, type, scene.prefabContent);
        });
  else if (expanded)
  {
    void* object = type.component.get(entity);
    std::optional<RefSlot> refs;

    if (context && pickSearch)
      refs.emplace(RefSlot{*context, entity, type, *pickSearch});

    const bool prefabContent = context && context->editingPrefab;

    if (type.key == sfs::reflect::keyOf<sfs::TransformComponent>())
      if (const sfs::Entity parent = sfs::hierarchy::parentOf(entity);
          parent.isValid())
      {
        ImGui::TextDisabled(
            "Relative to parent \"%s\"", entityLabel(parent).c_str());
      }

    // A 2D game's transform is edited as it's used: on the plane.
    const bool planar =
        type.key == sfs::reflect::keyOf<sfs::TransformComponent>() &&
        scene.render && scene.render->space2D();

    if (planar)
      planarTransform(entity,
                      others,
                      history,
                      scene.render->space2D()->projection ==
                          sfs::Space2D::Projection::Isometric);

    if (!planar)
      fieldRows(type,
                entity,
                object,
                meshes,
                scene,
                history,
                overridden,
                revert,
                scriptActions,
                materialActions,
                others,
                refs ? &*refs : nullptr,
                prefabContent);

    if (type.fields.empty())
      ImGui::TextDisabled("No editable fields");

    if (type.key == sfs::reflect::keyOf<sfs::AnimatorComponent>())
      animatorPreview(entity, object, scene);

    if (type.key == sfs::reflect::keyOf<sfs::BoxCollider2D>() &&
        spriteBox(entity, scene))
    {
      widgets::propertyLabel("Sprite Bounds");

      if (ImGui::Button("Fit to Sprite", ImVec2(-FLT_MIN, 0.0f)))
        history->change(
            [&]
            {
              fitCollider(type, entity, scene);

              for (const sfs::Entity& other : others)
                fitCollider(type, other, scene);
            });
    }
    else if (isCollider(type) &&
             type.key != sfs::reflect::keyOf<sfs::BoxCollider2D>() &&
             !meshBounds(entity, scene).empty())
      colliderFitRows(type, entity, others, scene, history);

    if (type.key == sfs::reflect::keyOf<sfs::ScriptComponent>())
    {
      // Several selected: their fields too, if they all run the same script.
      auto& script = *static_cast<sfs::ScriptComponent*>(object);
      std::vector<sfs::ScriptComponent*> otherScripts;

      for (const sfs::Entity& other : others)
        otherScripts.push_back(
            static_cast<sfs::ScriptComponent*>(type.component.get(other)));

      if (std::all_of(otherScripts.begin(),
                      otherScripts.end(),
                      [&](const sfs::ScriptComponent* other)
                      { return other->script == script.script; }))
        scriptFields(script, meshes, scene, history, otherScripts);
      else
        ImGui::TextDisabled(
            "They run different scripts: select ones running the same "
            "script to edit its fields together");
    }
  }

  ImGui::PopID();
}

/**
 * Whether an entity may be given a component type: it has none of its family.
 *
 * @param entity The entity.
 * @param type The component type.
 */
bool addable(const sfs::Entity& entity, const TypeInfo& type)
{
  return !sfs::reflect::holdsFamily(entity, type, sfs::reflect::types());
}

/**
 * A button opening a picker of the components, tags or relationship types
 * that can be added, grouped by the module that registered them (the
 * engine's first, then the game's), narrowed by a search box. A component or
 * tag is added at once: a collider starts out fitted to the entity's meshes,
 * and [[sfs::part]] fields filled from the names below it. A relationship
 * needs a target first, so a picked one goes to `pick`.
 *
 * @param label The button's text.
 * @param popup The picker popup's ID.
 * @param kind What it lists.
 * @param size The button's size (ImGui's: 0 fits, -1 fills).
 * @param entity The entity to add to.
 * @param scene What fitting a collider needs.
 * @param history Takes the addition as one undo step.
 * @param filter The search box's text, kept between frames.
 * @param others The rest of a multi-selection, given the type too.
 * @param pick Takes a picked relationship type.
 */
void addTypeButton(const char* label,
                   const char* popup,
                   AddKind kind,
                   ImVec2 size,
                   const sfs::Entity& entity,
                   const MeshScene& scene,
                   EditorHistory* history,
                   std::string& filter,
                   std::span<const sfs::Entity> others = {},
                   const std::function<void(const TypeInfo&)>& pick = {})
{
  if (ImGui::Button(label, size))
  {
    filter.clear();
    ImGui::OpenPopup(popup);
  }

  if (!ImGui::BeginPopup(popup))
    return;

  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();

  widgets::searchInput("search", filter, "Search", 220.0f);
  const std::string search = toLower(filter);

  std::vector<const TypeInfo*> candidates;
  const auto listed = [&](const TypeInfo& type)
  {
    if (type.kind != sfs::reflect::TypeKind::Component ||
        type.key == sfs::reflect::keyOf<sfs::NameComponent>() ||
        toLower(type.displayName).find(search) == std::string::npos)
      return false;

    // A relationship the entity has is listed too: picking it goes to its
    // row, to set its target.
    if (kind == AddKind::Relationship)
      return type.relation && !type.relationOps.hidden;

    return !type.relation && type.tag == (kind == AddKind::Tag) &&
           (addable(entity, type) || std::any_of(others.begin(),
                                                 others.end(),
                                                 [&](const sfs::Entity& other) {
                                                   return addable(other, type);
                                                 }));
  };

  for (const TypeInfo& type : sfs::reflect::types().types())
    if (listed(type))
      candidates.push_back(&type);

  std::stable_sort(candidates.begin(),
                   candidates.end(),
                   [](const TypeInfo* a, const TypeInfo* b)
                   {
                     const bool aEngine = a->module == "engine";
                     const bool bEngine = b->module == "engine";

                     if (aEngine != bEngine)
                       return aEngine;

                     if (a->module != b->module)
                       return a->module < b->module;

                     return a->displayName < b->displayName;
                   });

  const std::string* section = nullptr;

  for (const TypeInfo* type : candidates)
  {
    if (!section || *section != type->module)
    {
      section = &type->module;
      ImGui::SeparatorText(*section == "engine" ? "Engine" : section->c_str());
    }

    if (!ImGui::MenuItem(type->displayName.c_str()))
      continue;

    if (kind == AddKind::Relationship)
    {
      if (pick)
        pick(*type);

      continue;
    }

    history->change(
        [&]
        {
          if (addable(entity, *type))
          {
            type->component.add(entity);
            fitCollider(*type, entity, scene);
            parts::fill(entity, *type, scene.prefabContent, true);
          }

          // To every selected object that hasn't one.
          for (const sfs::Entity& other : others)
            if (addable(other, *type))
            {
              type->component.add(other);
              fitCollider(*type, other, scene);
              parts::fill(other, *type, scene.prefabContent, true);
            }
        });
  }

  if (candidates.empty())
  {
    if (kind == AddKind::Relationship)
      ImGui::TextDisabled(search.empty() ? "No relationship types"
                                         : "No relationship matches");
    else if (kind == AddKind::Tag)
      ImGui::TextDisabled(search.empty() ? "Every tag is already added"
                                         : "No tag matches");
    else
      ImGui::TextDisabled(search.empty() ? "Every component is already added"
                                         : "No component matches");
  }

  ImGui::EndPopup();
}

/**
 * The Tags row: a chip per tag the entity (and every other selected one) has,
 * with an x that removes it, then the Add Tag picker.
 *
 * @param entity The entity shown.
 * @param others The rest of a multi-selection.
 * @param overrides What its prefab instance overrides (prefabs::overridesOf):
 * a tag it adds is drawn in the override colour.
 * @param scene What adding a type needs.
 * @param history Takes each change as one undo step.
 * @param filter The Add Tag search box's text, kept between frames.
 */
void tagsSection(const sfs::Entity& entity,
                 std::span<const sfs::Entity> others,
                 const std::map<std::string, std::set<std::string>>& overrides,
                 const MeshScene& scene,
                 EditorHistory* history,
                 std::string& filter)
{
  ImGui::TextUnformatted("Tags");
  const ImGuiStyle& style = ImGui::GetStyle();
  const float right =
      ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
  bool first = true;
  // The next item on this line if it fits, else on a new one.
  const auto flow = [&](float width)
  {
    if (first)
      ImGui::SameLine();
    else if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right)
      ImGui::SameLine();

    first = false;
  };

  for (const TypeInfo& type : sfs::reflect::types().types())
  {
    if (type.kind != sfs::reflect::TypeKind::Component || !type.tag ||
        !type.component.has(entity) ||
        !std::all_of(others.begin(),
                     others.end(),
                     [&](const sfs::Entity& other)
                     { return type.component.has(other); }))
      continue;

    ImGui::PushID(type.key.c_str());
    const bool overridden = overrides.contains(type.key);
    const float width = ImGui::CalcTextSize(type.displayName.c_str()).x +
                        ImGui::CalcTextSize("x").x +
                        style.FramePadding.x * 4.0f;
    flow(width);
    ImGui::BeginGroup();
    const ImU32 fill = overridden ? theme::kAccentSoft : theme::kTile;
    ImGui::PushStyleColor(ImGuiCol_Button, fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, fill);

    if (overridden)
      ImGui::PushStyleColor(ImGuiCol_Text, theme::kAccent);

    ImGui::SmallButton(type.displayName.c_str());

    if (overridden)
      ImGui::PopStyleColor();

    ImGui::PopStyleColor(3);

    if (overridden)
      ImGui::SetItemTooltip("Added on this copy of the prefab");

    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, fill);
    const bool remove = ImGui::SmallButton("x");
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("Remove the tag");
    ImGui::EndGroup();
    ImGui::PopID();

    if (remove)
      history->change(
          [&]
          {
            type.component.remove(entity);

            for (const sfs::Entity& other : others)
              type.component.remove(other);
          });
  }

  flow(ImGui::CalcTextSize("+ Add Tag").x + style.FramePadding.x * 2.0f);
  addTypeButton("+ Add Tag",
                "AddTag",
                AddKind::Tag,
                ImVec2(0.0f, 0.0f),
                entity,
                scene,
                history,
                filter,
                others);
}

/**
 * One relationship's row: its name (a fold for its data's fields, if it has
 * any), then its target's slot, setting it on every selected entity in one
 * undo step. A prefab instance's own or changed relationship is marked, with
 * Revert to Prefab on right-click. A kept one shows its saved target as
 * missing: setting a target relates it with its saved data, and its "x"
 * forgets it. True when a fresh row's "x" drops it.
 *
 * @param type the relationship type
 * @param entity the entity shown, its source
 * @param others the rest of a multi-selection
 * @param kind what the row is of
 * @param kept for a kept one, its saved component (fields and "$target")
 * @param overrides what its prefab instance overrides (prefabs::overridesOf)
 * @param meshes the mesh library its data's mesh fields pick from
 * @param scene what its data's fields need
 * @param context the editor (its scene, selection and Play)
 * @param search the target picker's search
 * @param openPicker the type whose picker opens now (cleared once opened)
 * @param revert reverts a type's override (and a field of it, if named)
 */
bool relationRow(const TypeInfo& type,
                 const sfs::Entity& entity,
                 std::span<const sfs::Entity> others,
                 RowKind kind,
                 const nlohmann::json* kept,
                 const std::map<std::string, std::set<std::string>>& overrides,
                 sfs::MeshLibrary* meshes,
                 const MeshScene& scene,
                 EditorContext& context,
                 EntityPickerSearch& search,
                 std::string& openPicker,
                 const std::function<void(const std::string& type,
                                          const std::string& field)>& revert)
{
  ImGui::PushID(type.key.c_str());
  EditorHistory* history = context.history;
  const bool prefabContent = context.editingPrefab;
  const sfs::reflect::RelationOps& ops = type.relationOps;
  // The game keeps a relationship in step with what depends on it, so in Play
  // it's only shown; a hidden type is runtime-only, never saved or edited.
  const bool readOnly = context.playing || ops.hidden;
  const bool fresh = kind != RowKind::Has;
  const sfs::Entity target =
      fresh ? sfs::Entity() : context.scene->getEntity(ops.target(entity));
  bool mixed = false;

  if (!fresh && !others.empty())
  {
    const nlohmann::json mine =
        references::comparableTarget(entity, target, prefabContent);

    for (const sfs::Entity& other : others)
      mixed = mixed || references::comparableTarget(
                           other,
                           context.scene->getEntity(ops.target(other)),
                           prefabContent) != mine;
  }

  // A kept one's saved target, as the slot shows it.
  std::string missing;

  if (kept)
  {
    const nlohmann::json saved = kept->value("$target", nlohmann::json());
    missing = saved.is_string() ? saved.get<std::string>() : saved.dump();
  }

  const auto overridden = overrides.find(type.key);
  const bool changed =
      overridden != overrides.end() &&
      (overridden->second.empty() || overridden->second.contains("$target"));
  const std::string label =
      ops.hidden ? type.displayName + " (runtime)" : type.displayName;

  ImGui::BeginGroup();

  if (changed)
    ImGui::PushStyleColor(ImGuiCol_Text, theme::kAccent);
  else if (ops.hidden)
    ImGui::PushStyleColor(
        ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

  const bool open = !fresh && !type.fields.empty() &&
                    widgets::propertyFoldLabel(label.c_str());

  if (fresh || type.fields.empty())
    widgets::propertyLabel(label.c_str());

  if (changed || ops.hidden)
    ImGui::PopStyleColor();

  const RefSlot slot{context, entity, type, search, true, others};
  SlotLook look;
  look.mixed = mixed;
  look.readOnly = readOnly;
  look.openPicker = openPicker == type.key;
  look.pending = kind == RowKind::Fresh;
  look.missing = kept ? &missing : nullptr;

  if (look.openPicker)
    openPicker.clear();

  const std::optional<SlotChoice> choice =
      slotWidget(slot, nullptr, references::NO_ITEM, target, look);
  ImGui::EndGroup();

  if (changed && !readOnly &&
      overrideMark("Added or changed on this copy of the prefab (right-click "
                   "to revert)") &&
      revert)
    revert(type.key, "");

  if (choice && choice->cleared && kind == RowKind::Fresh)
  {
    ImGui::PopID();
    return true;
  }

  // A kept one is forgotten once it's cleared or given a target.
  const auto forget = [&]
  {
    if (auto* unresolved = entity.getComponent<sfs::UnresolvedComponents>())
      unresolved->components.erase(type.key);
  };

  if (choice && choice->cleared && kind == RowKind::Kept)
    history->change(forget);
  else if (choice && choice->cleared)
    history->change(
        [&]
        {
          ops.unrelate(entity);

          for (const sfs::Entity& other : others)
            ops.unrelate(other);
        });
  else if (choice && (fresh || mixed || choice->target != target))
    history->change(
        [&]
        {
          if (ops.relate(entity, choice->target) && kept)
          {
            nlohmann::json fields = *kept;
            fields.erase("$target");
            context.scene->serializer().loadObject(
                type, type.component.get(entity), fields);
          }

          if (kept)
            forget();

          // Each of the others to its own part where the target is one of
          // the entity's, else to the same entity.
          for (const sfs::Entity& other : others)
            if (const std::optional<sfs::Entity> theirs = references::copied(
                    choice->target, entity, other, prefabContent))
              ops.relate(other, *theirs);
        });

  if (open && type.component.has(entity))
  {
    const std::set<std::string>* fields =
        overridden != overrides.end() ? &overridden->second : nullptr;
    const RefSlot dataRefs{context, entity, type, search};
    ImGui::Indent();
    ImGui::BeginDisabled(readOnly);
    fieldRows(
        type,
        entity,
        type.component.get(entity),
        meshes,
        scene,
        history,
        fields,
        [&](const std::string& field) { revert(type.key, field); },
        nullptr,
        nullptr,
        others,
        &dataRefs,
        prefabContent);
    ImGui::EndDisabled();
    ImGui::Unindent();
  }

  ImGui::PopID();
  return false;
}

/**
 * The Relationships section, under the Tags row: a row per relationship the
 * entity (and every other selected one) has (relationRow()), then Add
 * Relationship. A type picked there that it already has opens its row's
 * target picker; a new one gets a row of its own, its picker open, until a
 * target is set (a relationship can't exist without one). In Play the rows
 * are only shown, hidden (runtime-only) types among them. Left out when there
 * are no relationship types, or in Play when it has none.
 *
 * @param context the editor
 * @param entity the entity shown
 * @param others the rest of a multi-selection
 * @param overrides what its prefab instance overrides (prefabs::overridesOf)
 * @param meshes the mesh library its data's mesh fields pick from
 * @param scene what adding and its data's fields need
 * @param search the target picker's search
 * @param filter the Add Relationship search box's text
 * @param adding the type being added (its row waiting for a target), or empty
 * @param openPicker the type whose row's target picker opens next, or empty
 * @param revert reverts a type's override (and a field of it, if named)
 */
void relationshipsSection(
    EditorContext& context,
    const sfs::Entity& entity,
    std::span<const sfs::Entity> others,
    const std::map<std::string, std::set<std::string>>& overrides,
    sfs::MeshLibrary* meshes,
    const MeshScene& scene,
    EntityPickerSearch& search,
    std::string& filter,
    std::string& adding,
    std::string& openPicker,
    const std::function<void(const std::string& type,
                             const std::string& field)>& revert)
{
  const auto allHave = [&](const TypeInfo& type)
  {
    return type.component.has(entity) &&
           std::all_of(others.begin(),
                       others.end(),
                       [&](const sfs::Entity& other)
                       { return type.component.has(other); });
  };

  // Kept ones (their saved targets didn't resolve), shown for one entity.
  const sfs::UnresolvedComponents* unresolved =
      others.empty() ? entity.getComponent<const sfs::UnresolvedComponents>()
                     : nullptr;
  const auto keptOf = [&](const TypeInfo& type) -> const nlohmann::json*
  {
    if (!unresolved || type.component.has(entity))
      return nullptr;

    const auto it = unresolved->components.find(type.key);
    return it != unresolved->components.end() ? &*it : nullptr;
  };

  bool anyType = false;
  bool anyRow = false;

  for (const TypeInfo& type : sfs::reflect::types().types())
    if (type.relation)
    {
      anyType = true;
      anyRow = anyRow || allHave(type) || keptOf(type);
    }

  const TypeInfo* fresh =
      adding.empty() ? nullptr : sfs::reflect::types().find(adding);

  // Given its target, the new one is an ordinary row.
  if (!fresh || !fresh->relation || allHave(*fresh) || keptOf(*fresh) ||
      context.playing)
  {
    adding.clear();
    fresh = nullptr;
  }

  if (!anyType || (context.playing && !anyRow))
    return;

  ImGui::TextUnformatted("Relationships");

  for (const TypeInfo& type : sfs::reflect::types().types())
  {
    if (!type.relation)
      continue;

    const nlohmann::json* kept = keptOf(type);

    if (allHave(type) || kept)
      relationRow(type,
                  entity,
                  others,
                  kept ? RowKind::Kept : RowKind::Has,
                  kept,
                  overrides,
                  meshes,
                  scene,
                  context,
                  search,
                  openPicker,
                  revert);
  }

  if (fresh && relationRow(*fresh,
                           entity,
                           others,
                           RowKind::Fresh,
                           nullptr,
                           overrides,
                           meshes,
                           scene,
                           context,
                           search,
                           openPicker,
                           revert))
    adding.clear();

  if (context.playing)
    return;

  addTypeButton("+ Add Relationship",
                "AddRelationship",
                AddKind::Relationship,
                ImVec2(0.0f, 0.0f),
                entity,
                scene,
                context.history,
                filter,
                others,
                [&](const TypeInfo& type)
                {
                  if (!allHave(type) && !keptOf(type))
                    adding = type.key;

                  openPicker = type.key;
                });
}

/**
 * Linked from: each entity whose relationship points at this one, with the
 * relationship's name; a click selects it. Read-only, and left out when
 * nothing points at it.
 *
 * @param context the editor (its selection)
 * @param entity the entity shown
 * @param sources scratch for each type's sources, kept between frames
 */
void linkedFromSection(EditorContext& context,
                       const sfs::Entity& entity,
                       std::vector<sfs::EntityView>& sources)
{
  bool any = false;

  for (const TypeInfo& type : sfs::reflect::types().types())
  {
    if (!type.relation || !type.relationOps.hasSources(entity))
      continue;

    if (!any)
      ImGui::TextUnformatted("Linked from");

    any = true;
    type.relationOps.sources(entity, sources);
    const std::string relation = type.relationOps.hidden
                                     ? type.displayName + " (runtime)"
                                     : type.displayName;

    for (const sfs::EntityView& view : sources)
    {
      const sfs::Entity source = context.scene->getEntity(view);
      ImGui::PushID(static_cast<int>(source.getId()));
      ImGui::PushID(type.key.c_str());
      const std::string name = entityLabel(source);
      ImGui::Indent();

      if (ImGui::Selectable(name.c_str(),
                            false,
                            ImGuiSelectableFlags_None,
                            ImGui::CalcTextSize(name.c_str())))
        context.selection = source;

      ImGui::SetItemTooltip(
          "%s\nClick to select it", references::namePath(source, {}).c_str());
      ImGui::SameLine();
      ImGui::TextDisabled("%s", relation.c_str());
      ImGui::Unindent();
      ImGui::PopID();
      ImGui::PopID();
    }
  }
}

} // namespace

void reflectedFields(const TypeInfo& type,
                     void* object,
                     sfs::MeshLibrary* meshes,
                     EditorHistory* history,
                     const EditorContext& context)
{
  for (const FieldInfo& field : type.fields)
  {
    if (sfs::reflect::isEntityField(field) || !fieldShown(type, object, field))
      continue;

    // Each field in its own ID scope, as a component's.
    ImGui::PushID(field.name.c_str());
    fieldWidget(field,
                object,
                FieldDraw{.meshes = meshes,
                          .assets = context.assets,
                          .scriptableObjects = context.scriptableObjects,
                          .history = history},
                {});
    ImGui::PopID();
  }
}

namespace
{
// An asset picked in the Assets panel: what it is and its identity.
void assetDetails(const sfs::AssetDatabase& assets,
                  const sfs::AssetRecord& record)
{
  ImGui::SeparatorText(record.path.filename().string().c_str());
  const std::filesystem::path file = assets.absolutePath(record);

  if (ImGui::BeginTable("Asset", 2, ImGuiTableFlags_SizingStretchProp))
  {
    const auto row = [](const char* name, const std::string& value)
    {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", name);
      ImGui::TableNextColumn();
      ImGui::TextWrapped("%s", value.c_str());
    };
    row("Kind", sfs::assetKindName(record.kind));
    row("Path", record.path.generic_string());
    std::error_code error;
    const auto bytes = std::filesystem::file_size(file, error);
    row("Size",
        error ? std::string("?")
              : std::to_string((bytes + 1023) / 1024) + " KB");
    row("Id", record.id.valid() ? record.id.toString() : "(none)");
    ImGui::EndTable();
  }

  if (ImGui::Button("Copy Id"))
    ImGui::SetClipboardText(record.id.toString().c_str());

  ImGui::SetItemTooltip(
      "Its id stays the same when it's renamed or moved in the Assets panel");
  ImGui::SameLine();

  // Opened in another app; materials and scriptable objects are edited right
  // here.
  if (record.kind != sfs::AssetKind::Material &&
      record.kind != sfs::AssetKind::ScriptableObject &&
      record.kind != sfs::AssetKind::VisualStyle)
  {
    if (ImGui::Button("Open"))
      shell::openExternally(file);

    ImGui::SameLine();
  }

  if (ImGui::Button("Show in Folder"))
    shell::showInFolder(file);

  // A texture's are edited below (textureSettings()).
  if (record.kind == sfs::AssetKind::Texture)
    return;

  ImGui::SeparatorText("Import Settings");

  if (record.settings.empty())
    ImGui::TextDisabled("None");
  else
    ImGui::TextUnformatted(record.settings.dump(2).c_str());
}

// A model's animation clips (an AnimatorComponent plays them by name) and
// skins, once it has loaded.
void modelAnimations(EditorContext& context, const sfs::AssetRecord& record)
{
  if (!context.scene)
    return;

  ImGui::SeparatorText("Animations");
  const sfs::ModelData* model = nullptr;

  switch (context.scene->assetStore().requestModel(record.id, &model))
  {
  case sfs::AssetStore::LoadState::Loading:
    ImGui::TextDisabled("Loading...");
    return;
  case sfs::AssetStore::LoadState::Failed:
    ImGui::TextDisabled("It didn't load (see the Console)");
    return;
  case sfs::AssetStore::LoadState::Loaded:
    break;
  }

  std::size_t skinned = 0;
  std::size_t joints = 0;

  for (const sfs::ModelPart& part : model->parts)
    if (part.mesh.skinned())
    {
      ++skinned;
      joints = std::max(joints, part.mesh.skin->joints.size());
    }

  if (skinned > 0)
    ImGui::TextDisabled("%zu skinned mesh%s, %zu joints",
                        skinned,
                        skinned == 1 ? "" : "es",
                        joints);

  if (!model->animations || model->animations->clips.empty())
  {
    ImGui::TextDisabled("No clips");
    return;
  }

  // Each clip's markers are its import settings' (as its .meta saves them),
  // shown and edited there; the model is read again once one's changed.
  nlohmann::json settings =
      record.settings.is_object() ? record.settings : nlohmann::json::object();

  if (!settings.contains("markers") || !settings["markers"].is_object())
    settings["markers"] = nlohmann::json::object();

  nlohmann::json& markers = settings["markers"];
  bool changed = false;

  if (ImGui::BeginTable(
          "Clips",
          3,
          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg))
  {
    ImGui::TableSetupColumn("Clip");
    ImGui::TableSetupColumn("Length");
    ImGui::TableSetupColumn("Channels");
    ImGui::TableHeadersRow();

    for (const sfs::AnimationClip& clip : model->animations->clips)
    {
      ImGui::PushID(clip.name.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      nlohmann::json& list = markers[clip.name];

      if (!list.is_array())
        list = nlohmann::json::array();

      const std::string title =
          list.empty() ? clip.name
                       : clip.name + " (" + std::to_string(list.size()) +
                             (list.size() == 1 ? " marker)" : " markers)");
      const bool open =
          ImGui::TreeNodeEx(title.c_str(), ImGuiTreeNodeFlags_SpanAllColumns);
      ImGui::TableNextColumn();
      ImGui::Text("%.2f s", clip.duration);
      ImGui::TableNextColumn();
      ImGui::Text("%zu", clip.channels.size());

      if (open)
      {
        // Its markers: a time in seconds and a name each.
        for (std::size_t i = 0; i < list.size(); ++i)
        {
          nlohmann::json& marker = list[i];
          ImGui::PushID(static_cast<int>(i));
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          std::string name = marker.value("name", std::string());
          ImGui::SetNextItemWidth(-FLT_MIN);

          if (widgets::inputTextOnCommit("##name", name))
          {
            marker["name"] = name;
            changed = true;
          }

          ImGui::SetItemTooltip("The name AnimationMarkerEvent carries "
                                "(sfs::animationName(\"%s\"))",
                                name.c_str());
          ImGui::TableNextColumn();
          float time = marker.value("time", 0.0f);
          ImGui::SetNextItemWidth(-FLT_MIN);
          ImGui::DragFloat(
              "##time", &time, 0.005f, 0.0f, clip.duration, "%.3f s");
          marker["time"] = std::clamp(time, 0.0f, clip.duration);
          changed = changed || ImGui::IsItemDeactivatedAfterEdit();
          ImGui::SetItemTooltip("Seconds into the clip");
          ImGui::TableNextColumn();

          if (ImGui::SmallButton("Remove"))
          {
            list.erase(i);
            changed = true;
            ImGui::PopID();
            break;
          }

          ImGui::PopID();
        }

        ImGui::TableNextRow();
        ImGui::TableNextColumn();

        if (ImGui::SmallButton("Add Marker"))
        {
          list.push_back({{"time", 0.0f}, {"name", "marker"}});
          changed = true;
        }

        ImGui::SetItemTooltip("A named moment in the clip: a game hears it "
                              "as an AnimationMarkerEvent as the clip passes "
                              "it");
        ImGui::TreePop();
      }

      if (list.empty())
        markers.erase(clip.name);

      ImGui::PopID();
    }

    ImGui::EndTable();
  }

  if (markers.empty())
    settings.erase("markers");

  if (changed && context.assets->setSettings(record.id, settings))
    context.scene->assetStore().forgetModel(record.id);

  ImGui::TextDisabled("Play them with an Animator on the model's root");
}

// How a texture is brought in: smooth or pixel art, and whether it's a sprite
// sheet (a grid of frames). Saved to its .meta, and shown straight away.
void textureSettings(EditorContext& context, const sfs::AssetRecord& record)
{
  ImGui::SeparatorText("Import Settings");
  nlohmann::json settings =
      record.settings.is_object() ? record.settings : nlohmann::json::object();
  const sfs::TextureImportSettings current =
      sfs::TextureImportSettings::fromJson(settings);
  bool changed = false;

  const char* filters[] = {"Smooth", "Pixel Art"};
  int filter = current.nearest ? 1 : 0;
  widgets::propertyLabel("Filter");
  ImGui::SetNextItemWidth(-FLT_MIN);

  if (ImGui::Combo("##filter", &filter, filters, 2))
  {
    settings["filter"] = filter == 1 ? "nearest" : "linear";
    changed = true;
  }

  ImGui::SetItemTooltip("Pixel Art keeps its texels crisp when scaled up");

  bool sheet = current.spriteCell.x > 0 && current.spriteCell.y > 0;

  if (widgets::propertyCheckbox("Sprite Sheet", &sheet))
  {
    if (sheet)
      settings["spriteCell"] = {32, 32};
    else
      settings.erase("spriteCell");

    changed = true;
  }

  ImGui::SetItemTooltip(
      "A grid of frames, numbered across then down from the top left;\n"
      "a sprite picks one by its Frame");

  if (sheet)
  {
    glm::ivec2 cell = current.spriteCell;
    widgets::propertyLabel("Frame Size");
    ImGui::SetNextItemWidth(-FLT_MIN);

    if (ImGui::InputInt2("##cell", &cell.x))
    {
      settings["spriteCell"] = {std::max(cell.x, 1), std::max(cell.y, 1)};
      changed = true;
    }
  }

  // Its size as a sprite: 0 leaves it to the scene (a 2D game's Space2D).
  float pixelsPerUnit = current.pixelsPerUnit;
  widgets::propertyLabel("Pixels Per Unit");
  ImGui::SetNextItemWidth(-FLT_MIN);

  if (ImGui::DragFloat("##pixelsPerUnit",
                       &pixelsPerUnit,
                       0.5f,
                       0.0f,
                       4096.0f,
                       pixelsPerUnit > 0.0f ? "%.1f" : "Scene's"))
  {
    if (pixelsPerUnit > 0.0f)
      settings["pixelsPerUnit"] = pixelsPerUnit;
    else
      settings.erase("pixelsPerUnit");

    changed = true;
  }

  ImGui::SetItemTooltip(
      "Drawn as a sprite: how many of its pixels make one world unit\n"
      "(0: the scene's, a 2D game's pixels per unit)");

  if (changed && context.assets->setSettings(record.id, settings))
  {
    if (context.scene)
      context.scene->assetStore().forgetTexture(record.id);

    context.assetFilesChanged = true; // its preview
  }
}
} // namespace

// A texture picker: none, or one of the project's textures. Returns true with
// `name` changed when one is picked.
static bool textureCombo(const char* label,
                         std::string& name,
                         const sfs::MeshLibrary& meshes)
{
  const std::string preview = name.empty() ? "None" : meshes.label(name);
  bool picked = false;
  widgets::propertyLabel(label);

  if (ImGui::BeginCombo((std::string("##") + label).c_str(), preview.c_str()))
  {
    if (ImGui::Selectable("None", name.empty()))
    {
      name.clear();
      picked = true;
    }

    for (const auto& [option, optionLabel] : meshes.availableTextures())
    {
      ImGui::PushID(option.c_str());

      if (ImGui::Selectable(optionLabel.c_str(), option == name))
      {
        name = option;
        picked = true;
      }

      ImGui::PopID();
    }

    ImGui::EndCombo();
  }

  return picked;
}

void InspectorPanel::drawContents(EditorContext& context)
{
  // Something another panel has selected shows until an entity or an asset
  // is selected after it.
  const bool newEntity =
      context.hasSelection() && context.selection != m_shownSelection;
  const bool newAsset =
      context.selectedAsset.valid() && context.selectedAsset != m_shownAsset;
  m_shownSelection = context.selection;
  m_shownAsset = context.selectedAsset;

  if (newEntity || newAsset)
    context.inspected = nullptr;

  // A relationship being added, and an eyedropper waiting for a pick, are
  // the entity's that was shown.
  if (newEntity || !context.hasSelection())
  {
    m_newRelation.clear();
    m_openRelationPicker.clear();
    context.eyedropper = {};
  }

  if (context.inspected)
  {
    context.inspected->drawInspector(context);
    return;
  }

  // An entity selection wins over an asset one (and replaces it).
  if (context.hasSelection())
    context.selectedAsset = {};
  else
  {
    const sfs::AssetRecord* asset =
        context.assets && context.selectedAsset.valid()
            ? context.assets->find(context.selectedAsset)
            : nullptr;

    if (asset)
    {
      assetDetails(*context.assets, *asset);

      if (asset->kind == sfs::AssetKind::Texture)
        textureSettings(context, *asset);

      if (asset->kind == sfs::AssetKind::Material)
        drawMaterial(context, *asset);

      if (asset->kind == sfs::AssetKind::ScriptableObject)
        drawScriptableObject(context, *asset);

      if (asset->kind == sfs::AssetKind::VisualStyle)
        drawVisualStyle(context, *asset);

      if (asset->kind == sfs::AssetKind::Prefab && ImGui::Button("Edit Prefab"))
        context.openPrefab = asset->id;

      if (asset->kind == sfs::AssetKind::Model)
        modelAnimations(context, *asset);
    }
    else
      ImGui::TextDisabled("Nothing selected");

    return;
  }

  // A copy: buttons below may change the selection (Select Asset clears it).
  const sfs::Entity entity = context.selection;
  sfs::MeshLibrary* meshes =
      context.render ? &context.render->meshes() : nullptr;
  const MeshScene scene{
      meshes,
      context.assets,
      context.render,
      context.scene ? &context.scene->assetStore() : nullptr,
      context.scene ? context.scene->tryGetSystem<sfs::AnimationSystem>()
                    : nullptr,
      context.scriptableObjects,
      context.editingPrefab};

  EditorHistory* history = context.history;

  // Several selected: what they share, edited on them all at once.
  const std::vector<sfs::Entity> selected = context.selected();
  const std::span<const sfs::Entity> others =
      std::span<const sfs::Entity>(selected).subspan(1);

  if (!others.empty())
  {
    ImGui::Text("%zu objects selected", selected.size());
    ImGui::TextDisabled("The components they all have: edits go to every one");
    ImGui::Separator();
  }
  else
  {
    if (!entity.hasComponent<sfs::NameComponent>())
      sfs::Entity(entity).addComponent<sfs::NameComponent>();

    widgets::undoable(history,
                      entity.getComponent<sfs::NameComponent>()->name,
                      [](std::string& name)
                      {
                        widgets::propertyLabel("Name");
                        return widgets::inputText("##name", name);
                      });
    drawModelNode(context, entity);
    ImGui::Separator();

    drawPrefabHeader(context, entity);
  }

  // A script's icons: edit it in the code panel, or find it in Assets.
  const auto withScriptFile = [&](const std::string& script,
                                  std::filesystem::path EditorContext::*request)
  {
    if (!context.project)
      return;

    if (const auto file = scriptFiles::find(context.project->scriptsFolder(),
                                            script,
                                            scriptFiles::Prefer::Source))
      context.*request = *file;
    else
      LOG_ERROR("Can't find " + script + ".cpp or " + script +
                ".h in the scripts folder");
  };
  const ScriptActions scriptActions{
      .edit = [&](const std::string& script)
      { withScriptFile(script, &EditorContext::openText); },
      .reveal = [&](const std::string& script)
      { withScriptFile(script, &EditorContext::revealFile); }};

  // A node-graph material opens in the node editor; a standard one, which
  // the Inspector edits, is selected so it shows there (with Convert to Node
  // Graph). Finding one shows it highlighted in the Assets panel, as a
  // script's is.
  const MaterialActions materialActions{
      .edit =
          [&](const sfs::AssetRecord& material)
      {
        const std::optional<sfs::MaterialAsset> asset =
            context.assets ? materialFiles::read(*context.assets, material)
                           : std::nullopt;

        if (asset && asset->graph)
          context.openMaterial = material.id;
        else
        {
          context.selectedAsset = material.id;
          context.selection = {};
        }
      },
      .reveal =
          [&](const sfs::AssetRecord& material)
      {
        if (context.assets)
          context.revealFile = context.assets->absolutePath(material);
      }};

  const auto overrides = prefabs::overridesOf(context, entity);
  tagsSection(entity, others, overrides, scene, history, m_tagFilter);
  relationshipsSection(context,
                       entity,
                       others,
                       overrides,
                       meshes,
                       scene,
                       m_pickSearch,
                       m_relationFilter,
                       m_newRelation,
                       m_openRelationPicker,
                       [&](const std::string& type, const std::string& field) {
                         m_pendingRevert = {type, field};
                       });

  if (others.empty())
    linkedFromSection(context, entity, m_sources);

  ImGui::Separator();

  for (const TypeInfo& type : sfs::reflect::types().types())
    if (type.kind == sfs::reflect::TypeKind::Component && !type.tag &&
        !type.relation &&
        type.key != sfs::reflect::keyOf<sfs::NameComponent>() &&
        type.component.has(entity) &&
        std::all_of(others.begin(),
                    others.end(),
                    [&](const sfs::Entity& other)
                    { return type.component.has(other); }))
    {
      const auto it = overrides.find(type.key);
      componentSection(
          type,
          entity,
          meshes,
          scene,
          history,
          it != overrides.end() ? &it->second : nullptr,
          [&](const std::string& field) {
            m_pendingRevert = {type.key, field};
          },
          &scriptActions,
          &materialActions,
          others,
          &context,
          &m_pickSearch);
    }

  ImGui::Spacing();
  addTypeButton("Add Component",
                "AddComponent",
                AddKind::Component,
                ImVec2(-1.0f, 0.0f),
                entity,
                scene,
                history,
                m_componentFilter,
                others);

  // Prefab actions rebuild entities: after drawing, not mid-way.
  if (m_pendingRevert)
    prefabs::revertField(
        context, entity, m_pendingRevert->first, m_pendingRevert->second);

  m_pendingRevert.reset();

  if (m_pendingInstanceAction)
  {
    const sfs::Entity root = sfs::SceneSerializer::instanceRootOf(entity);

    if (*m_pendingInstanceAction == InstanceAction::Apply)
      prefabs::apply(context, root);
    else
      prefabs::revert(context, root);
  }

  m_pendingInstanceAction.reset();

  if (!m_pendingReattach.empty())
    prefabs::reattachUnused(context,
                            sfs::SceneSerializer::instanceRootOf(entity),
                            m_pendingReattach);

  m_pendingReattach.clear();

  if (m_pendingRemoveUnused)
    prefabs::removeUnused(context,
                          sfs::SceneSerializer::instanceRootOf(entity),
                          *m_pendingRemoveUnused);

  m_pendingRemoveUnused.reset();
}

void InspectorPanel::drawMaterial(EditorContext& context,
                                  const sfs::AssetRecord& record)
{
  // Read once per selection; every edit saves the file and updates the scene.
  if (m_materialId != record.id)
  {
    m_materialId = record.id;
    m_material = materialFiles::read(*context.assets, record);
  }

  ImGui::SeparatorText("Material");

  if (!m_material || !context.render)
  {
    ImGui::TextDisabled(m_material ? "Open a scene to edit materials"
                                   : "Can't read this material");
    return;
  }

  sfs::MaterialAsset& material = *m_material;
  sfs::MeshLibrary& meshes = context.render->meshes();

  // A node-graph material is edited in its own tab.
  if (material.graph)
  {
    ImGui::TextWrapped(
        "A node-graph material: its look comes from its graph of nodes.");

    if (ImGui::Button("Edit Graph"))
      context.openMaterial = record.id;

    ImGui::SetItemTooltip("Open the graph in its own tab (or double-click the "
                          "material in Assets)");

    if (materialVariants(material, meshes, m_newVariantTag) &&
        materialFiles::write(*context.assets, record, material))
    {
      context.scene->assetStore().forgetMaterial(record.id);
      meshes.reloadMaterial("asset:" + record.id.toString());
    }

    return;
  }

  bool changed = false;
  // Each row's label on the left, its widget (by this hidden id) on the right.
  const auto row = [](const char* label)
  {
    widgets::propertyLabel(label);
    return std::string("##") + label;
  };

  // A terrain material: its layers and splat map.
  if (material.terrain)
  {
    changed |= drawTerrain(context, record, *material.terrain);
    changed |= materialVariants(material, meshes, m_newVariantTag);

    if (changed && materialFiles::write(*context.assets, record, material))
    {
      context.assetFilesChanged = true;
      context.scene->assetStore().forgetMaterial(record.id);
      meshes.reloadMaterial("asset:" + record.id.toString());
    }

    return;
  }

  changed |=
      widgets::colorEdit4(row("Base Colour").c_str(), &material.baseColor.x);
  changed |= textureCombo("Texture", material.baseTexture, meshes);
  changed |=
      ImGui::DragFloat2(row("Tiling").c_str(), &material.tiling.x, 0.05f);
  ImGui::SetItemTooltip(
      "How many times the textures repeat across the surface");
  changed |=
      ImGui::DragFloat2(row("Offset").c_str(), &material.offset.x, 0.01f);
  ImGui::SetItemTooltip("Shifts the textures, in texture widths");
  changed |= ImGui::SliderFloat(
      row("Metallic").c_str(), &material.metallic, 0.0f, 1.0f);
  ImGui::SetItemTooltip("0 for paint, wood, plastic; 1 for bare metal");
  changed |= ImGui::SliderFloat(
      row("Roughness").c_str(), &material.roughness, 0.0f, 1.0f);
  ImGui::SetItemTooltip("0 is mirror-smooth, 1 is matte");
  changed |= textureCombo(
      "Metal/Rough Texture", material.metallicRoughnessTexture, meshes);
  ImGui::SetItemTooltip(
      "Metalness in blue, roughness in green; multiplies the two above");
  changed |= textureCombo("Normal Map", material.normalTexture, meshes);
  ImGui::SetItemTooltip("Bumps and grooves painted as colours (the bluish "
                        "image that comes with many\n"
                        "textures; OpenGL style, green up), so light catches "
                        "detail the mesh doesn't have");

  if (!material.normalTexture.empty())
  {
    changed |= ImGui::DragFloat(row("Bump Strength").c_str(),
                                &material.normalScale,
                                0.01f,
                                0.0f,
                                10.0f);
    ImGui::SetItemTooltip(
        "How deep the normal map's bumps look: 0 is flat, above 1 deeper");
  }

  const char* modes[] = {
      "Opaque", "Cut-out (mask)", "See-through (blend)", "Glow (additive)"};
  int mode = static_cast<int>(material.alphaMode);

  if (ImGui::Combo(row("Transparency").c_str(), &mode, modes, 4))
  {
    material.alphaMode = static_cast<sfs::AlphaMode>(mode);
    changed = true;
  }

  if (material.alphaMode == sfs::AlphaMode::Mask)
    changed |= ImGui::SliderFloat(
        row("Cutoff").c_str(), &material.alphaCutoff, 0.0f, 1.0f);
  else if (sfs::isSeeThrough(material.alphaMode))
    ImGui::TextDisabled(
        "Opacity is the base colour's alpha, times the texture's");

  // Or work it out with nodes: the same look to start from.
  ImGui::Spacing();

  if (ImGui::Button("Convert to Node Graph"))
  {
    material.graph = material.toGraph();
    changed = true;
    context.openMaterial = record.id;
  }

  ImGui::SetItemTooltip(
      "Make this material a node graph, to build its look from nodes (noise, "
      "masks,\n"
      "glow, ...). It looks the same until you change the graph.");
  ImGui::SameLine();

  if (ImGui::Button("Convert to Terrain"))
  {
    // Its texture as the first layer, tiled about every 4 m.
    sfs::TerrainAsset terrain;
    sfs::TerrainLayerAsset first;
    first.name = "Ground";
    first.baseTexture = material.baseTexture;
    first.normalTexture = material.normalTexture;
    first.tint = glm::vec3(material.baseColor);
    first.roughness = material.roughness;
    first.normalScale = material.normalScale;
    terrain.layers.push_back(first);
    material.terrain = terrain;
    material.alphaMode = sfs::AlphaMode::Opaque;
    changed = true;
  }

  ImGui::SetItemTooltip(
      "Make this a terrain material: ground layers (grass, dirt, a path, "
      "rock) laid\nover the world from above without repeating, blended by "
      "a splat map you\npaint with the Terrain brush (T) on a mesh drawn "
      "with it.");

  changed |= materialVariants(material, meshes, m_newVariantTag);

  if (changed && materialFiles::write(*context.assets, record, material))
  {
    context.assetFilesChanged = true; // its preview
    const std::string name = "asset:" + record.id.toString();
    context.scene->assetStore().forgetMaterial(record.id);
    meshes.reloadMaterial(name);
  }
}

void InspectorPanel::drawModelNode(EditorContext& context,
                                   const sfs::Entity& entity)
{
  const ModelNodes* model = modelNodesOf(context, entity);

  if (!model)
    return;

  const uint32_t id = entity.getComponent<const sfs::PrefabLinkComponent>()->id;
  const auto node =
      std::find_if(model->nodes.begin(),
                   model->nodes.end(),
                   [&](const sfs::ModelNode& each) { return each.id == id; });

  if (node == model->nodes.end())
  {
    ImGui::TextDisabled("Node %u: not in the model file now", id);
    return;
  }

  const std::size_t index =
      static_cast<std::size_t>(node - model->nodes.begin());
  ImGui::TextDisabled("Node %u  %s", id, model->paths[index].c_str());
  ImGui::SetItemTooltip("Its id in the model, made from its name path: "
                        "renaming it (or a node above it) in the source file "
                        "gives it a new one");
  const std::size_t sharing = static_cast<std::size_t>(std::count_if(
      model->nodes.begin(),
      model->nodes.end(),
      [&](const sfs::ModelNode& each)
      { return each.parent == node->parent && each.name == node->name; }));

  if (sharing > 1)
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.45f, 1.0f),
                       "%zu siblings share this name; its id follows their "
                       "order in the model file.",
                       sharing);
}

void InspectorPanel::drawPrefabHeader(EditorContext& context,
                                      const sfs::Entity& entity)
{
  if (sfs::MissingPrefabComponent* missingPrefab =
          entity.getComponent<sfs::MissingPrefabComponent>())
  {
    ImGui::TextColored(
        ImGui::ColorConvertU32ToFloat4(theme::kMissing), "Missing prefab");
    ImGui::TextWrapped("%s", missingPrefab->entry.value("$prefab", "").c_str());
    ImGui::TextDisabled("Kept as saved until its prefab is back");
    ImGui::Separator();
    return;
  }

  const sfs::Entity root = sfs::SceneSerializer::instanceRootOf(entity);
  const auto* instance =
      root.getComponent<const sfs::PrefabInstanceComponent>();

  if (!instance)
    return;

  const std::string name = instance->prefab;
  const sfs::AssetRecord* record = prefabs::recordOf(context, name);

  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::kAccent),
                     entity == root ? "Prefab" : "Part of prefab");
  ImGui::SameLine();
  ImGui::TextUnformatted(prefabs::label(context, name).c_str());

  if (entity != root)
  {
    if (ImGui::SmallButton("Select Instance"))
      context.selection = root;

    ImGui::Separator();
    return;
  }

  const bool canApply = record && record->kind == sfs::AssetKind::Prefab;
  ImGui::BeginDisabled(!canApply);

  if (ImGui::SmallButton("Edit"))
    context.openPrefab = record->id;

  ImGui::EndDisabled();
  ImGui::SetItemTooltip("Edit the prefab in its own tab");
  ImGui::SameLine();

  if (record && ImGui::SmallButton("Select Asset"))
  {
    context.selectedAsset = record->id;
    context.revealAsset = record->id;
    context.selection = {};
  }

  ImGui::SetItemTooltip("Show the prefab in the Assets panel");
  ImGui::SameLine();
  ImGui::BeginDisabled(!canApply);

  if (ImGui::SmallButton("Apply"))
    m_pendingInstanceAction = InstanceAction::Apply;

  ImGui::EndDisabled();
  ImGui::SetItemTooltip(
      canApply ? "Write this copy's changes into the prefab: every copy updates"
               : "A model's own content can't be changed; make a prefab of it "
                 "first");
  ImGui::SameLine();

  if (ImGui::SmallButton("Revert"))
    m_pendingInstanceAction = InstanceAction::Revert;

  ImGui::SetItemTooltip("Drop this copy's changes (it stays where it is)");
  drawUnusedOverrides(context, root);
  ImGui::Separator();
}

void InspectorPanel::drawScriptableObject(EditorContext& context,
                                          const sfs::AssetRecord& record)
{
  // Read once per selection; every edit saves the file, and the scene reads
  // it again.
  if (m_scriptableId != record.id)
  {
    m_scriptableId = record.id;
    m_data = scriptableObjectFiles::read(*context.assets, record);
  }

  if (!m_data)
    return;

  const std::string typeName = m_data->value("type", std::string());
  const TypeInfo* type = sfs::reflect::types().find(typeName);

  if (!type || type->kind != sfs::reflect::TypeKind::ScriptableObject)
  {
    ImGui::SeparatorText(typeName.c_str());
    ImGui::TextDisabled(
        "Build the scripts (Ctrl+B) to edit a %s", typeName.c_str());
    return;
  }

  // Edited through a scratch object of the type, so its widgets are the
  // components' ones.
  sfs::MeshLibrary* meshes =
      context.render ? &context.render->meshes() : nullptr;
  const std::unique_ptr<void, void (*)(void*)> object(
      type->scriptable.create(), type->scriptable.destroy);
  const sfs::SceneSerializer serializer(sfs::reflect::types(), meshes);
  const nlohmann::json fields =
      m_data->value("fields", nlohmann::json::object());
  serializer.loadObject(*type, object.get(), fields);
  const nlohmann::json before = serializer.saveObject(*type, object.get());

  ImGui::SeparatorText(type->displayName.c_str());

  // A state machine is laid out on its own board.
  if (typeName == sfs::reflect::keyOf<sfs::AnimatorController>())
  {
    if (ImGui::Button("Open State Graph", ImVec2(-FLT_MIN, 0.0f)))
      context.openAnimatorGraph = record.id;

    ImGui::SetItemTooltip("Its states and transitions on a board, with a "
                          "preview on the character selected in the scene");
  }

  // A derived type's fields come level by level, its bases' first, each
  // level under its type's name.
  std::string level = type->key;

  for (const FieldInfo& field : type->fields)
  {
    if (!type->base.empty() && field.owner != level)
    {
      level = field.owner;
      const TypeInfo* owner = sfs::reflect::types().find(level);
      ImGui::TextDisabled(
          "%s", owner ? owner->displayName.c_str() : level.c_str());
    }

    ImGui::PushID(field.name.c_str());
    fieldWidget(field,
                object.get(),
                FieldDraw{.meshes = meshes,
                          .assets = context.assets,
                          .scriptableObjects = context.scriptableObjects},
                {});
    ImGui::PopID();
  }

  if (type->fields.empty())
    ImGui::TextDisabled("No editable fields");

  const nlohmann::json after = serializer.saveObject(*type, object.get());

  if (after != before &&
      scriptableObjectFiles::write(*context.assets, record, typeName, after))
  {
    (*m_data)["fields"] = after;
    context.assets->noteWritten(record.id);

    if (context.scriptableObjects)
      context.scriptableObjects->forget(record.id);
  }
}

bool InspectorPanel::drawTerrain(EditorContext& context,
                                 const sfs::AssetRecord& record,
                                 sfs::TerrainAsset& terrain)
{
  sfs::MeshLibrary& meshes = context.render->meshes();
  bool changed = false;
  const auto row = [](const char* label)
  {
    widgets::propertyLabel(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    return std::string("##") + label;
  };
  ImGui::TextWrapped("A terrain: ground layers laid over the world from above, "
                     "blended by a splat map. Paint it with "
                     "the Terrain brush (T) on a mesh drawn with it.");

  changed |= textureCombo("Splat Map", terrain.splatMap, meshes);
  ImGui::SetItemTooltip("Where each layer is, over the mesh's UVs: red, green, "
                        "blue and alpha paint layers 2-5 over "
                        "the first");

  if (terrain.splatMap.empty())
  {
    widgets::propertyLabel("");

    if (ImGui::Button("New Splat Map"))
    {
      const std::string made =
          materialFiles::createSplatMap(*context.assets,
                                        record.path.parent_path(),
                                        record.path.stem().string() + " Splat");

      if (!made.empty())
      {
        terrain.splatMap = made;
        changed = true;
        context.assetFilesChanged = true;
      }
    }

    ImGui::SetItemTooltip("A blank 1024 x 1024 map beside the material: all "
                          "the first layer, to paint over");
  }

  changed |= ImGui::SliderFloat(
      row("Blend Sharpness").c_str(), &terrain.blendSharpness, 0.0f, 1.0f);
  ImGui::SetItemTooltip("How layers meet: 0 a soft cross-fade, toward 1 a "
                        "crisp edge where the higher layer (its "
                        "texture's alpha) pokes through");
  changed |= widgets::propertyCheckbox("Anti-Tiling", &terrain.antiTiling);
  ImGui::SetItemTooltip("Break each layer's repeats up: three randomly shifted "
                        "and turned copies, blended on a hex "
                        "grid (a little more costly)");
  changed |= ImGui::SliderFloat(
      row("Variation").c_str(), &terrain.variation, 0.0f, 0.5f);
  ImGui::SetItemTooltip("How much the brightness drifts over tens of metres, "
                        "so a field isn't uniform");

  if (std::any_of(terrain.layers.begin(),
                  terrain.layers.end(),
                  [](const auto& layer) { return layer.triplanar; }))
  {
    changed |= ImGui::SliderFloat(row("Triplanar Sharpness").c_str(),
                                  &terrain.triplanarSharpness,
                                  0.0f,
                                  1.0f);
    ImGui::SetItemTooltip("How triplanar layers switch between their side and "
                          "top projections on steep ground: 0 a "
                          "wide blend, toward 1 a crisp switch");
  }

  changed |= widgets::propertyCheckbox("Puddles", &terrain.puddles);
  ImGui::SetItemTooltip("Rain water collects in the mesh's low spots as the "
                        "`puddles` global shader parameter rises "
                        "(worked out from its heights in the background)");

  if (terrain.puddles)
  {
    float depth = terrain.puddleDepth * 100.0f;

    if (ImGui::SliderFloat(
            row("Puddle Depth").c_str(), &depth, 0.5f, 25.0f, "%.1f cm"))
    {
      terrain.puddleDepth = depth / 100.0f;
      changed = true;
    }

    ImGui::SetItemTooltip(
        "How deep water stands in a low spot when the puddles are full, above "
        "its lowest point (or "
        "to its brim, if shallower): a big basin holds a puddle, not a lake");
    float relief = terrain.microRelief * 100.0f;

    if (ImGui::SliderFloat(
            row("Micro Relief").c_str(), &relief, 0.0f, 15.0f, "%.1f cm"))
    {
      terrain.microRelief = relief / 100.0f;
      changed = true;
    }

    ImGui::SetItemTooltip(
        "Shallow dips this deep scattered over the ground (drawn only, not "
        "geometry), so flat "
        "ground has low spots for puddles too; by each layer's Puddles");

    if (terrain.microRelief > 0.0f)
    {
      changed |= ImGui::DragFloat(row("Dip Size").c_str(),
                                  &terrain.microReliefSize,
                                  0.05f,
                                  0.5f,
                                  20.0f,
                                  "%.2f m");
      ImGui::SetItemTooltip("About how wide the micro relief's dips are");
    }
  }

  changed |= widgets::propertyCheckbox("Deformable", &terrain.deformable);
  ImGui::SetItemTooltip("Pressed in where things with a Deformer go over it "
                        "(tyre tracks, ruts, footprints): real "
                        "geometry near the camera, parallax further off");

  std::optional<std::size_t> removed;

  for (std::size_t i = 0; i < terrain.layers.size(); ++i)
  {
    sfs::TerrainLayerAsset& layer = terrain.layers[i];
    ImGui::PushID(static_cast<int>(i));
    static constexpr const char* CHANNELS[] = {
        "everywhere", "red", "green", "blue", "alpha"};
    const std::string title = std::to_string(i + 1) + ": " +
                              (layer.name.empty() ? "Layer" : layer.name) +
                              " (" + CHANNELS[std::min<std::size_t>(i, 4)] +
                              ")###layer";

    if (ImGui::CollapsingHeader(title.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
      widgets::propertyLabel("Name");
      ImGui::SetNextItemWidth(-FLT_MIN);
      changed |= widgets::inputText("##name", layer.name);
      changed |= textureCombo("Colour", layer.baseTexture, meshes);
      ImGui::SetItemTooltip("Its colour; the alpha is its height, which layers "
                            "blend by (opaque: flat)");
      changed |= textureCombo("Normal Map", layer.normalTexture, meshes);

      if (!layer.normalTexture.empty())
        changed |= ImGui::SliderFloat(
            row("Bump Strength").c_str(), &layer.normalScale, 0.0f, 3.0f);

      changed |= textureCombo("Roughness Map", layer.roughnessTexture, meshes);
      ImGui::SetItemTooltip("Green x Roughness (none: Roughness all over)");
      changed |= widgets::colorEdit3(row("Tint").c_str(), &layer.tint.x);
      changed |= ImGui::DragFloat(row("Tile Size").c_str(),
                                  &layer.tileSize,
                                  0.05f,
                                  0.1f,
                                  100.0f,
                                  "%.2f m");
      ImGui::SetItemTooltip("World units across one repeat of its textures");
      changed |= ImGui::SliderFloat(
          row("Roughness").c_str(), &layer.roughness, 0.0f, 1.0f);
      changed |=
          ImGui::SliderFloat(row("Grass").c_str(), &layer.grass, 0.0f, 1.0f);
      ImGui::SetItemTooltip(
          "How much of a grass field on the mesh grows over it (0: bare)");
      changed |=
          ImGui::SliderFloat(row("Meadow").c_str(), &layer.meadow, 0.0f, 1.0f);
      ImGui::SetItemTooltip("How much it reads as grass from afar, past the "
                            "blades: patchy colour, a soft "
                            "sheen and bands rolling with the wind");
      changed |= widgets::propertyCheckbox("Triplanar", &layer.triplanar);
      ImGui::SetItemTooltip(
          "Also lay its textures from the sides where the ground is steep "
          "(cliffs, rock), so they "
          "don't stretch down the slope (costs a second set of samples there)");

      if (terrain.puddles)
      {
        changed |= ImGui::SliderFloat(
            row("Puddles").c_str(), &layer.puddles, 0.0f, 1.0f);
        ImGui::SetItemTooltip("How readily water pools on it: its share of the "
                              "micro relief, and how full its low "
                              "spots get (dirt and paths 1, a meadow hardly)");
      }

      if (terrain.layers.size() > 1)
      {
        widgets::propertyLabel("");

        if (ImGui::Button("Remove Layer"))
          removed = i;
      }
    }

    ImGui::PopID();
  }

  if (removed)
  {
    terrain.layers.erase(terrain.layers.begin() +
                         static_cast<std::ptrdiff_t>(*removed));
    changed = true;
  }

  if (terrain.layers.size() < sfs::kMaxTerrainLayers &&
      ImGui::Button("Add Layer"))
  {
    terrain.layers.push_back(
        {.name = "Layer " + std::to_string(terrain.layers.size() + 1)});
    changed = true;
  }

  return changed;
}

void InspectorPanel::drawUnusedOverrides(EditorContext& context,
                                         const sfs::Entity& root)
{
  // Read from the instance again only when it or the scene changes.
  const uint64_t revision = context.history ? context.history->revision() : 0;

  if (m_unused.root != root || m_unused.revision != revision)
  {
    m_unused = UnusedList{root, revision, unusedOverrides::of(root), {}, false};

    for (const unusedOverrides::Unused& item : m_unused.items)
    {
      std::string what;

      switch (item.kind)
      {
      case unusedOverrides::Unused::Kind::Override:
        what = "Overrides " + item.path;

        if (item.value.is_object())
        {
          std::string components;

          for (const auto& [type, fields] : item.value.items())
            components += (components.empty() ? "" : ", ") + type;

          what += " (" + components + ")";
        }

        break;
      case unusedOverrides::Unused::Kind::Removed:
        what = "Removes " + item.path;
        break;
      case unusedOverrides::Unused::Kind::Added:
        what = "Adds an entity under " + item.path;
        break;
      }

      m_unused.labels.push_back(std::move(what));
    }

    if (!m_unused.items.empty())
      for (const sfs::PrefabLinkComponent& prefabLink :
           sfs::hierarchy::descendants<const sfs::PrefabLinkComponent>(root))
        if ((prefabLink.id & sfs::kModelNodeIdBit) != 0)
        {
          m_unused.modelNodes = true;
          break;
        }
  }

  if (m_unused.items.empty())
    return;

  // A nested instance's are the prefab's that holds it: edited there.
  const sfs::Entity holder = sfs::SceneSerializer::entryRootOf(root);
  const bool editable = holder == root || !holder.isValid();

  ImGui::SeparatorText("Unused overrides");
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextDisabled(
      "Saved changes naming entities its prefab no longer has (a model node "
      "renamed or deleted in its source file): kept, unused, until they're "
      "reattached or removed.");

  if (const auto* holding =
          holder.getComponent<const sfs::PrefabInstanceComponent>();
      !editable && holding)
    ImGui::TextDisabled("They're %s's: edit that prefab to reattach them.",
                        prefabs::label(context, holding->prefab).c_str());

  ImGui::PopTextWrapPos();

  for (std::size_t i = 0; i < m_unused.items.size(); ++i)
  {
    const unusedOverrides::Unused& item = m_unused.items[i];
    ImGui::PushID(static_cast<int>(i));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(m_unused.labels[i].c_str());

    if (!item.value.is_null() && ImGui::BeginItemTooltip())
    {
      ImGui::TextUnformatted(item.value.dump(2).c_str());
      ImGui::EndTooltip();
    }

    if (editable)
    {
      ImGui::SameLine();

      if (ImGui::SmallButton("Reattach to..."))
      {
        m_renamedFrom.clear();
        ImGui::OpenPopup("reattach");
      }

      ImGui::SetItemTooltip("Point it at an entity the instance has now");
      ImGui::SameLine();

      if (ImGui::SmallButton("Remove"))
        m_pendingRemoveUnused = item;

      ImGui::SetItemTooltip("Drop it");
    }

    if (ImGui::BeginPopup("reattach"))
    {
      ImGui::TextUnformatted(("Reattach " + item.path + " to:").c_str());

      // Only a model's nodes are renamed in a source file.
      if (m_unused.modelNodes)
      {
        widgets::propertyLabel("Renamed from");
        widgets::inputText("##renamedFrom", m_renamedFrom);
        ImGui::SetItemTooltip(
            "If a model node was renamed: its old name. Then the one you pick "
            "and everything below it take what their old ids had");
      }

      ImGui::Separator();
      std::optional<sfs::Entity> picked;
      pickTree(root, {}, picked);

      if (picked)
      {
        if (m_renamedFrom.empty())
        {
          if (const std::optional<std::string> path =
                  sfs::SceneSerializer::pathInInstance(*picked, root))
            m_pendingReattach = {{item.path, *path}};
          else
            LOG_WARN(entityLabel(*picked) +
                     " was added to the instance, so its saved changes can't "
                     "name it");
        }
        else if (const ModelNodes* model = modelNodesOf(context, *picked))
        {
          m_pendingReattach = unusedOverrides::renamedNodeMoves(
              root, *picked, m_renamedFrom, model->nodes, model->paths);

          if (m_pendingReattach.empty())
            LOG_WARN("No unused override names '" + m_renamedFrom + "' (as " +
                     entityLabel(*picked) + "'s old name) or a node below it");
        }
        else
          LOG_WARN(entityLabel(*picked) +
                   " isn't a model's node: pick the renamed node itself");

        ImGui::CloseCurrentPopup();
      }

      ImGui::EndPopup();
    }

    ImGui::PopID();
  }
}

void InspectorPanel::drawVisualStyle(EditorContext& context,
                                     const sfs::AssetRecord& record)
{
  // Read once per selection; every edit saves the file and, if the scene
  // uses the style, shows in it at once.
  if (m_styleId != record.id)
  {
    m_styleId = record.id;
    m_style = context.scene ? context.scene->assetStore().visualStyle(record.id)
                            : std::nullopt;
  }

  ImGui::SeparatorText("Visual Style");

  if (!m_style || !context.render)
  {
    ImGui::TextDisabled(m_style ? "Open a scene to edit visual styles"
                                : "Can't read this visual style");
    return;
  }

  sfs::RenderSystem& render = *context.render;
  const std::string name = "asset:" + record.id.toString();
  const bool inUse = render.visualStyleName() == name;

  if (inUse)
    ImGui::TextDisabled("The scene's look: edits show at once");
  else if (ImGui::Button("Use in Scene"))
    context.history->change([&] { render.setVisualStyle(name); });

  if (!inUse)
    ImGui::SetItemTooltip("Make it the scene's visual style (Scene Settings > "
                          "Look), to see edits as they're made");

  bool changed = lookWidgets::visualStyle(*m_style);

  // Materials drawn as others while it's on, by name: also those a game makes
  // in code (its painted ground, say), which have no variants of their own.
  ImGui::SeparatorText("Material Overrides");
  ImGui::TextDisabled("Draw a material (by name, a game's own too) as another");
  sfs::MeshLibrary& meshes = render.meshes();
  const auto materials = meshes.availableMaterials();
  std::optional<std::string> removed;

  for (auto& [from, to] : m_style->materials)
  {
    ImGui::PushID(from.c_str());
    widgets::propertyLabel(from.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN - ImGui::GetFrameHeight() -
                            ImGui::GetStyle().ItemSpacing.x);
    std::string preview = to;

    for (const auto& [candidate, label] : materials)
      if (candidate == to)
        preview = label;

    if (ImGui::BeginCombo("##override", preview.c_str()))
    {
      for (const auto& [candidate, label] : materials)
        if (ImGui::Selectable(label.c_str(), candidate == to))
        {
          to = candidate;
          changed = true;
        }

      ImGui::EndCombo();
    }

    ImGui::SameLine();

    if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0.0f)))
      removed = from;

    ImGui::PopID();
  }

  if (removed)
  {
    m_style->materials.erase(*removed);
    changed = true;
  }

  widgets::propertyLabel("Add Override");
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
  widgets::inputText("##overrideName", m_newOverrideName);
  ImGui::SetItemTooltip("The material's name, as an entity's material slot has "
                        "it (e.g. asset:..., or a game's "
                        "own such as game:ground-paint)");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::BeginDisabled(m_newOverrideName.empty() ||
                       m_style->materials.contains(m_newOverrideName));

  if (ImGui::BeginCombo("##overrideMaterial", "Material..."))
  {
    for (const auto& [candidate, label] : materials)
      if (ImGui::Selectable(label.c_str()))
      {
        m_style->materials[m_newOverrideName] = candidate;
        m_newOverrideName.clear();
        changed = true;
      }

    ImGui::EndCombo();
  }

  ImGui::EndDisabled();

  if (changed)
  {
    const std::filesystem::path file = context.assets->absolutePath(record);

    if (!sfs::writeFileAtomically(file, m_style->toJson().dump(2) + "\n"))
      LOG_ERROR("Can't write the visual style " + record.path.generic_string());

    if (render.visualStyleName() == name)
      render.setVisualStyle(name, *m_style);
  }
}

const InspectorPanel::ModelNodes*
InspectorPanel::modelNodesOf(EditorContext& context, const sfs::Entity& entity)
{
  const auto* link = entity.getComponent<const sfs::PrefabLinkComponent>();

  if (!context.assets || !link || (link->id & sfs::kModelNodeIdBit) == 0)
    return nullptr;

  const sfs::Entity model = sfs::SceneSerializer::instanceRootOf(entity);
  const auto* instance =
      model.getComponent<const sfs::PrefabInstanceComponent>();

  if (!instance || model == entity)
    return nullptr;

  const sfs::AssetRecord* record = prefabs::recordOf(context, instance->prefab);

  if (!record || record->kind != sfs::AssetKind::Model)
    return nullptr;

  // Read once per model, even when it can't be (then it has no nodes), and
  // again when its file changes: looked at once a second, not every frame.
  const double now = ImGui::GetTime();

  if (m_modelNodes && m_modelNodes->model == record->id &&
      now - m_modelNodes->checked < 1.0)
    return m_modelNodes->nodes.empty() ? nullptr : &*m_modelNodes;

  const std::filesystem::path file = context.assets->absolutePath(*record);
  std::error_code error;
  const std::filesystem::file_time_type written =
      std::filesystem::last_write_time(file, error);

  if (!m_modelNodes || m_modelNodes->model != record->id ||
      m_modelNodes->written != written)
  {
    m_modelNodes = ModelNodes{record->id, written, now, {}, {}};

    if (std::optional<std::vector<sfs::ModelNode>> nodes =
            sfs::importModelNodes(
                file,
                sfs::ModelImportSettings::fromJson(record->settings),
                &m_modelNodes->paths))
      m_modelNodes->nodes = std::move(*nodes);
  }

  m_modelNodes->checked = now;
  return m_modelNodes->nodes.empty() ? nullptr : &*m_modelNodes;
}

bool drawReflectedFields(EditorContext& context,
                         std::string_view typeName,
                         void* object,
                         std::initializer_list<std::string_view> skip)
{
  const TypeInfo* type = sfs::reflect::types().find(typeName);

  if (!type || !object)
    return false;

  sfs::MeshLibrary* meshes =
      context.render ? &context.render->meshes() : nullptr;

  for (const FieldInfo& field : type->fields)
  {
    if (std::find(skip.begin(), skip.end(), field.name) != skip.end())
      continue;

    ImGui::PushID(field.name.c_str());
    fieldWidget(field,
                object,
                FieldDraw{.meshes = meshes,
                          .assets = context.assets,
                          .scriptableObjects = context.scriptableObjects},
                {});
    ImGui::PopID();
  }

  return true;
}
