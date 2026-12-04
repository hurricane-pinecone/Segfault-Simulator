#include "scene/parts.h"

#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "scene/entityLabel.h"
#include "scene/references.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace parts
{

using sfs::reflect::FieldInfo;
using sfs::reflect::FieldKind;
using sfs::reflect::TypeInfo;

namespace
{
// The component a part field's parts carry: null when it names none, or names
// a type that isn't a registered component.
const TypeInfo* partComponent(const FieldInfo& field)
{
  if (field.attributes.partType.empty())
    return nullptr;

  const TypeInfo* type = sfs::reflect::types().find(field.attributes.partType);
  return type && type->kind == sfs::reflect::TypeKind::Component ? type
                                                                 : nullptr;
}

// What a part field's part is, for messages: `named "arm"`, `with
// WheelComponent`, or both.
std::string partOf(const FieldInfo& field)
{
  const std::string& pattern = field.attributes.part;
  const std::string& component = field.attributes.partType;
  std::string what;

  if (!pattern.empty())
    what = "named \"" + pattern + "\"";

  if (!component.empty())
    what += (what.empty() ? "with " : " with ") + component;

  return what;
}

std::string describe(const sfs::Entity& entity,
                     const TypeInfo& type,
                     const FieldInfo& field)
{
  return entityLabel(entity) + " " + type.name + "." + field.name;
}

// The parts of a field on `entity`, in preorder: those below it, else those
// elsewhere in its prefab (from its context root, the root included).
std::vector<sfs::Entity> matches(const sfs::Entity& entity,
                                 const FieldInfo& field,
                                 bool prefabContent,
                                 sfs::Entity& widenedTo)
{
  std::vector<sfs::Entity> found;
  widenedTo = {};

  for (const sfs::Entity& below : sfs::hierarchy::descendants(entity))
    if (fits(below, field))
      found.push_back(below);

  if (!found.empty())
    return found;

  const sfs::Entity top = references::contextRoot(entity, prefabContent);

  if (!top.isValid() || top == entity)
    return found;

  widenedTo = top;

  if (fits(top, field))
    found.push_back(top);

  const sfs::hierarchy::DescendantRange all = sfs::hierarchy::descendants(top);

  // The entity's own branch was searched already, and a component never
  // names its own entity.
  for (auto it = all.begin(); it != all.end(); ++it)
    if (*it == entity)
      it.skipChildren();
    else if (fits(*it, field))
      found.push_back(*it);

  return found;
}

// What a field is filled with: its parts (one for an Entity field). False
// (logged) if there are none.
bool lookUp(const sfs::Entity& entity,
            const TypeInfo& type,
            const FieldInfo& field,
            bool prefabContent,
            std::vector<sfs::Entity>& found)
{
  if (!field.attributes.partType.empty() && !partComponent(field))
  {
    LOG_ERROR(describe(entity, type, field) + ": its part's component " +
              field.attributes.partType +
              " isn't a registered component; left as it was");
    found.clear();
    return false;
  }

  sfs::Entity widenedTo;
  found = matches(entity, field, prefabContent, widenedTo);

  if (found.empty())
  {
    const std::string where =
        widenedTo.isValid() ? "below " + entityLabel(entity) +
                                  " or elsewhere in " + entityLabel(widenedTo)
                            : "below " + entityLabel(entity);
    LOG_WARN(describe(entity, type, field) + ": nothing " + where +
             " is its part (" + partOf(field) + "); left as it was");
    return false;
  }

  if (field.kind == FieldKind::Entity && found.size() > 1)
    LOG_WARN(describe(entity, type, field) + ": " +
             std::to_string(found.size()) + " entities are its part (" +
             partOf(field) + "); it takes the first, " +
             references::namePath(
                 found.front(), widenedTo.isValid() ? widenedTo : entity));

  if (field.kind == FieldKind::Entity)
    found.resize(1);

  return true;
}

// Set a field to what lookUp() found. True if that changed it.
bool set(const sfs::Entity& entity,
         const TypeInfo& type,
         const FieldInfo& field,
         void* object,
         bool prefabContent,
         const std::vector<sfs::Entity>& found)
{
  bool changed = false;

  if (field.kind == FieldKind::Entity)
  {
    sfs::Entity& value = field.in<sfs::Entity>(object);
    changed = value != found.front();
    value = found.front();
  }
  else
  {
    auto& list = field.in<std::vector<sfs::Entity>>(object);
    changed = list != found;
    list = found;
  }

  if (!changed)
    return false;

  // Named from the prefab's root, so a part found elsewhere in it reads as
  // where it is.
  const sfs::Entity from = references::contextRoot(entity, prefabContent);
  std::string names;

  for (const sfs::Entity& target : found)
    names += (names.empty() ? "" : ", ") + references::namePath(target, from);

  LOG_INFO(describe(entity, type, field) + " -> " + names);
  return true;
}

bool empty(const FieldInfo& field, void* object)
{
  if (field.kind == FieldKind::Entity)
    return field.in<sfs::Entity>(object) == sfs::Entity{};

  const auto& list = field.in<std::vector<sfs::Entity>>(object);
  return std::none_of(list.begin(),
                      list.end(),
                      [](const sfs::Entity& item)
                      { return item != sfs::Entity{}; });
}

// Whether a part field holds what isn't its part: a target that doesn't fit,
// or a saved target that didn't resolve.
bool stale(const sfs::Entity& entity,
           const TypeInfo& type,
           const FieldInfo& field,
           void* object)
{
  const auto wrong = [&](const sfs::Entity& target, uint32_t item)
  {
    // A target that's set but no longer lives is wrong too: healed again.
    return target != sfs::Entity{}
               ? !fits(target, field)
               : references::keptValue(entity, type, field, item) != nullptr;
  };

  if (field.kind == FieldKind::Entity)
    return wrong(field.in<sfs::Entity>(object), references::kNoItem);

  const auto& list = field.in<std::vector<sfs::Entity>>(object);

  for (std::size_t i = 0; i < list.size(); ++i)
    if (wrong(list[i], static_cast<uint32_t>(i)))
      return true;

  return false;
}

// Every component with part fields on `root` and below it, but not at or
// below an entity `skip` returns true for.
template <typename Visit>
void eachWithParts(const sfs::Entity& root,
                   Visit&& visit,
                   const std::function<bool(const sfs::Entity&)>& skip)
{
  std::vector<const TypeInfo*> types;

  for (const TypeInfo* type : sfs::reflect::types().referencingTypes())
    if (hasParts(*type))
      types.push_back(type);

  if (types.empty() || !root.isValid())
    return;

  const auto at = [&](const sfs::Entity& entity)
  {
    for (const TypeInfo* type : types)
      if (type->component.has(entity))
        visit(entity, *type);
  };
  at(root);
  const sfs::hierarchy::DescendantRange below =
      sfs::hierarchy::descendants(root);

  for (auto it = below.begin(); it != below.end(); ++it)
    if (skip && skip(*it))
      it.skipChildren();
    else
      at(*it);
}
} // namespace

bool fits(const sfs::Entity& entity, const FieldInfo& field)
{
  return entity.isValid() &&
         sfs::reflect::partFit(entity, field, sfs::reflect::types()).fits();
}

bool hasParts(const TypeInfo& type)
{
  return std::any_of(type.fields.begin(), type.fields.end(), isPart);
}

bool isPart(const FieldInfo& field)
{
  return sfs::reflect::isEntityField(field) &&
         (!field.attributes.part.empty() || !field.attributes.partType.empty());
}

Filled fill(const sfs::Entity& entity,
            const TypeInfo& type,
            bool prefabContent,
            bool onlyEmpty)
{
  Filled filled;
  void* object = type.component.get(entity);

  if (!object)
    return filled;

  std::vector<sfs::Entity> found;

  for (const FieldInfo& field : type.fields)
  {
    if (!isPart(field) || (onlyEmpty && !empty(field, object)))
      continue;

    if (!lookUp(entity, type, field, prefabContent, found))
    {
      if (stale(entity, type, field, object))
        ++filled.lost;

      continue;
    }

    if (set(entity, type, field, object, prefabContent, found))
      ++filled.changed;
  }

  return filled;
}

Filled fillAll(const sfs::Entity& root,
               const std::function<bool(const sfs::Entity&)>& skip)
{
  Filled filled;
  eachWithParts(
      root,
      [&](const sfs::Entity& entity, const TypeInfo& type)
      {
        const Filled one = fill(entity, type, true);
        filled.changed += one.changed;
        filled.lost += one.lost;
      },
      skip);
  return filled;
}

Filled heal(const sfs::Entity& root,
            const std::string& source,
            const std::function<bool(const sfs::Entity&)>& skip)
{
  Filled filled;
  std::vector<sfs::Entity> found;
  eachWithParts(
      root,
      [&](const sfs::Entity& entity, const TypeInfo& type)
      {
        void* object = type.component.get(entity);

        for (const FieldInfo& field : type.fields)
        {
          if (!isPart(field) || !stale(entity, type, field, object))
            continue;

          LOG_INFO(source + ": " + describe(entity, type, field) +
                   " no longer holds its part (" + partOf(field) +
                   "): a node renamed in the model? Filling it again");

          if (!lookUp(entity, type, field, true, found))
            ++filled.lost;
          else if (set(entity, type, field, object, true, found))
            ++filled.changed;
        }
      },
      skip);
  return filled;
}

} // namespace parts
