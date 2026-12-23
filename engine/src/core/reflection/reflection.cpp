#include "engine/core/reflection/reflection.h"

#include "engine/core/components/nameComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/string.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs::reflect
{

const EnumValue* EnumInfo::byName(std::string_view name) const
{
  const auto it =
      std::find_if(values.begin(),
                   values.end(),
                   [&](const EnumValue& value) { return value.name == name; });
  return it != values.end() ? &*it : nullptr;
}

const EnumValue* EnumInfo::byValue(int64_t value) const
{
  const auto it = std::find_if(values.begin(),
                               values.end(),
                               [&](const EnumValue& known)
                               { return known.value == value; });
  return it != values.end() ? &*it : nullptr;
}

void TypeRegistry::add(TypeInfo type)
{
  for (FieldInfo& field : type.fields)
    if (field.owner.empty())
      field.owner = type.key;

  if (const auto existing = m_byKey.find(type.key); existing != m_byKey.end())
    m_types[existing->second] = std::move(type);
  else
    m_types.push_back(std::move(type));

  resolve();
}

std::vector<std::string> TypeRegistry::chain(std::string_view key) const
{
  std::vector<std::string> out;

  for (const TypeInfo* type = find(key); type;
       type = type->base.empty() ? nullptr : find(type->base))
  {
    if (std::find(out.begin(), out.end(), type->key) != out.end())
      break; // (a cycle: never from C++, only from hand-made types)

    out.push_back(type->key);
  }

  return out;
}

const TypeInfo* TypeRegistry::find(std::string_view key) const
{
  const auto it = m_byKey.find(key);
  return it != m_byKey.end() ? &m_types[it->second] : nullptr;
}

bool TypeRegistry::isA(std::string_view type, std::string_view base) const
{
  const std::vector<std::string> names = chain(type);
  return std::find(names.begin(), names.end(), base) != names.end();
}

void TypeRegistry::removeModule(std::string_view module)
{
  std::erase_if(
      m_types, [&](const TypeInfo& type) { return type.module == module; });
  resolve();
}

void TypeRegistry::inheritFields()
{
  // Nothing derives (the usual case): nothing to do.
  if (std::none_of(m_types.begin(),
                   m_types.end(),
                   [](const TypeInfo& type) { return !type.base.empty(); }))
    return;

  // Each type's own fields, by name, before anything is rebuilt.
  std::vector<std::vector<FieldInfo>> own(m_types.size());

  for (std::size_t i = 0; i < m_types.size(); ++i)
    for (const FieldInfo& field : m_types[i].fields)
      if (field.owner == m_types[i].key)
        own[i].push_back(field);

  const auto ownOf = [&](std::string_view key) -> const std::vector<FieldInfo>*
  {
    const auto it = m_byKey.find(key);
    return it != m_byKey.end() ? &own[it->second] : nullptr;
  };

  for (std::size_t i = 0; i < m_types.size(); ++i)
  {
    TypeInfo& type = m_types[i];

    if (type.base.empty())
      continue;

    // Root first, then each level down to the type itself. The address
    // functions of a base's fields work on a derived object as they are:
    // scriptable objects are handed round as their sfs::ScriptableObject, and
    // a component's base part starts at its address (see objectAs in
    // registration.h).
    std::vector<std::string> levels = chain(type.key);
    std::vector<FieldInfo> fields;

    for (auto level = levels.rbegin(); level != levels.rend(); ++level)
    {
      const std::vector<FieldInfo>* fieldsOf = ownOf(*level);

      if (!fieldsOf)
        continue;

      for (const FieldInfo& field : *fieldsOf)
      {
        // One saved object holds every level's fields by name.
        const bool hides = std::any_of(fields.begin(),
                                       fields.end(),
                                       [&](const FieldInfo& known)
                                       { return known.name == field.name; });

        if (hides)
          LOG_ERROR(*level + "'s field " + field.name +
                    " has the name of one of its base's, so it isn't "
                    "reflected; rename it");
        else
          fields.push_back(field);
      }
    }

    type.fields = std::move(fields);
  }
}

void TypeRegistry::resolve()
{
  m_byKey.clear();

  for (std::size_t i = 0; i < m_types.size(); ++i)
    m_byKey.emplace(m_types[i].key, i);

  inheritFields();
  m_referencing.clear();

  for (const TypeInfo& type : m_types)
    if (type.kind == TypeKind::Component &&
        std::any_of(type.fields.begin(), type.fields.end(), isEntityField))
      m_referencing.push_back(&type);
}

bool holdsFamily(const Entity& entity,
                 const TypeInfo& type,
                 const TypeRegistry& registry)
{
  const std::vector<std::string> levels = registry.chain(type.key);
  const TypeInfo* root =
      levels.empty() ? nullptr : registry.find(levels.back());
  const TypeInfo& family = root ? *root : type;
  return family.component.holds && family.component.holds(entity);
}

PartFit partFit(const Entity& target,
                const FieldInfo& field,
                const TypeRegistry& registry)
{
  PartFit fit;
  const std::string& pattern = field.attributes.part;
  const std::string& component = field.attributes.partType;

  if (!pattern.empty())
  {
    const NameComponent* named = target.getComponent<const NameComponent>();
    fit.name = matchesPart(named ? named->name : std::string_view(), pattern);
  }

  if (!component.empty())
  {
    const TypeInfo* type = registry.find(component);
    fit.component = type && type->kind == TypeKind::Component &&
                    type->component.holds(target);
  }

  return fit;
}

TypeRegistry& types()
{
  static TypeRegistry registry;
  static std::once_flag engineRegistered;
  std::call_once(engineRegistered, [] { registerEngineTypes(registry); });
  return registry;
}

} // namespace sfs::reflect
