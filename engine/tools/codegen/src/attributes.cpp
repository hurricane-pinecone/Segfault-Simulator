#include "sfs/codegen/attributes.h"

#include "sfs/codegen/generator.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs::codegen
{

namespace
{

using enum AttributeId;
constexpr AttributeTarget F = AttributeTarget::Field;
constexpr AttributeTarget T = AttributeTarget::Type;

constexpr std::array<AttributeInfo, 20> ATTRIBUTES = {{
    {Range,
     "range",
     F,
     AttributeArgs::MinMax,
     {"Int", "UInt", "Float"},
     "(min, max)",
     "(${1:min}, ${2:max})",
     "Edit as a slider between `min` and `max`.",
     "[[sfs::range(10, 120)]] float fieldOfView = 46.0f;"},
    {Color,
     "color",
     F,
     AttributeArgs::None,
     {"Vec3", "Vec4"},
     "",
     "",
     "Edit with a colour picker.",
     "[[sfs::color]] glm::vec3 color{1.0f, 0.85f, 0.6f};"},
    {Hide,
     "hide",
     F,
     AttributeArgs::None,
     {},
     "",
     "",
     "Don't reflect this public field.",
     "[[sfs::hide]] int debugCounter = 0;"},
    {Show,
     "show",
     F,
     AttributeArgs::None,
     {},
     "",
     "",
     "Reflect this private or protected field.",
     "private:\n"
     "  [[sfs::show]] float aggression = 0.5f;"},
    {Script,
     "script",
     F,
     AttributeArgs::None,
     {"String"},
     "",
     "",
     "Edit as a picker of game object scripts.",
     "[[sfs::script]] std::string script;"},
    {Texture,
     "texture",
     F,
     AttributeArgs::None,
     {"String"},
     "",
     "",
     "Edit as a picker of the project's texture assets, saved as "
     "`asset:<id>`.",
     "[[sfs::texture]] std::string normalMap;"},
    {Materials,
     "materials",
     F,
     AttributeArgs::None,
     {"List<String>"},
     "",
     "",
     "Edit as a material picker for each section of the component's mesh "
     "field.",
     "[[sfs::materials]] std::vector<std::string> materials;"},
    {Material,
     "material",
     F,
     AttributeArgs::None,
     {"String"},
     "",
     "",
     "Edit as a picker of the project's material assets, saved as "
     "`asset:<id>`.",
     "[[sfs::material]] std::string material;"},
    {EmissionLight,
     "emissionLight",
     F,
     AttributeArgs::None,
     {},
     "",
     "",
     "A setting of the light the component's glowing materials give off: the "
     "Inspector shows it only while one of its materials can glow.",
     "[[sfs::emissionLight]] bool lightCastsShadows = true;"},
    {ShowIf,
     "showIf",
     F,
     AttributeArgs::BoolField,
     {},
     "(field)",
     "(${1:field})",
     "The Inspector shows it only while the named `bool` field of the same "
     "object is on; `showIf(!field)` shows it only while that field is off.",
     "bool orthographic = false;\n"
     "[[sfs::showIf(orthographic)]] float orthoHeight = 20.0f;\n"
     "[[sfs::showIf(!orthographic)]] float fieldOfView = 46.0f;"},
    {Part,
     "part",
     F,
     AttributeArgs::Part,
     {"Entity", "EntityList"},
     "(\"node-name\", Component)",
     "(\"${1:node-name}\")",
     "The model nodes the editor fills it from: by name (on a list, a glob "
     "pattern such as `\"blade-*\"`), by a component they have, or both, in "
     "either order. In development, a reference to a node not named so, or "
     "lacking the component, logs a warning. Never used at runtime.",
     "[[sfs::part(\"deck\")]] sfs::Entity deck;\n"
     "[[sfs::part(\"blade-*\")]] std::vector<sfs::Entity> blades;\n"
     "[[sfs::part(GunComponent)]] std::vector<sfs::Entity> guns;"},
    {Component,
     "component",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Register the type as a component: entity data the editor shows, "
     "scene files save and queries find. Any number may share a header; "
     "a type with no base and no marker is plain data, never registered.",
     "struct [[sfs::component]] Health { float hp = 100.0f; };"},
    {Tag,
     "tag",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Register the type as a tag: a component with no data that marks an "
     "entity, added with `addTag<T>()` and listed under the Inspector's Tags. "
     "It has no data members at all.",
     "struct [[sfs::tag]] Frozen {};"},
    {Reflect,
     "reflect",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Reflect a plain struct or an enum, so fields and lists can hold it: the "
     "Inspector shows it (a foldout, a dropdown) and files save it (an "
     "object, the value's name). A field of an unmarked struct or enum is an "
     "error.",
     "struct [[sfs::reflect]] Wave { float delay = 5.0f; };\n"
     "enum class [[sfs::reflect]] Swing : uint8_t { Inward, Outward };"},
    {SceneData,
     "scene_data",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Mark the type as scene data: data the scene holds one of, apart "
     "from every entity, which every scene holds at its defaults unless "
     "authored, read with `requireSceneData<const T>()`, never a component.",
     "struct [[sfs::scene_data]] Scoreboard { int home = 0; int away = 0; };"},
    {Relationship,
     "relationship",
     T,
     AttributeArgs::Options,
     {},
     "(on_delete_target = delete, one_to_one, hidden)",
     "(${1:one_to_one})",
     "Mark the component as a relationship: its source points at one target "
     "per type, added with `addRelation<R>(target)`, and the engine keeps the "
     "link both ways. `on_delete_target = delete` destroys the sources with "
     "their target (default: `remove`, they lose it), `one_to_one` lets a "
     "target take one source, and `hidden` keeps it out of files.",
     "struct [[sfs::relationship(one_to_one)]] MountedOn {};"},
    {EventNews,
     "event_news",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Mark the type as news, an event sent with `send(event)` and read by "
     "every consumer of it or of its news bases: never a component or "
     "reflected.",
     "struct [[sfs::event_news]] EnemyDiedEvent { sfs::Entity enemy; };"},
    {EventEntityNews,
     "event_entity_news",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Mark the type as news about one entity, sent with "
     "`send(entity, event)`: rows give the entity, and `readLatest()` its "
     "newest.",
     "struct [[sfs::event_entity_news]] AlertedEvent { float level; };"},
    {EventRequest,
     "event_request",
     T,
     AttributeArgs::Roles,
     {},
     "(Success, progress = Progress, failure = Failure)",
     "(${1:Success})",
     "Mark the type as a request about one entity, asked with a requester "
     "and answered (through a `Responder`, or later by entity) with its "
     "success response, and with progress and failure responses where it "
     "names them (each type `[[sfs::event_response]]`, in one role).",
     "struct [[sfs::event_request(PathFoundResponse,\n"
     "                            failure = PathFailedResponse)]]\n"
     "PathRequest { glm::vec3 goal; };"},
    {EventResponse,
     "event_response",
     T,
     AttributeArgs::None,
     {},
     "",
     "",
     "Mark the type as a response, which plays a role in a request "
     "(success, progress or failure) and is sent with `respond()`, "
     "`progress()` or `fail()`; others may watch it with a consumer, keyed "
     "by the request's entity.",
     "struct [[sfs::event_response]] PathFoundResponse\n"
     "{\n  std::vector<glm::vec3> points;\n};"},
}};

constexpr bool inOrder()
{
  for (std::size_t i = 0; i < ATTRIBUTES.size(); ++i)
    if (static_cast<std::size_t>(ATTRIBUTES[i].id) != i)
      return false;

  return true;
}
static_assert(inOrder(), "ATTRIBUTES must list every AttributeId in order");

} // namespace

std::span<const AttributeInfo> attributes() { return ATTRIBUTES; }

const AttributeInfo* findAttribute(std::string_view name)
{
  for (const AttributeInfo& info : ATTRIBUTES)
    if (info.name == name)
      return &info;

  return nullptr;
}

bool isEventAttribute(AttributeId id)
{
  return id == EventNews || id == EventEntityNews || id == EventRequest ||
         id == EventResponse;
}

const AttributeInfo* closestAttribute(std::string_view name)
{
  const AttributeInfo* best = nullptr;
  std::size_t bestDistance = 3;

  for (const AttributeInfo& info : ATTRIBUTES)
  {
    const std::size_t distance = editDistance(name, info.name);

    if (distance < bestDistance)
    {
      best = &info;
      bestDistance = distance;
    }
  }

  return best;
}

bool appliesTo(const AttributeInfo& info, std::string_view kind)
{
  if (info.kinds[0].empty())
    return true;

  if (std::find(info.kinds.begin(), info.kinds.end(), kind) != info.kinds.end())
    return true;

  // A list takes the attributes of its items, unless the attribute is for
  // lists of its own.
  constexpr std::string_view LIST = "List<";
  const bool namesList = std::any_of(info.kinds.begin(),
                                     info.kinds.end(),
                                     [&](std::string_view named)
                                     { return named.starts_with(LIST); });

  if (namesList || !kind.starts_with(LIST) || !kind.ends_with('>'))
    return false;

  return appliesTo(
      info, kind.substr(LIST.size(), kind.size() - LIST.size() - 1));
}

std::string attributeFieldTypes(const AttributeInfo& info,
                                std::string_view quote)
{
  std::size_t count = 0;

  while (count < info.kinds.size() && !info.kinds[count].empty())
    ++count;

  std::string out;

  for (std::size_t i = 0; i < count; ++i)
  {
    if (i > 0)
      out += i + 1 == count ? " and " : ", ";

    out += quote;
    out += cppTypeOfKind(info.kinds[i]);
    out += quote;
  }

  return out;
}

std::string attributeDocsTable()
{
  std::string out = "| Attribute | On | Effect | Example |\n"
                    "| --- | --- | --- | --- |\n";

  for (const AttributeInfo& info : ATTRIBUTES)
  {
    out += "| `[[sfs::";
    out += info.name;
    out += info.arguments;
    out += "]]` | ";

    if (info.target == AttributeTarget::Type)
      out += "A type";
    else if (info.kinds[0].empty())
      out += "Any field";
    else
      out += attributeFieldTypes(info, "`") + " fields";

    out += " | ";
    out += info.summary;
    out += " | ";
    // One code span per line: a table cell holds no code block.
    std::string_view example = info.example;

    while (!example.empty())
    {
      const std::size_t end = example.find('\n');
      std::string_view line = example.substr(0, end);

      while (!line.empty() && line.front() == ' ')
        line.remove_prefix(1);

      out += "`";
      out += line;
      out += "`";

      if (end == std::string_view::npos)
        break;

      out += "<br>";
      example.remove_prefix(end + 1);
    }

    out += " |\n";
  }

  return out;
}

std::size_t editDistance(std::string_view a, std::string_view b)
{
  // One row of the Levenshtein table at a time.
  std::vector<std::size_t> row(b.size() + 1);

  for (std::size_t j = 0; j <= b.size(); ++j)
    row[j] = j;

  for (std::size_t i = 1; i <= a.size(); ++i)
  {
    std::size_t diagonal = row[0];
    row[0] = i;

    for (std::size_t j = 1; j <= b.size(); ++j)
    {
      const std::size_t above = row[j];
      const bool same = std::tolower(static_cast<unsigned char>(a[i - 1])) ==
                        std::tolower(static_cast<unsigned char>(b[j - 1]));
      row[j] = std::min({above + 1, row[j - 1] + 1, diagonal + (same ? 0 : 1)});
      diagonal = above;
    }
  }

  return row[b.size()];
}

} // namespace sfs::codegen
