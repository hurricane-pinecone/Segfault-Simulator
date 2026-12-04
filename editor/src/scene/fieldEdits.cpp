#include "scene/fieldEdits.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/reflection/reflection.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace fieldEdits
{

namespace
{
using sfs::reflect::FieldInfo;
using sfs::reflect::FieldKind;

// Whether a field fits one row of a compact struct.
bool fitsRow(const FieldInfo& field)
{
  const sfs::reflect::FieldAttributes& attributes = field.attributes;

  if (attributes.script || attributes.texture || attributes.material ||
      attributes.materials || !attributes.showIf.empty())
    return false;

  switch (field.kind)
  {
  case FieldKind::Int:
  case FieldKind::UInt:
  case FieldKind::Float:
  case FieldKind::String:
  case FieldKind::Vec2:
  case FieldKind::Vec3:
  case FieldKind::Vec4:
  case FieldKind::Quat:
  case FieldKind::Enum:
  case FieldKind::EnumSet:
  case FieldKind::AssetRef:
  case FieldKind::Prefab:
    return true;
  default:
    return false;
  }
}

void collectPaths(const nlohmann::json& fields,
                  const std::string& parent,
                  std::set<std::string>& out)
{
  for (const auto& [name, value] : fields.items())
  {
    const std::string path = fieldPath(parent, name);
    out.insert(path);

    if (value.is_object())
      collectPaths(value, path, out);
  }
}
} // namespace

bool applyListEdit(const FieldInfo& field, void* object, const ListEdit& edit)
{
  switch (field.kind)
  {
  case FieldKind::List:
    break;
  case FieldKind::AssetRefList:
    return applyListEdit(field.in<sfs::AssetRefListBase>(object).assets, edit);
  case FieldKind::EntityList:
    return applyListEdit(field.in<std::vector<sfs::Entity>>(object), edit);
  default:
    return false;
  }

  const sfs::reflect::ListOps& ops = *field.list;
  void* list = field.address(object);
  const std::size_t count = ops.size(list);

  // An array's length never changes, and its items are slots: none moves.
  if (ops.fixedSize != 0)
    return false;

  switch (edit.op)
  {
  case ListOp::Add:
    ops.resize(list, count + 1);
    return true;
  case ListOp::InsertAbove:
    if (edit.index > count)
      return false;

    ops.insert(list, edit.index);
    return true;
  case ListOp::Duplicate:
    if (edit.index >= count)
      return false;

    ops.duplicate(list, edit.index);
    return true;
  case ListOp::Remove:
    if (edit.index >= count)
      return false;

    ops.erase(list, edit.index);
    return true;
  case ListOp::Move:
    if (edit.index >= count || edit.to >= count || edit.index == edit.to)
      return false;

    ops.move(list, edit.index, edit.to);
    return true;
  }

  return false;
}

std::size_t listSize(const FieldInfo& field, void* object)
{
  switch (field.kind)
  {
  case FieldKind::List:
    return field.list->size(field.address(object));
  case FieldKind::AssetRefList:
    return field.in<sfs::AssetRefListBase>(object).assets.size();
  case FieldKind::EntityList:
    return field.in<std::vector<sfs::Entity>>(object).size();
  default:
    return 0;
  }
}

void prefabChoices(const sfs::AssetDatabase& assets,
                   std::vector<const sfs::AssetRecord*>& out)
{
  out.clear();

  for (const sfs::AssetRecord& record : assets.records())
    if (sfs::isPrefabKind(record.kind) && record.id.valid())
      out.push_back(&record);

  std::sort(out.begin(),
            out.end(),
            [](const sfs::AssetRecord* a, const sfs::AssetRecord* b)
            {
              const bool aPrefab = a->kind == sfs::AssetKind::Prefab;
              const bool bPrefab = b->kind == sfs::AssetKind::Prefab;

              if (aPrefab != bPrefab)
                return aPrefab;

              const std::string aName = a->path.stem().string();
              const std::string bName = b->path.stem().string();
              return aName != bName ? aName < bName : a->path < b->path;
            });
}

std::string prefabPreview(const sfs::PrefabRef& prefab,
                          const sfs::AssetDatabase* assets)
{
  if (prefab.empty())
    return "None";

  const sfs::AssetRecord* record =
      assets ? assets->find(prefab.asset()) : nullptr;

  if (!record || !sfs::isPrefabKind(record->kind))
    return "Missing";

  return record->path.stem().string();
}

bool shown(const sfs::reflect::EnumInfo& info,
           const sfs::reflect::EnumValue& value)
{
  return info.byValue(value.value) == &value;
}

void setPreview(const sfs::reflect::EnumInfo& info,
                uint64_t bits,
                std::string& preview)
{
  preview.clear();

  if (bits == 0)
  {
    preview = "None";
    return;
  }

  uint64_t named = 0;
  uint64_t every = 0;

  for (const sfs::reflect::EnumValue& value : info.values)
  {
    if (!shown(info, value) || value.value < 0 || value.value > 63)
      continue;

    const uint64_t bit = uint64_t{1} << value.value;
    every |= bit;

    if ((bits & bit) == 0)
      continue;

    named |= bit;

    if (!preview.empty())
      preview += ", ";

    preview += value.displayName;
  }

  if (bits == every)
  {
    preview = "All";
    return;
  }

  for (int i = 0; i < 64; ++i)
  {
    if (((bits & ~named) & (uint64_t{1} << i)) == 0)
      continue;

    if (!preview.empty())
      preview += ", ";

    preview += std::to_string(i);
  }
}

const std::string* itemName(const FieldInfo& element, void* item)
{
  if (element.kind != FieldKind::Struct)
    return nullptr;

  for (const FieldInfo& field : element.structType->fields)
  {
    if (field.kind != FieldKind::String)
      continue;

    const std::string& value = field.in<std::string>(item);
    return value.empty() ? nullptr : &value;
  }

  return nullptr;
}

bool compactStruct(const sfs::reflect::TypeInfo& type)
{
  if (type.fields.size() < 2 || type.fields.size() > 3)
    return false;

  for (const FieldInfo& field : type.fields)
    if (!fitsRow(field))
      return false;

  return true;
}

float compactShare(const FieldInfo& field)
{
  switch (field.kind)
  {
  case FieldKind::Vec3:
  case FieldKind::Vec4:
  case FieldKind::Quat:
    return 2.0f;
  default:
    return 1.0f;
  }
}

std::string fieldPath(std::string_view parent, std::string_view field)
{
  if (parent.empty())
    return std::string(field);

  std::string path(parent);
  path += '/';
  path += field;
  return path;
}

void overridePaths(const nlohmann::json& fields, std::set<std::string>& out)
{
  if (fields.is_object())
    collectPaths(fields, {}, out);
}

bool erasePath(nlohmann::json& fields, std::string_view path)
{
  if (!fields.is_object())
    return false;

  const std::size_t slash = path.find('/');
  const std::string name(path.substr(0, slash));
  const auto found = fields.find(name);

  if (found == fields.end())
    return false;

  if (slash == std::string_view::npos)
  {
    fields.erase(found);
    return true;
  }

  if (!erasePath(*found, path.substr(slash + 1)))
    return false;

  if (found->empty())
    fields.erase(found);

  return true;
}

} // namespace fieldEdits
