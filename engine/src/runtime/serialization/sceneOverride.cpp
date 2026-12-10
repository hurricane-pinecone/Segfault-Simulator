#include "engine/runtime/serialization/sceneOverride.h"

#include "engine/core/components/scriptComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

// What a target's holder is for the scene's data rather than an entity.
constexpr std::string_view SCENE_HOLDER = "scene";

bool SceneOverride::apply(Scene& scene, const SceneSerializer& serializer) const
{
  const std::expected<Where, std::string> where = split(target);

  if (!where)
  {
    LOG_ERROR("Scene override '" + target + "': " + where.error());
    return false;
  }

  const reflect::TypeInfo* type = reflect::types().find(where->type);

  if (where->holder == SCENE_HOLDER)
  {
    if (!type || type->kind != reflect::TypeKind::SceneData)
    {
      LOG_ERROR("Scene override '" + target + "': " + where->type +
                " isn't a kind of scene data");
      return false;
    }

    void* data = scene.sceneDataOf(*type);

    if (!data)
      data = scene.addSceneData(*type);

    return data && applyToObject(*type, data, *where, serializer);
  }

  const Entity entity = scene.findEntity(where->holder);

  if (!entity.isValid())
  {
    LOG_ERROR("Scene override '" + target + "': the scene has no entity '" +
              where->holder + "'");
    return false;
  }

  if (type && type->kind == reflect::TypeKind::Component)
  {
    void* component = type->component.get(entity);

    if (component)
      return applyToObject(*type, component, *where, serializer);

    LOG_ERROR("Scene override '" + target + "': " + where->holder + " has no " +
              where->type);
    return false;
  }

  return applyToScript(entity, type, *where);
}

bool SceneOverride::applyAll(std::span<const SceneOverride> overrides,
                             Scene& scene,
                             const SceneSerializer& serializer)
{
  bool applied = true;

  for (const SceneOverride& change : overrides)
    applied = change.apply(scene, serializer) && applied;

  return applied;
}

std::expected<SceneOverride, std::string>
SceneOverride::parse(std::string_view text)
{
  const std::size_t equals = text.find('=');

  if (equals == std::string_view::npos)
    return std::unexpected("'" + std::string(text) +
                           "' isn't TARGET=JSON (no '=')");

  SceneOverride parsed;
  parsed.target = std::string(text.substr(0, equals));

  if (const std::expected<Where, std::string> where = split(parsed.target);
      !where)
    return std::unexpected("'" + parsed.target + "': " + where.error());

  parsed.value = nlohmann::json::parse(text.substr(equals + 1), nullptr, false);

  if (parsed.value.is_discarded())
    return std::unexpected(
        "the value for '" + parsed.target + "' isn't JSON: '" +
        std::string(text.substr(equals + 1)) + "' (a string is quoted)");

  return parsed;
}

bool SceneOverride::applyToObject(const reflect::TypeInfo& type,
                                  void* object,
                                  const Where& where,
                                  const SceneSerializer& serializer) const
{
  // A whole object's fields are named by the value's keys.
  std::vector<std::string> fields;

  if (!where.path.empty())
    fields.push_back(where.path.front());
  else if (value.is_object())
    for (const auto& [name, field] : value.items())
      fields.push_back(name);
  else
  {
    LOG_ERROR("Scene override '" + target + "': a whole " + type.name +
              " is set from an object of its fields");
    return false;
  }

  for (const std::string& name : fields)
  {
    const auto field = std::find_if(type.fields.begin(),
                                    type.fields.end(),
                                    [&name](const reflect::FieldInfo& info)
                                    { return info.name == name; });

    if (field == type.fields.end())
    {
      LOG_ERROR("Scene override '" + target + "': " + type.name +
                " has no field '" + name + "'");
      return false;
    }

    // An entity reference is resolved by a load, from a path in the file.
    if (reflect::isEntityField(*field))
    {
      LOG_ERROR("Scene override '" + target + "': " + type.name + "." + name +
                " names an entity, which an override can't set");
      return false;
    }
  }

  nlohmann::json saved = serializer.saveObject(type, object);

  if (!put(saved, where.path, false))
    return false;

  nlohmann::json changed = nlohmann::json::object();

  for (const std::string& name : fields)
    changed[name] = std::move(saved[name]);

  serializer.loadObject(type, object, changed);
  return true;
}

bool SceneOverride::applyToScript(const Entity& entity,
                                  const reflect::TypeInfo* type,
                                  const Where& where) const
{
  ScriptComponent* script = entity.getComponent<ScriptComponent>();

  if (!script || script->script != where.type)
  {
    LOG_ERROR("Scene override '" + target + "': " + where.holder +
              " has no component or script " + where.type);
    return false;
  }

  // Its fields are checked by name where its type is known (a loaded
  // module's); they're read as the script starts.
  if (type && !where.path.empty() &&
      std::none_of(type->fields.begin(),
                   type->fields.end(),
                   [&where](const reflect::FieldInfo& field)
                   { return field.name == where.path.front(); }))
  {
    LOG_ERROR("Scene override '" + target + "': " + where.type +
              " has no field '" + where.path.front() + "'");
    return false;
  }

  if (!script->fields.is_object())
    script->fields = nlohmann::json::object();

  return put(script->fields, where.path, true);
}

bool SceneOverride::put(nlohmann::json& root,
                        std::span<const std::string> path,
                        bool make) const
{
  nlohmann::json* at = &root;

  for (const std::string& step : path)
  {
    if (at->is_array())
    {
      const bool index =
          !step.empty() && step.size() < 10 &&
          std::all_of(step.begin(),
                      step.end(),
                      [](unsigned char c) { return std::isdigit(c); });
      const std::size_t item = index ? std::stoul(step) : at->size();

      if (item >= at->size())
      {
        LOG_ERROR("Scene override '" + target + "': '" + step +
                  "' isn't an item of a list of " + std::to_string(at->size()));
        return false;
      }

      at = &(*at)[item];
      continue;
    }

    if (make && at->is_null())
      *at = nlohmann::json::object();

    if (!at->is_object() || (!make && !at->contains(step)))
    {
      LOG_ERROR("Scene override '" + target + "': there's no field '" + step +
                "' there");
      return false;
    }

    at = &(*at)[step];
  }

  if (value.is_object() && at->is_object())
    at->merge_patch(value);
  else
    *at = value;

  return true;
}

std::expected<SceneOverride::Where, std::string>
SceneOverride::split(std::string_view target)
{
  // The first ':' that isn't half of a "::" in a type's name.
  std::size_t colon = 0;

  while ((colon = target.find(':', colon)) != std::string_view::npos &&
         colon + 1 < target.size() && target[colon + 1] == ':')
    colon += 2;

  if (colon == std::string_view::npos || colon == 0 ||
      colon + 1 >= target.size())
    return std::unexpected(
        std::string("a target is <entity path>:<Component or script>[.field"
                    "...] or scene:<SceneData>[.field...]"));

  Where where;
  where.holder = std::string(target.substr(0, colon));
  std::string_view rest = target.substr(colon + 1);

  for (std::size_t dot = rest.find('.');;)
  {
    const std::string_view part = rest.substr(0, dot);

    if (part.empty())
      return std::unexpected(std::string("an empty name in the target"));

    if (where.type.empty())
      where.type = std::string(part);
    else
      where.path.emplace_back(part);

    if (dot == std::string_view::npos)
      break;

    rest = rest.substr(dot + 1);
    dot = rest.find('.');
  }

  return where;
}

} // namespace sfs
