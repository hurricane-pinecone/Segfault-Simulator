#include "scripting/fieldMigration.h"

#include "engine/core/components/scriptComponent.h"
#include "engine/core/reflection/reflection.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fieldMigration
{

namespace
{
using nlohmann::json;

struct Indexed
{
  std::size_t index;
  Field field;
};

bool rewriteValues(json& fields,
                   const std::vector<Field>& held,
                   const Changes& changes);

// Whether two fields hold the same kind of value (a list: of the same kind).
bool sameKind(const Field& a, const Field& b)
{
  return a.kind == b.kind &&
         (a.kind != sfs::reflect::FieldKind::List || a.element == b.element);
}

// A field's layout: its kind, and what value struct or enum it holds.
Field fieldOf(const sfs::reflect::FieldInfo& info)
{
  Field field{info.name, info.kind};
  const sfs::reflect::FieldInfo* held = &info;

  if (info.kind == sfs::reflect::FieldKind::List && info.element)
  {
    field.element = info.element->kind;
    held = info.element;
  }

  if (held->structType)
    field.valueType = held->structType->key;
  else if (held->enumType)
    field.valueType = held->enumType->name;

  return field;
}

// The enum a field (or its list's items) holds, if it holds one and it isn't
// listed yet.
void addEnum(const sfs::reflect::FieldInfo& info,
             std::vector<EnumLayout>& enums)
{
  const sfs::reflect::FieldInfo* held =
      info.kind == sfs::reflect::FieldKind::List && info.element ? info.element
                                                                 : &info;
  const sfs::reflect::EnumInfo* type = held->enumType;

  if (!type)
    return;

  for (const EnumLayout& known : enums)
    if (known.name == type->name)
      return;

  EnumLayout layout{type->name, {}};
  layout.values.reserve(type->values.size());

  for (const sfs::reflect::EnumValue& value : type->values)
    layout.values.push_back({value.name, value.value});

  enums.push_back(std::move(layout));
}

// An enum's enumerators renamed in place: one gone while one with its value
// appeared (the only such one), or else one at its position. Only when as
// many went as appeared: with one inserted as well, which one was renamed
// can't be told, and pairing wrongly would rewrite saved values silently.
std::map<std::string, std::string> compareEnum(const EnumLayout& before,
                                               const EnumLayout& after)
{
  const auto has = [](const EnumLayout& layout, const std::string& name)
  {
    for (const Enumerator& value : layout.values)
      if (value.name == name)
        return true;

    return false;
  };
  std::vector<std::size_t> gone, added;

  for (std::size_t i = 0; i < before.values.size(); ++i)
    if (!has(after, before.values[i].name))
      gone.push_back(i);

  for (std::size_t i = 0; i < after.values.size(); ++i)
    if (!has(before, after.values[i].name))
      added.push_back(i);

  std::map<std::string, std::string> renamed;

  if (gone.size() != added.size())
    return renamed;

  std::vector<bool> used(added.size(), false);
  std::vector<std::size_t> unpaired;

  for (const std::size_t was : gone)
  {
    std::optional<std::size_t> match;
    int matches = 0;

    for (std::size_t a = 0; a < added.size(); ++a)
      if (!used[a] && after.values[added[a]].value == before.values[was].value)
      {
        match = a;
        ++matches;
      }

    if (matches != 1)
    {
      unpaired.push_back(was);
      continue;
    }

    renamed[before.values[was].name] = after.values[added[*match]].name;
    used[*match] = true;
  }

  for (const std::size_t was : unpaired)
    for (std::size_t a = 0; a < added.size(); ++a)
      if (!used[a] && added[a] == was)
      {
        renamed[before.values[was].name] = after.values[added[a]].name;
        used[a] = true;
        break;
      }

  return renamed;
}

// A type's changes between two layouts of it (empty if none).
TypeChanges compare(const Layout& before, const Layout& after)
{
  const auto has = [](const Layout& layout, const std::string& name)
  {
    for (const Field& field : layout.fields)
      if (field.name == name)
        return true;

    return false;
  };
  std::vector<Indexed> removed, added;

  for (std::size_t i = 0; i < before.fields.size(); ++i)
    if (!has(after, before.fields[i].name))
      removed.push_back({i, before.fields[i]});

  for (std::size_t i = 0; i < after.fields.size(); ++i)
    if (!has(before, after.fields[i].name))
      added.push_back({i, after.fields[i]});

  TypeChanges changes;
  std::vector<bool> addedUsed(added.size(), false),
      removedUsed(removed.size(), false);

  // Renamed in place: the same position and kind.
  for (std::size_t r = 0; r < removed.size(); ++r)
    for (std::size_t a = 0; a < added.size(); ++a)
      if (!addedUsed[a] && added[a].index == removed[r].index &&
          sameKind(added[a].field, removed[r].field))
      {
        changes.renamed[removed[r].field.name] = added[a].field.name;
        addedUsed[a] = removedUsed[r] = true;
        break;
      }

  // Otherwise, as many gone as appeared, kinds matching in order (fields
  // moved about as well as renamed).
  std::vector<std::size_t> restRemoved, restAdded;

  for (std::size_t r = 0; r < removed.size(); ++r)
    if (!removedUsed[r])
      restRemoved.push_back(r);

  for (std::size_t a = 0; a < added.size(); ++a)
    if (!addedUsed[a])
      restAdded.push_back(a);

  bool inOrder = !restRemoved.empty() && restRemoved.size() == restAdded.size();

  for (std::size_t i = 0; inOrder && i < restRemoved.size(); ++i)
    inOrder =
        sameKind(removed[restRemoved[i]].field, added[restAdded[i]].field);

  if (inOrder)
    for (std::size_t i = 0; i < restRemoved.size(); ++i)
    {
      changes.renamed[removed[restRemoved[i]].field.name] =
          added[restAdded[i]].field.name;
      removedUsed[restRemoved[i]] = true;
    }

  for (std::size_t r = 0; r < removed.size(); ++r)
    if (!removedUsed[r])
      changes.removed.insert(removed[r].field.name);

  return changes;
}

// An object's fields renamed and dropped. @return whether it changed
bool rewrite(json& fields, const TypeChanges& changes)
{
  if (!fields.is_object())
    return false;

  json out = json::object();
  bool changed = false;

  // Kept fields first, so a renamed one never overwrites a value already there.
  for (auto& [name, value] : fields.items())
    if (!changes.renamed.contains(name) && !changes.removed.contains(name))
      out[name] = std::move(value);

  for (auto& [name, value] : fields.items())
  {
    if (changes.removed.contains(name))
      changed = true;
    else if (const auto renamed = changes.renamed.find(name);
             renamed != changes.renamed.end())
    {
      if (!out.contains(renamed->second))
        out[renamed->second] = std::move(value);

      changed = true;
    }
  }

  if (changed)
    fields = std::move(out);

  return changed;
}

// For a script's fields saved without the script's name (an override of an
// instance, which only names what changed): the changes that can't be meant
// for another script.
TypeChanges unambiguousScriptChanges(const Changes& changes)
{
  std::map<std::string, std::optional<std::string>>
      renames; // nullopt: conflicting
  std::set<std::string> removed;

  for (const auto& [script, type] : changes.scripts)
  {
    for (const auto& [from, to] : type.renamed)
    {
      const auto [it, fresh] = renames.try_emplace(from, to);

      if (!fresh && it->second != to)
        it->second.reset();
    }

    removed.insert(type.removed.begin(), type.removed.end());
  }

  TypeChanges out;

  for (const auto& [from, to] : renames)
    if (to && !changes.scriptFieldsNow.contains(from) &&
        !removed.contains(from))
      out.renamed[from] = *to;

  for (const std::string& name : removed)
    if (!changes.scriptFieldsNow.contains(name) && !renames.contains(name))
      out.removed.insert(name);

  return out;
}

// One saved value of a value struct or enum (or a list of them): a struct's
// fields renamed and dropped, an enum's names renamed. @return whether it
// changed
bool rewriteValue(json& value,
                  sfs::reflect::FieldKind kind,
                  const Field& field,
                  const Changes& changes)
{
  using sfs::reflect::FieldKind;
  bool changed = false;

  switch (kind)
  {
  case FieldKind::Struct:
    if (const auto type = changes.structs.find(field.valueType);
        type != changes.structs.end())
      changed |= rewrite(value, type->second);

    if (const auto held = changes.structValues.find(field.valueType);
        held != changes.structValues.end() && value.is_object())
      changed |= rewriteValues(value, held->second, changes);

    return changed;
  case FieldKind::Enum:
  {
    const auto renames = changes.enums.find(field.valueType);

    if (renames == changes.enums.end() || !value.is_string())
      return false;

    const auto renamed = renames->second.find(value.get<std::string>());

    if (renamed == renames->second.end())
      return false;

    value = renamed->second;
    return true;
  }
  case FieldKind::EnumSet:
  case FieldKind::List:
  {
    if (!value.is_array())
      return false;

    const FieldKind item =
        kind == FieldKind::List ? field.element : FieldKind::Enum;

    for (json& each : value)
      changed |= rewriteValue(each, item, field, changes);

    return changed;
  }
  default:
    return false;
  }
}

// An object's (a type's or a value struct's saved fields) fields that hold a
// changed value struct or enum, rewritten. @return whether it changed
bool rewriteValues(json& fields,
                   const std::vector<Field>& held,
                   const Changes& changes)
{
  if (!fields.is_object())
    return false;

  bool changed = false;

  for (const Field& field : held)
    if (const auto value = fields.find(field.name); value != fields.end())
      changed |= rewriteValue(*value, field.kind, field, changes);

  return changed;
}

// rewriteValues() for a type whose fields `values` lists by type name.
bool rewriteValuesOf(json& fields,
                     const std::string& type,
                     const std::map<std::string, std::vector<Field>>& values,
                     const Changes& changes)
{
  const auto held = values.find(type);
  return held != values.end() && rewriteValues(fields, held->second, changes);
}

bool walk(json& data, const Changes& changes, const TypeChanges& unnamedScript)
{
  bool changed = false;

  if (data.is_object())
  {
    // Components (and scene data) under a renamed type's name: under its new
    // one.
    std::vector<std::pair<std::string, std::string>> moves;

    for (const auto& [key, value] : data.items())
      if (const auto renamed = changes.renamedComponents.find(key);
          renamed != changes.renamedComponents.end())
        moves.emplace_back(key, renamed->second);

    for (const auto& [from, to] : moves)
    {
      if (!data.contains(to))
        data[to] = std::move(data[from]);

      data.erase(from);
      changed = true;
    }

    // A scene's game systems and services, by name.
    for (const char* list : {"systems", "services"})
      if (const auto names = data.find(list);
          names != data.end() && names->is_array())
        for (json& name : *names)
          if (name.is_string())
            if (const auto renamed =
                    changes.renamedSceneScripts.find(name.get<std::string>());
                renamed != changes.renamedSceneScripts.end())
            {
              name = renamed->second;
              changed = true;
            }

    for (auto& [key, value] : data.items())
    {
      if (value.is_object())
      {
        if (const auto component = changes.components.find(key);
            component != changes.components.end())
          changed |= rewrite(value, component->second);

        changed |=
            rewriteValuesOf(value, key, changes.componentValues, changes);

        if (key == sfs::reflect::keyOf<sfs::ScriptComponent>() &&
            value.contains("script") && value["script"].is_string())
          if (const auto renamed = changes.renamedScripts.find(
                  value["script"].get<std::string>());
              renamed != changes.renamedScripts.end())
          {
            value["script"] = renamed->second;
            changed = true;
          }

        if (key == sfs::reflect::keyOf<sfs::ScriptComponent>() &&
            value.contains("fields"))
        {
          const json& script =
              value.contains("script") ? value["script"] : json();

          if (script.is_string())
          {
            if (const auto type =
                    changes.scripts.find(script.get<std::string>());
                type != changes.scripts.end())
              changed |= rewrite(value["fields"], type->second);

            changed |= rewriteValuesOf(value["fields"],
                                       script.get<std::string>(),
                                       changes.scriptValues,
                                       changes);
          }
          else
            changed |= rewrite(value["fields"], unnamedScript);
        }
      }

      changed |= walk(value, changes, unnamedScript);
    }
  }
  else if (data.is_array())
    for (json& item : data)
      changed |= walk(item, changes, unnamedScript);

  return changed;
}
// Where saved data holds a changed value struct or enum: the value types
// that hold one at any depth, then each type's fields that hold one of those.
void findValues(const std::vector<Layout>& after, Changes& changes)
{
  std::set<std::string> changed;

  for (const auto& [type, fields] : changes.structs)
    changed.insert(type);

  for (const auto& [type, renamed] : changes.enums)
    changed.insert(type);

  if (changed.empty())
    return;

  const auto holds = [&](const Layout& layout)
  {
    for (const Field& field : layout.fields)
      if (!field.valueType.empty() && changed.contains(field.valueType))
        return true;

    return false;
  };

  for (bool grew = true; grew;)
  {
    grew = false;

    for (const Layout& layout : after)
      if (layout.kind == sfs::reflect::TypeKind::Struct &&
          !changed.contains(layout.type) && holds(layout))
        grew = changed.insert(layout.type).second;
  }

  for (const Layout& layout : after)
  {
    std::vector<Field> held;

    for (const Field& field : layout.fields)
      if (!field.valueType.empty() && changed.contains(field.valueType))
        held.push_back(field);

    if (held.empty())
      continue;

    switch (layout.kind)
    {
    case sfs::reflect::TypeKind::Component:
    case sfs::reflect::TypeKind::SceneData:
      changes.componentValues[layout.type] = std::move(held);
      break;
    case sfs::reflect::TypeKind::GameObject:
      changes.scriptValues[layout.type] = std::move(held);
      break;
    case sfs::reflect::TypeKind::ScriptableObject:
      changes.scriptableObjectValues[layout.type] = std::move(held);
      break;
    case sfs::reflect::TypeKind::Struct:
      changes.structValues[layout.type] = std::move(held);
      break;
    default:
      break;
    }
  }
}
} // namespace

std::string Changes::describe() const
{
  std::string out;

  for (const auto* renamed : {&renamedComponents,
                              &renamedScripts,
                              &renamedSceneScripts,
                              &renamedScriptableObjects})
    for (const auto& [from, to] : *renamed)
      out += (out.empty() ? "" : ", ") + from + " -> " + to;

  const auto add = [&](const std::map<std::string, TypeChanges>& types)
  {
    for (const auto& [type, changes] : types)
    {
      for (const auto& [from, to] : changes.renamed)
        out += (out.empty() ? "" : ", ") + type + "." + from + " -> " + to;

      for (const std::string& name : changes.removed)
        out += (out.empty() ? "" : ", ") + type + "." + name + " removed";
    }
  };
  add(components);
  add(scripts);
  add(scriptableObjects);
  add(structs);

  for (const auto& [type, renamed] : enums)
    for (const auto& [from, to] : renamed)
      out += (out.empty() ? "" : ", ") + type + "::" + from + " -> " + to;

  return out;
}

Layouts layoutsOf(const sfs::reflect::TypeRegistry& registry,
                  std::string_view module)
{
  Layouts out;

  for (const sfs::reflect::TypeInfo& type : registry.types())
  {
    if (type.module != module)
      continue;

    Layout layout{type.key, type.kind, {}};
    layout.fields.reserve(type.fields.size());

    for (const sfs::reflect::FieldInfo& field : type.fields)
    {
      layout.fields.push_back(fieldOf(field));
      addEnum(field, out.enums);
    }

    out.types.push_back(std::move(layout));
  }

  return out;
}

Changes diff(const Layouts& beforeLayouts, const Layouts& afterLayouts)
{
  const std::vector<Layout>& before = beforeLayouts.types;
  const std::vector<Layout>& after = afterLayouts.types;
  Changes changes;
  const auto find = [](const std::vector<Layout>& layouts,
                       const std::string& name) -> const Layout*
  {
    for (const Layout& layout : layouts)
      if (layout.type == name)
        return &layout;

    return nullptr;
  };
  const auto sameFields = [](const Layout& a, const Layout& b)
  {
    if (a.fields.size() != b.fields.size())
      return false;

    for (std::size_t i = 0; i < a.fields.size(); ++i)
      if (a.fields[i].name != b.fields[i].name ||
          a.fields[i].kind != b.fields[i].kind)
        return false;

    return true;
  };
  const auto record = [&](const Layout& was, const Layout& now)
  {
    TypeChanges type = compare(was, now);

    if (type.renamed.empty() && type.removed.empty())
      return;

    // Scene data is saved by type name with its fields, as a component is.
    if (now.kind == sfs::reflect::TypeKind::Component ||
        now.kind == sfs::reflect::TypeKind::SceneData)
      changes.components[now.type] = std::move(type);
    else if (now.kind == sfs::reflect::TypeKind::GameObject)
      changes.scripts[now.type] = std::move(type);
    else if (now.kind == sfs::reflect::TypeKind::ScriptableObject)
      changes.scriptableObjects[now.type] = std::move(type);
    else if (now.kind == sfs::reflect::TypeKind::Struct)
      changes.structs[now.type] = std::move(type);
  };

  // Types under the same name.
  for (const Layout& now : after)
    if (const Layout* was = find(before, now.type);
        was && was->kind == now.kind)
      record(*was, now);

  // Types gone and types new: renamed, where they pair up.
  std::vector<const Layout*> gone, added;

  for (const Layout& was : before)
    if (!find(after, was.type))
      gone.push_back(&was);

  for (const Layout& now : after)
    if (!find(before, now.type))
      added.push_back(&now);

  const auto rename = [&](const Layout& was, const Layout& now)
  {
    switch (now.kind)
    {
    case sfs::reflect::TypeKind::Component:
    case sfs::reflect::TypeKind::SceneData:
      changes.renamedComponents[was.type] = now.type;
      break;
    case sfs::reflect::TypeKind::GameObject:
      changes.renamedScripts[was.type] = now.type;
      break;
    case sfs::reflect::TypeKind::System:
    case sfs::reflect::TypeKind::Service:
      changes.renamedSceneScripts[was.type] = now.type;
      break;
    case sfs::reflect::TypeKind::ScriptableObject:
      changes.renamedScriptableObjects[was.type] = now.type;
      break;
    case sfs::reflect::TypeKind::Struct:
      break; // saved data never names a value struct, only its fields
    default:
      return;
    }

    record(was, now);
  };

  // The same fields: the one type with them (of its kind) is it.
  for (const Layout*& was : gone)
  {
    const Layout* match = nullptr;
    int matches = 0;

    for (const Layout* now : added)
      if (now && now->kind == was->kind && sameFields(*was, *now))
      {
        match = now;
        ++matches;
      }

    if (matches == 1)
    {
      rename(*was, *match);
      std::erase(added, match);
      was = nullptr;
    }
  }

  std::erase(gone, nullptr);

  // Otherwise the only one gone and the only one new, of a kind.
  for (const Layout* was : gone)
  {
    const auto sameKind = [&](const Layout* layout)
    { return layout->kind == was->kind; };

    if (std::count_if(gone.begin(), gone.end(), sameKind) == 1 &&
        std::count_if(added.begin(), added.end(), sameKind) == 1)
      rename(*was, **std::find_if(added.begin(), added.end(), sameKind));
  }

  for (const Layout& now : after)
    if (now.kind == sfs::reflect::TypeKind::GameObject)
      for (const Field& field : now.fields)
        changes.scriptFieldsNow.insert(field.name);

  for (const EnumLayout& now : afterLayouts.enums)
    for (const EnumLayout& was : beforeLayouts.enums)
      if (was.name == now.name)
        if (std::map<std::string, std::string> renamed = compareEnum(was, now);
            !renamed.empty())
          changes.enums[now.name] = std::move(renamed);

  findValues(after, changes);
  return changes;
}

bool applyToScriptableObject(const Changes& changes, nlohmann::json& contents)
{
  if (!contents.is_object() || !contents.contains("type") ||
      !contents["type"].is_string())
    return false;

  bool changed = false;
  std::string type = contents["type"].get<std::string>();

  if (const auto renamed = changes.renamedScriptableObjects.find(type);
      renamed != changes.renamedScriptableObjects.end())
  {
    type = renamed->second;
    contents["type"] = type;
    changed = true;
  }

  if (const auto fields = changes.scriptableObjects.find(type);
      fields != changes.scriptableObjects.end() && contents.contains("fields"))
    changed |= rewrite(contents["fields"], fields->second);

  if (contents.contains("fields"))
    changed |= rewriteValuesOf(
        contents["fields"], type, changes.scriptableObjectValues, changes);

  return changed;
}

bool apply(const Changes& changes, nlohmann::json& data)
{
  if (changes.empty())
    return false;

  return walk(data, changes, unambiguousScriptChanges(changes));
}

} // namespace fieldMigration
