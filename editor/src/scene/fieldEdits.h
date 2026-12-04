#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/reflection/reflection.h"
#include "history/editorHistory.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The editing logic behind the Inspector's field widgets that isn't drawing:
// list edits, how enums and lists are labelled, what a prefab picker offers,
// and the paths a prefab
// instance's overrides of nested struct fields are named by.
namespace fieldEdits
{

/** One change to a list, as the Inspector makes it. */
enum class ListOp : uint8_t
{
  Add,         // a default-made item at the end
  InsertAbove, // a default-made item at `index`
  Duplicate,   // a copy of item `index` after it
  Remove,      // item `index` taken out
  Move,        // item `index` moved to `to`, the items between shifting over
};

/** A list edit: what it does, and to which item. */
struct ListEdit
{
  /** What it does. */
  ListOp op = ListOp::Add;
  /** The item it's about (Add: ignored). */
  std::size_t index = 0;
  /** Move: where the item ends up. */
  std::size_t to = 0;
};

/**
 * Makes a list edit on a std::vector or a JSON array. An index out of range
 * changes nothing.
 *
 * @param items the list
 * @param edit what to do
 * @return whether the list changed
 */
template <typename Items>
bool applyListEdit(Items& items, const ListEdit& edit)
{
  using Item = typename Items::value_type;
  const std::size_t count = items.size();
  const auto at = [&](std::size_t i)
  { return items.begin() + static_cast<std::ptrdiff_t>(i); };

  switch (edit.op)
  {
  case ListOp::Add:
    items.insert(items.end(), Item{});
    return true;
  case ListOp::InsertAbove:
    if (edit.index > count)
      return false;

    items.insert(at(edit.index), Item{});
    return true;
  case ListOp::Duplicate:
  {
    if (edit.index >= count)
      return false;

    const Item copy = items[edit.index];
    items.insert(at(edit.index + 1), copy);
    return true;
  }
  case ListOp::Remove:
    if (edit.index >= count)
      return false;

    items.erase(at(edit.index));
    return true;
  case ListOp::Move:
    if (edit.index >= count || edit.to >= count || edit.index == edit.to)
      return false;

    if (edit.index < edit.to)
      std::rotate(at(edit.index), at(edit.index + 1), at(edit.to + 1));
    else
      std::rotate(at(edit.to), at(edit.index), at(edit.index + 1));

    return true;
  }

  return false;
}

/**
 * Makes a list edit on a list field: a List (through its ListOps), an
 * AssetRefList or an EntityList. A std::array's items are fixed slots, so it
 * takes no edit.
 *
 * @param field the field
 * @param object the object holding it
 * @param edit what to do
 * @return whether the list changed (false for a field that isn't a list, or
 *         is an array)
 */
bool applyListEdit(const sfs::reflect::FieldInfo& field,
                   void* object,
                   const ListEdit& edit);

/**
 * Runs `change` as one undo step.
 *
 * @param history where the step is recorded; null: `change` just runs
 * @param change the edit
 */
template <typename Change>
void asOneStep(EditorHistory* history, Change&& change)
{
  if (history)
    history->change(change);
  else
    change();
}

/**
 * Makes a list edit on a list field as one undo step, with whatever else must
 * change with it (an entity list's kept references) in the same step.
 *
 * @param history where the step is recorded; null: the edit is just made
 * @param field the list field
 * @param object the object holding it
 * @param edit what to do
 * @param alongside run in the same step after the edit; may be empty
 * @return whether the list changed
 */
inline bool editList(EditorHistory* history,
                     const sfs::reflect::FieldInfo& field,
                     void* object,
                     const ListEdit& edit,
                     const std::function<void()>& alongside = {})
{
  bool changed = false;
  const auto make = [&]
  {
    changed = applyListEdit(field, object, edit);

    if (changed && alongside)
      alongside();
  };

  asOneStep(history, make);
  return changed;
}

/**
 * How many items a list field holds: a List, an AssetRefList or an
 * EntityList (0 for any other field).
 */
std::size_t listSize(const sfs::reflect::FieldInfo& field, void* object);

/**
 * What a PrefabRef field's picker offers: the project's prefabs, then its
 * models (each a prefab of its node tree), each group by name, then path.
 *
 * @param assets the project's catalogue
 * @param out where they go, replacing what was there
 */
void prefabChoices(const sfs::AssetDatabase& assets,
                   std::vector<const sfs::AssetRecord*>& out);

/**
 * What a PrefabRef field's closed picker reads: "None", the prefab's file name
 * without its extension, or "Missing" when the catalogue has no prefab or
 * model of that id.
 *
 * @param prefab the field's value
 * @param assets the project's catalogue (null: any prefab set is missing)
 * @return the text
 */
std::string prefabPreview(const sfs::PrefabRef& prefab,
                          const sfs::AssetDatabase* assets);

/**
 * Whether a dropdown lists one of an enum's values: each value is listed once,
 * by its first name (an alias, a value's old name, is left out).
 *
 * @param info  the enum
 * @param value one of its values
 * @return true if it's listed
 */
bool shown(const sfs::reflect::EnumInfo& info,
           const sfs::reflect::EnumValue& value);

/**
 * What an EnumSet's closed dropdown reads: the names of its values in
 * declaration order ("Inward, Outward"), "None" or "All". A bit no value
 * names shows as its number.
 *
 * @param info    the enum
 * @param bits    the set's bits (bit i: the value i)
 * @param preview where it's written, replacing what was there (a buffer kept
 *                between frames allocates nothing once it's grown)
 */
void setPreview(const sfs::reflect::EnumInfo& info,
                uint64_t bits,
                std::string& preview);

/**
 * A list item's name: a struct's first string field's value, if it has one
 * and it isn't empty. Without one, the item is labelled "Item N".
 *
 * @param element the list's item field
 * @param item the item's address
 * @return the name, in the item; null if it has none
 */
const std::string* itemName(const sfs::reflect::FieldInfo& element, void* item);

/**
 * Whether a value struct is drawn on one row, its fields side by side,
 * rather than as a foldout: it has two or three fields, each a kind that
 * fits a row (a number, a vector, a plain string, an enum or a set, an asset
 * reference), and no attributes that ask for a widget of their own.
 */
bool compactStruct(const sfs::reflect::TypeInfo& type);

/**
 * How much of a compact struct's row a field gets, relative to the others: a
 * vector of three or four, or a rotation, twice a single value's share.
 */
float compactShare(const sfs::reflect::FieldInfo& field);

/**
 * A nested struct field's path below its component: "top", "top/angle".
 *
 * @param parent the enclosing struct field's path; empty at the top
 * @param field the field's name
 * @return the path
 */
std::string fieldPath(std::string_view parent, std::string_view field);

/**
 * The paths of the fields a component's override names: each field's name
 * and, where a nested struct is patched field by field, each of its fields'
 * paths below it ("top", "top/angle"). A list is replaced whole, so it's one
 * path.
 *
 * @param fields a component's override (a JSON merge patch)
 * @param out where the paths go
 */
void overridePaths(const nlohmann::json& fields, std::set<std::string>& out);

/**
 * Takes one path out of a component's override, and any struct's patch it
 * leaves empty.
 *
 * @param fields a component's override (a JSON merge patch)
 * @param path a field's path ("top/angle")
 * @return whether it was there
 */
bool erasePath(nlohmann::json& fields, std::string_view path);

} // namespace fieldEdits
