#include "engine/runtime/game/stateTrace.h"

#include "engine/core/ecs/entity.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/hash.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/game/runOptions.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <ios>
#include <ostream>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace sfs
{

namespace
{
// Hashes what's written to it (FNV-1a 64) and keeps none of it: a JSON
// value's text is hashed as the serializer writes it, never made a string.
class HashingBuffer : public std::streambuf
{
public:
  // The hash so far.
  uint64_t state = kFnv1a64Offset;

protected:
  int_type overflow(int_type character) override
  {
    if (traits_type::eq_int_type(character, traits_type::eof()))
      return traits_type::not_eof(character);

    const char written = traits_type::to_char_type(character);
    state = fnv1a64(std::string_view(&written, 1), state);
    return character;
  }

  std::streamsize xsputn(const char* text, std::streamsize count) override
  {
    state =
        fnv1a64(std::string_view(text, static_cast<std::size_t>(count)), state);
    return count;
  }
};
} // namespace

void StateTrace::afterFrame(Scene& scene)
{
  const double gameTime = scene.time().gameTime();

  if (m_every > 0.0 && RunOptions::reached(gameTime, m_next))
  {
    write(scene, "");

    while (RunOptions::reached(gameTime, m_next))
      m_next += m_every;
  }

  while (m_nextDump < m_dumpAt.size() &&
         RunOptions::reached(gameTime, m_dumpAt[m_nextDump]))
    dump(scene, m_dumpAt[m_nextDump++]);
}

void StateTrace::finish(Scene& scene)
{
  if (m_every > 0.0 || m_file.is_open())
    write(scene, "end ");
}

StateTrace::Hashes StateTrace::hash(Scene& scene)
{
  // Each object is hashed as "<id>:<type>=<fields as JSON>" (no id for the
  // scene's data), in parts, with no text made for it.
  Hashes hashes{.entities = kFnv1a64Offset, .sceneData = kFnv1a64Offset};
  HashingBuffer buffer;
  std::ostream fieldsOut(&buffer);
  forEachObject(
      scene,
      [&](const Entity& entity,
          const reflect::TypeInfo& type,
          const nlohmann::json& fields)
      {
        uint64_t& into = entity.isValid() ? hashes.entities : hashes.sceneData;

        if (entity.isValid())
        {
          char id[16];
          const std::to_chars_result written =
              std::to_chars(id, id + sizeof(id), entity.getId());
          into = fnv1a64(
              std::string_view(id, static_cast<std::size_t>(written.ptr - id)),
              into);
        }

        into = fnv1a64(":", into);
        into = fnv1a64(type.name, into);
        buffer.state = fnv1a64("=", into);
        fieldsOut << fields;
        into = buffer.state;
      });
  return hashes;
}

bool StateTrace::start(const RunOptions& options)
{
  m_every = options.hashEvery;
  m_next = m_every;
  m_dumpAt = options.dumpAt;
  std::sort(m_dumpAt.begin(), m_dumpAt.end());
  m_nextDump = 0;
  m_dumpDir = options.dumpDir;
  m_toLog = options.trace.empty();

  if (m_toLog)
    return true;

  m_file.open(options.trace, std::ios::trunc);

  if (m_file)
    return true;

  LOG_ERROR("The state trace can't be written to " + options.trace.string());
  return false;
}

nlohmann::json StateTrace::state(Scene& scene)
{
  nlohmann::json entities = nlohmann::json::array();
  nlohmann::json sceneData = nlohmann::json::object();
  forEachObject(
      scene,
      [&](const Entity& entity,
          const reflect::TypeInfo& type,
          const nlohmann::json& fields)
      {
        if (!entity.isValid())
        {
          sceneData[type.name] = fields;
          return;
        }

        if (entities.empty() || entities.back()["id"] != entity.getId())
          entities.push_back({{"id", entity.getId()}});

        entities.back()[type.name] = fields;
      });
  return {
      {"entities", std::move(entities)}, {"sceneData", std::move(sceneData)}};
}

void StateTrace::dump(Scene& scene, double at)
{
  char name[64];
  std::snprintf(name, sizeof(name), "dump-%g.json", at);
  std::error_code error;

  if (!m_dumpDir.empty())
    std::filesystem::create_directories(m_dumpDir, error);

  nlohmann::json out = state(scene);
  out["frame"] = scene.time().frame();
  out["gameTime"] = scene.time().gameTime();
  const std::filesystem::path file = m_dumpDir / name;

  if (SceneSerializer::writeJsonFile(out, file))
    LOG_INFO("State dumped to " + file.string());
}

nlohmann::json StateTrace::fieldsOf(const reflect::TypeInfo& type,
                                    void* object,
                                    const Entity& entity,
                                    const SceneSerializer& serializer)
{
  nlohmann::json fields = serializer.saveObject(type, object);

  // With no file to name them in, the serializer leaves references out.
  for (const reflect::FieldInfo& field : type.fields)
  {
    if (field.kind == reflect::FieldKind::Entity)
    {
      const Entity& target = field.in<Entity>(object);
      fields[field.name] =
          target.isValid() ? nlohmann::json(target.getId()) : nullptr;
      continue;
    }

    if (field.kind != reflect::FieldKind::EntityList)
      continue;

    nlohmann::json ids = nlohmann::json::array();

    for (const Entity& target : field.in<std::vector<Entity>>(object))
      ids.push_back(target.isValid() ? nlohmann::json(target.getId())
                                     : nullptr);

    fields[field.name] = std::move(ids);
  }

  if (type.relation)
  {
    const EntityView target = type.relationOps.target(entity);
    fields["$target"] =
        target.isValid() ? nlohmann::json(target.getId()) : nullptr;
  }

  return fields;
}

void StateTrace::forEachObject(
    Scene& scene,
    const std::function<void(const Entity& entity,
                             const reflect::TypeInfo& type,
                             const nlohmann::json& fields)>& visit)
{
  // No mesh library: a mesh is read as no name rather than its name, since a
  // mesh built at run time has none to save.
  const SceneSerializer serializer(reflect::types(), nullptr);
  std::vector<const reflect::TypeInfo*> components;
  std::vector<const reflect::TypeInfo*> sceneData;

  for (const reflect::TypeInfo& type : reflect::types().types())
  {
    if (type.kind == reflect::TypeKind::Component)
      components.push_back(&type);
    else if (type.kind == reflect::TypeKind::SceneData)
      sceneData.push_back(&type);
  }

  for (const Entity& entity : scene.entities())
    for (const reflect::TypeInfo* type : components)
      if (void* object = type->component.get(entity))
        visit(entity, *type, fieldsOf(*type, object, entity, serializer));

  for (const reflect::TypeInfo* type : sceneData)
    if (void* object = scene.sceneDataOf(*type))
      visit(Entity(), *type, serializer.saveObject(*type, object));
}

void StateTrace::write(Scene& scene, const char* prefix)
{
  const Hashes hashes = hash(scene);
  char line[128];
  std::snprintf(line,
                sizeof(line),
                "%sf %llu g %.3f entities %016llx scene %016llx",
                prefix,
                static_cast<unsigned long long>(scene.time().frame()),
                scene.time().gameTime(),
                static_cast<unsigned long long>(hashes.entities),
                static_cast<unsigned long long>(hashes.sceneData));

  if (m_toLog)
  {
    LOG_INFO(std::string("Trace: ") + line);
    return;
  }

  m_file << line << '\n';
  m_file.flush();
}

} // namespace sfs
