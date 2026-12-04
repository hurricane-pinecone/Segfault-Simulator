#include "scripting/scriptTemplates.h"

#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/atomicFile.h"
#include "scripting/scriptFiles.h"

#include <array>
#include <cctype>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace scriptTemplates
{

namespace
{
constexpr std::array KINDS = {Kind::GameObject,
                              Kind::System,
                              Kind::Service,
                              Kind::Component,
                              Kind::Tag,
                              Kind::Relationship,
                              Kind::ScriptableObject,
                              Kind::ValueStruct,
                              Kind::Enum,
                              Kind::NewsEvent,
                              Kind::EntityNewsEvent,
                              Kind::Request};

// Every "$" in `text` replaced by `name`, and every "@" by `other` (a
// second type the template declares).
std::string named(std::string_view text,
                  const std::string& name,
                  const std::string& other = {})
{
  std::string out;
  out.reserve(text.size() + (name.size() + other.size()) * 4);

  for (const char c : text)
  {
    if (c == '$')
      out += name;
    else if (c == '@')
      out += other;
    else
      out += c;
  }

  return out;
}

// The names of the types a template declares: its own, and a request's
// response.
std::vector<std::string> declared(Kind kind, const std::string& name)
{
  if (kind == Kind::Request)
    return {name, responseName(name)};

  return {name};
}
} // namespace

std::span<const Kind> kinds() { return KINDS; }

bool isValidName(const std::string& name)
{
  if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front())))
    return false;

  for (const char c : name)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
      return false;

  return true;
}

const char* label(Kind kind)
{
  switch (kind)
  {
  case Kind::GameObject:
    return "GameObject Script";
  case Kind::System:
    return "System";
  case Kind::Service:
    return "Service";
  case Kind::Component:
    return "Component";
  case Kind::Tag:
    return "Tag";
  case Kind::Relationship:
    return "Relationship";
  case Kind::ScriptableObject:
    return "Scriptable Object Template";
  case Kind::ValueStruct:
    return "Value Struct";
  case Kind::Enum:
    return "Enum";
  case Kind::NewsEvent:
    return "News Event";
  case Kind::EntityNewsEvent:
    return "Entity News Event";
  case Kind::Request:
    return "Request and Response";
  }

  return "";
}

std::optional<std::filesystem::path>
create(Kind kind,
       const std::string& name,
       const std::filesystem::path& scriptsFolder,
       const std::filesystem::path& folder)
{
  if (!isValidName(name))
  {
    LOG_ERROR("'" + name + "' isn't a valid class name");
    return std::nullopt;
  }

  for (const std::string& type : declared(kind, name))
  {
    if (const auto existing =
            scriptFiles::find(scriptsFolder, type, scriptFiles::Prefer::Header))
    {
      LOG_ERROR("There's already a script called " + type + " (" +
                existing->lexically_relative(scriptsFolder).generic_string() +
                ")");
      return std::nullopt;
    }

    // One header may declare several types, so one of that name may be in a
    // file named otherwise (or be the engine's).
    if (sfs::reflect::types().find(type))
    {
      LOG_ERROR("There's already a type called " + type +
                ": its saved data would be read as the new one's");
      return std::nullopt;
    }
  }

  const std::filesystem::path path = folder / (name + ".h");
  std::filesystem::create_directories(folder);

  if (!sfs::writeFileAtomically(path, source(kind, name)))
    return std::nullopt;

  LOG_INFO("Created " + std::string(label(kind)) + " " +
           path.filename().string());
  return path;
}

std::string responseName(const std::string& request)
{
  const std::string_view suffix = "Request";

  if (request.ends_with(suffix))
    return request.substr(0, request.size() - suffix.size()) + "Response";

  return request + "Response";
}

std::string source(Kind kind, const std::string& name)
{
  switch (kind)
  {
  case Kind::GameObject:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Behaviour on the entity it's attached to (Add Component > Script).
class $ : public sfs::GameObject
{
protected:
  void onCreate(sfs::Scene& scene) override
  {
  }

  void onUpdate(double deltaTime) override
  {
  }
};
)",
                 name);
  case Kind::System:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Runs every frame over the entities with the components Entities names
// (Scene Settings > Systems > Add System).
class $ : public sfs::System
{
protected:
  void create() override
  {
    registerComponent<Entities>();
  }

  void update(double deltaTime) override
  {
    // A row of more than one component unpacks as
    // `auto [entity, transform, yours]`, in Entities' order.
    for (sfs::TransformComponent& transform : getEntities<Entities>())
    {
    }
  }

private:
  // The components an entity needs to be one of this system's entities.
  using Entities = sfs::Query<sfs::TransformComponent>;
};
)",
                 name);
  case Kind::Service:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Runs only when its events bring it something, on the entities they hand
// it (Scene Settings > Services > Add Service).
class $ : public sfs::Service
{
protected:
  void create() override
  {
    // Make a consumer for each event it reacts to, with its handler, and keep
    // it as a member:
    // m_opened = consumer<DoorOpenedEvent>().onEvent(&$::onDoorOpened);
  }
};
)",
                 name);
  case Kind::Component:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Data on an entity (Add Component), edited in the Inspector.
struct [[sfs::component]] $
{
  /** A first field: rename it, and add the others it needs. */
  float value = 0.0f;
};
)",
                 name);
  case Kind::Tag:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Marks an entity (the Inspector's Add Tag): it has no data.
struct [[sfs::tag]] $
{
};
)",
                 name);
  case Kind::Relationship:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// A link from an entity to one target, kept both ways: add it with
// source.addRelation<$>(target); its fields are the pair's data.
struct [[sfs::relationship]] $
{
};
)",
                 name);
  case Kind::ScriptableObject:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Shared data, kept in .asset files: make one in the Assets panel (New
// Scriptable Object), and refer to it with an sfs::AssetRef<$> field.
struct $ : sfs::ScriptableObject
{
};
)",
                 name);
  case Kind::ValueStruct:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// Plain data a field or a list's items hold (std::vector<$>): shown nested
// in the Inspector, saved as an object of its fields.
struct [[sfs::reflect]] $
{
};
)",
                 name);
  case Kind::Enum:
    return named(R"(#pragma once
#include <sfs/sfs.h>

#include <cstdint>

// Values a field can hold: a dropdown in the Inspector, saved by name.
enum class [[sfs::reflect]] $ : uint8_t
{
  First,
  Second,
};
)",
                 name);
  case Kind::NewsEvent:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// News: something happened. Sent with send(${}); every consumer of it hears
// it.
struct [[sfs::event_news]] $
{
};
)",
                 name);
  case Kind::EntityNewsEvent:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// News about one entity. Sent with send(entity, ${}).
struct [[sfs::event_entity_news]] $
{
};
)",
                 name);
  case Kind::Request:
    return named(R"(#pragma once
#include <sfs/sfs.h>

// What the request is answered with: only the requester that asked gets it.
struct [[sfs::event_response]] @
{
};

// A request about one entity, asked through a requester (requester<$>()) and
// answered by whoever serves it.
struct [[sfs::event_request(@)]] $
{
};
)",
                 name,
                 responseName(name));
  }

  return {};
}

bool startsGroup(Kind kind)
{
  return kind == Kind::Component || kind == Kind::NewsEvent;
}

} // namespace scriptTemplates
