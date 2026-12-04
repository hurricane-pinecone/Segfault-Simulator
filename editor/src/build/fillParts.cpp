#include "build/fillParts.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/util/atomicFile.h"
#include "engine/core/util/jsonTokens.h"
#include "engine/core/util/readFileText.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/uiDraw.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/legacyComponentNames.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "scene/parts.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{
// A part value the fill changed.
struct Change
{
  // Its JSON pointer in the prefab's file. A member the file lacks goes into
  // the object holding it there.
  std::string pointer;
  // Its JSON pointer in the editor's save of the prefab, which ends in its
  // component's name and its field's.
  std::string saved;
  // What it becomes, as the editor saves it.
  const json* value = nullptr;
  // The file has a value there to replace.
  bool inFile = false;
};

// The prefabs a run fills, or heals as they would be opened.
enum class Mode
{
  Fill,
  Heal,
};

// Draws nothing. The fill's meshes are all stand-ins that keep their names
// (MeshLibrary::missing()), which never reach a renderer.
class NoRenderer final : public sfs::IRenderer
{
public:
  void beginFrame(const sfs::FrameParams& /*frame*/) override {}

  sfs::GrassHandle createGrass(const sfs::GrassGround& /*ground*/) override
  {
    return {};
  }

  sfs::MaterialHandle
  createMaterial(const sfs::MeshMaterial& /*material*/) override
  {
    return {};
  }

  sfs::MeshHandle createMesh(const sfs::MeshData& /*mesh*/) override
  {
    return {};
  }

  void destroyGrass(sfs::GrassHandle /*grass*/) override {}

  void destroyMaterial(sfs::MaterialHandle /*material*/) override {}

  void destroyMesh(sfs::MeshHandle /*mesh*/) override {}

  void drawGrass(const sfs::GrassBatch& /*batch*/) override {}

  void drawMesh(const sfs::MeshBatch& /*batch*/) override {}

  void drawUi(const sfs::UiDrawList& /*list*/) override {}

  void endFrame() override {}

  uint32_t shadowMapResolution() const override { return 0; }

  void updateGrassGround(sfs::GrassHandle /*grass*/,
                         const sfs::GrassGround& /*ground*/) override
  {
  }

  void updateGrassMaps(sfs::GrassHandle /*grass*/,
                       const sfs::GrassMapsImage& /*image*/) override
  {
  }

  void updateGrassTrample(sfs::GrassHandle /*grass*/,
                          const sfs::GrassTrampleImage& /*image*/) override
  {
  }

  void updateMaterial(sfs::MaterialHandle /*handle*/,
                      const sfs::MeshMaterial& /*material*/) override
  {
  }

  glm::ivec2 viewportSize() const override { return {0, 0}; }
};

// How deep the value at a pointer sits (the document is 0).
int depthOf(std::string_view pointer)
{
  return static_cast<int>(std::count(pointer.begin(), pointer.end(), '/'));
}

std::string parentOf(std::string_view pointer)
{
  const std::size_t slash = pointer.rfind('/');
  return std::string(
      pointer.substr(0, slash == std::string_view::npos ? 0 : slash));
}

// The indentation of the line a place in a text is on.
std::string indentAt(std::string_view text, std::size_t at)
{
  const std::size_t newline = text.rfind('\n', at);
  const std::size_t start = newline == std::string_view::npos ? 0 : newline + 1;
  std::size_t end = start;

  while (end < text.size() && (text[end] == ' ' || text[end] == '\t'))
    ++end;

  return std::string(text.substr(start, end - start));
}

// A list of entries, as "children" and "$added" are: a non-empty array of
// objects.
bool entryList(const json& value)
{
  return value.is_array() && !value.empty() &&
         std::all_of(value.begin(),
                     value.end(),
                     [](const json& item) { return item.is_object(); });
}

// Where the entry matching a saved one is in a file's list of entries: the
// one with its "$id", or else the one in its place, if that has no other id.
std::optional<std::size_t>
placeOf(const json& entries, const json& entry, std::size_t index)
{
  const json id = entry.value("$id", json());

  if (!id.is_null())
    for (std::size_t i = 0; i < entries.size(); ++i)
      if (entries[i].is_object() && entries[i].value("$id", json()) == id)
        return i;

  if (index >= entries.size() || !entries[index].is_object() ||
      (!id.is_null() && entries[index].contains("$id")))
    return std::nullopt;

  return index;
}

// Every value of `after` that differs from `before` (the editor's saves of a
// prefab before and after a fill), with where it is in the prefab's file:
// `file` is the file's value where `before` is in the save, null if it has
// none. Objects are compared member by member and lists of entries entry by
// entry, matched in the file by their "$id"s; any other value that differs
// is a change. What's the same in both isn't looked into, so the file may
// hold it however it does (its own key order, defaults left out, old
// component names). False (logged) if a change has no place in the file: it
// lacks an object or entry the save has around the change, or the fill would
// take a member or entry away.
bool changesOf(const json& before,
               const json& after,
               const json* file,
               const std::string& pointer,
               const std::string& saved,
               const std::string& path,
               std::vector<Change>& out)
{
  if (before == after)
    return true;

  const bool objects = before.is_object() && after.is_object();
  const bool entries =
      entryList(before) && entryList(after) && before.size() == after.size();

  if (!objects && !entries)
  {
    out.push_back({pointer, saved, &after, file != nullptr});
    return true;
  }

  if (!file || file->type() != after.type())
  {
    LOG_ERROR(path + ": the editor saves " + saved +
              ", which its file has nothing like at " + pointer +
              " (written another way, as with an old component name or "
              "model node id?)");
    return false;
  }

  if (entries)
  {
    for (std::size_t i = 0; i < after.size(); ++i)
    {
      const std::string at = saved + "/" + std::to_string(i);
      const std::optional<std::size_t> place = placeOf(*file, after[i], i);

      if (!place)
      {
        LOG_ERROR(path + ": its file has no entry matching the editor's " + at);
        return false;
      }

      if (!changesOf(before[i],
                     after[i],
                     &(*file)[*place],
                     pointer + "/" + std::to_string(*place),
                     at,
                     path,
                     out))
        return false;
    }

    return true;
  }

  for (const auto& [key, value] : before.items())
    if (!after.contains(key))
    {
      LOG_ERROR(path + ": filling it would take away " + saved + "/" +
                sfs::jsonPointerSegment(key));
      return false;
    }

  for (const auto& [key, value] : after.items())
  {
    const std::string segment = "/" + sfs::jsonPointerSegment(key);
    const auto was = before.find(key);
    const auto there = file->find(key);
    const json* inFile = there != file->end() ? &*there : nullptr;

    if (was == before.end())
      out.push_back(
          {pointer + segment, saved + segment, &value, inFile != nullptr});
    else if (!changesOf(*was,
                        value,
                        inFile,
                        pointer + segment,
                        saved + segment,
                        path,
                        out))
      return false;
  }

  return true;
}

// Whether every change is to a part field (parts::isPart()): its saved
// pointer ends in a component's name and one of its part fields'. Each one
// that isn't is logged.
bool onlyParts(const std::vector<Change>& changes, const std::string& path)
{
  bool only = true;

  for (const Change& change : changes)
  {
    const json::json_pointer at(change.saved);
    const sfs::reflect::TypeInfo* type =
        !at.empty() && !at.parent_pointer().empty()
            ? sfs::reflect::types().find(at.parent_pointer().back())
            : nullptr;
    const bool part =
        type && type->kind == sfs::reflect::TypeKind::Component &&
        std::any_of(type->fields.begin(),
                    type->fields.end(),
                    [&](const sfs::reflect::FieldInfo& field) {
                      return field.name == at.back() && parts::isPart(field);
                    });

    if (part)
      continue;

    LOG_ERROR(path + ": filling it would change " + change.saved +
              ", which isn't a part field");
    only = false;
  }

  return only;
}

// The file's text with each change made, in the editor's style
// (sfs::SceneSerializer::jsonText()), and every other byte as it was: a value
// the file has is replaced, and one it lacks goes into the object holding it,
// among its members in key order (as the editor writes keys), indented as
// they are. Nothing (logged) if that can't be done.
std::optional<std::string> editInPlace(const std::string& text,
                                       const std::vector<Change>& changes,
                                       const std::string& path)
{
  std::vector<sfs::TextEdit> edits;
  // The members going into each object of the file, by its pointer.
  std::map<std::string, std::vector<const Change*>> added;

  for (const Change& change : changes)
  {
    if (!change.inFile)
    {
      added[parentOf(change.pointer)].push_back(&change);
      continue;
    }

    const std::optional<sfs::JsonSpan> span =
        sfs::findJsonValue(text, change.pointer);

    if (!span)
    {
      LOG_ERROR(path + ": has no value at " + change.pointer);
      return std::nullopt;
    }

    edits.push_back({span->begin,
                     span->end,
                     sfs::SceneSerializer::jsonText(
                         *change.value, depthOf(change.pointer))});
  }

  const std::optional<std::vector<sfs::JsonToken>> tokens =
      added.empty() ? std::optional<std::vector<sfs::JsonToken>>()
                    : sfs::scanJsonTokens(text);

  if (!added.empty() && !tokens)
  {
    LOG_ERROR(path + ": not valid JSON");
    return std::nullopt;
  }

  const auto memberText = [](const Change& change)
  {
    const std::string key = json::json_pointer(change.pointer).back();
    return json(key).dump() + ": " +
           sfs::SceneSerializer::jsonText(
               *change.value, depthOf(change.pointer));
  };

  for (const auto& [into, members] : added)
  {
    const std::optional<sfs::JsonSpan> object = sfs::findJsonValue(text, into);

    if (!object || text[object->begin] != '{')
    {
      LOG_ERROR(path + ": has no object at " + into + " to add to");
      return std::nullopt;
    }

    std::vector<const sfs::JsonToken*> keys;

    for (const sfs::JsonToken& token : *tokens)
      if (token.kind == sfs::JsonToken::Kind::Key &&
          parentOf(token.pointer) == into)
        keys.push_back(&token);

    // An empty object opens onto lines of its own.
    if (keys.empty())
    {
      const std::string indent = indentAt(text, object->begin);
      std::string inside;

      for (const Change* member : members)
        inside += (inside.empty() ? "\n" : ",\n") + indent + "  " +
                  memberText(*member);

      edits.push_back(
          {object->begin, object->end, "{" + inside + "\n" + indent + "}"});
      continue;
    }

    // Each goes in before the first member whose key sorts after its own,
    // else after the last.
    for (const Change* member : members)
    {
      const std::string key = json::json_pointer(member->pointer).back();
      const auto next = std::find_if(keys.begin(),
                                     keys.end(),
                                     [&](const sfs::JsonToken* token)
                                     { return token->text > key; });

      if (next != keys.end())
      {
        edits.push_back(
            {(*next)->begin,
             (*next)->begin,
             memberText(*member) + ",\n" + indentAt(text, (*next)->begin)});
        continue;
      }

      const std::optional<sfs::JsonSpan> last =
          sfs::findJsonValue(text, keys.back()->pointer);

      if (!last)
      {
        LOG_ERROR(path + ": has no value at " + keys.back()->pointer);
        return std::nullopt;
      }

      edits.push_back(
          {last->end,
           last->end,
           ",\n" + indentAt(text, keys.back()->begin) + memberText(*member)});
    }
  }

  // Members going in at one place go in in key order, as one edit.
  std::vector<sfs::TextEdit> merged;

  for (sfs::TextEdit& edit : edits)
    if (!merged.empty() && edit.begin == edit.end &&
        merged.back().begin == edit.begin && merged.back().end == edit.end)
      merged.back().text += edit.text;
    else
      merged.push_back(std::move(edit));

  std::optional<std::string> edited = sfs::applyTextEdits(text, merged);

  if (!edited)
    LOG_ERROR(path + ": its edits overlap");

  return edited;
}

// Fill or heal some of a catalogue's prefabs (those whose file text `wanted`
// takes, when given), each edited in place and checked, and handed to
// `write` (when given; else a dry run).
FillPartsReport run(const sfs::AssetDatabase& database,
                    std::vector<const sfs::AssetRecord*> prefabs,
                    Mode mode,
                    const std::function<bool(const std::string&)>& wanted,
                    const PrefabWriter& write)
{
  FillPartsReport report;
  sfs::AssetStore store;
  store.setDatabase(&database);
  sfs::Scene scene{0, sfs::SceneBackends{.assetStore = store}};
  // A prefab is read from its edited text while that's checked.
  std::string checking;
  std::optional<json> edited;
  // Meshes aren't loaded: each is a stand-in that keeps its name, so a mesh
  // field loads and saves as what it names, and a model's node doesn't look
  // overridden by an empty mesh.
  NoRenderer renderer;
  sfs::MeshLibrary meshes(renderer);
  meshes.setMissingExpected(true);
  sfs::SceneSerializer serializer(sfs::reflect::types(), &meshes);
  serializer.setPrefabSource(
      [&](std::string_view name) -> std::optional<json>
      {
        if (edited && name == checking)
          return edited;

        const std::optional<sfs::AssetMeshName> asset =
            sfs::parseAssetMeshName(name);
        return asset && asset->part.empty() ? store.prefab(asset->model)
                                            : std::nullopt;
      });
  const auto clear = [&]
  {
    for (const sfs::Entity& entity : scene.entities())
      scene.destroyEntity(entity);

    scene.flushEntities();
  };
  // As the editor's prefab tab opens one: its root no longer an instance.
  const auto open = [&](const std::string& name)
  {
    clear();
    sfs::Entity root = serializer.instantiate(name, scene);
    scene.flushEntities();

    if (root.isValid() && root.hasComponent<sfs::PrefabInstanceComponent>())
      root.removeComponent<sfs::PrefabInstanceComponent>();
    else
      root = {};

    return root;
  };
  // A nested instance of another .prefab: that prefab's own file holds its
  // part fields.
  const auto nestedPrefab = [&](const sfs::Entity& entity)
  {
    sfs::PrefabInstanceComponent* prefabInstance =
        entity.getComponent<sfs::PrefabInstanceComponent>();

    if (!prefabInstance)
      return false;

    const std::optional<sfs::AssetMeshName> asset =
        sfs::parseAssetMeshName(prefabInstance->prefab);
    const sfs::AssetRecord* record =
        asset ? database.find(asset->model) : nullptr;
    return record && record->kind == sfs::AssetKind::Prefab;
  };

  std::sort(prefabs.begin(),
            prefabs.end(),
            [](const sfs::AssetRecord* a, const sfs::AssetRecord* b)
            { return a->path < b->path; });
  bool ok = true;

  for (const sfs::AssetRecord* record : prefabs)
  {
    const std::string path = record->path.generic_string();
    const fs::path file = database.absolutePath(*record);
    const std::optional<std::string> text = sfs::readFileText(file);

    if (text && wanted && !wanted(*text))
      continue;

    ++report.prefabs;
    const std::string name = "asset:" + record->id.toString();
    const json read = text ? json::parse(*text, nullptr, false) : json();
    const sfs::Entity root = open(name);

    if (!text || read.is_discarded() || !root.isValid())
    {
      LOG_ERROR(path + ": can't be read");
      ok = false;
      continue;
    }

    const json before = serializer.savePrefab(root, true);
    const parts::Filled filled = mode == Mode::Fill
                                     ? parts::fillAll(root, nestedPrefab)
                                     : parts::heal(root, path, nestedPrefab);
    report.lost += filled.lost;

    if (filled.changed == 0)
      continue;

    const json after = serializer.savePrefab(root, true);
    report.changed.push_back({path, filled.changed});

    // Only the part values that changed are edited, where the file has them.
    std::vector<Change> changes;

    if (!changesOf(before, after, &read, "", "", path, changes) ||
        !onlyParts(changes, path))
    {
      LOG_ERROR(path + ": it's left as it was");
      ok = false;
      continue;
    }

    const std::optional<std::string> result = editInPlace(*text, changes, path);

    if (!result)
    {
      LOG_ERROR(path + ": it's left as it was");
      ok = false;
      continue;
    }

    // Checked twice: the edited file reads as the file did with just those
    // values changed, and it opens to what was filled.
    json expected = read;

    for (const Change& change : changes)
      expected[json::json_pointer(change.pointer)] = *change.value;

    json reread = json::parse(*result, nullptr, false);

    if (reread != expected)
    {
      LOG_ERROR(path + ": editing it in place would change more than its part "
                       "values; it's left as it was");
      ok = false;
      continue;
    }

    // Read as the asset store reads a prefab's file.
    sfs::upgradeComponentNames(reread);
    edited = std::move(reread);
    checking = name;
    const sfs::Entity again = open(name);
    const bool same =
        again.isValid() && serializer.savePrefab(again, true) == after;
    edited.reset();

    if (!same)
    {
      LOG_ERROR(path + ": editing it in place doesn't open to what was "
                       "filled; it's left as it was");
      ok = false;
      continue;
    }

    if (!write)
      continue;

    if (!write(*record, *result))
    {
      LOG_ERROR(path + ": can't be written");
      ok = false;
      continue;
    }

    store.forgetPrefab(record->id); // a prefab holding it reads it again
  }

  clear();
  report.ok = ok;
  return report;
}

FillPartsReport
fill(const fs::path& project, std::string_view which, bool write, bool heal)
{
  std::error_code error;

  if (!fs::is_directory(project, error))
  {
    LOG_ERROR("No project folder at " + project.string());
    return {};
  }

  const sfs::AssetDatabase database(project,
                                    sfs::AssetDatabase::Mode::ReadOnly,
                                    sfs::AssetDatabase::projectFolders());
  const std::string wantedPath =
      fs::path(which).lexically_normal().generic_string();
  std::vector<const sfs::AssetRecord*> prefabs;

  for (const sfs::AssetRecord& record : database.records())
    if (record.kind == sfs::AssetKind::Prefab &&
        (which == "all" || record.path.generic_string() == wantedPath))
      prefabs.push_back(&record);

  if (prefabs.empty())
  {
    LOG_ERROR(which == "all" ? std::string("The project has no prefabs")
                             : "No prefab at " + std::string(which));
    return {};
  }

  PrefabWriter writer;

  if (write)
    writer = [&](const sfs::AssetRecord& record, const std::string& text)
    { return sfs::writeFileAtomically(database.absolutePath(record), text); };

  return run(
      database, std::move(prefabs), heal ? Mode::Heal : Mode::Fill, {}, writer);
}
} // namespace

FillPartsReport fillProjectParts(const fs::path& project,
                                 std::string_view which,
                                 bool write,
                                 bool heal)
{
  // Nothing in a malformed file may end the tool: it reports and stops.
  try
  {
    return fill(project, which, write, heal);
  }
  catch (const std::exception& error)
  {
    LOG_ERROR(std::string("Filling parts stopped (") + error.what() + ")");
    return {};
  }
}

int fillPartsExitCode(const FillPartsReport& report, bool dryRun)
{
  if (!report.ok)
    return 1;

  return dryRun && (!report.changed.empty() || report.lost > 0) ? 2 : 0;
}

FillPartsReport healModelPrefabs(const sfs::AssetDatabase& database,
                                 const std::vector<sfs::AssetId>& models,
                                 const PrefabWriter& write)
{
  if (models.empty())
    return {.ok = true};

  std::vector<std::string> names;
  names.reserve(models.size());

  for (const sfs::AssetId& model : models)
    names.push_back("\"asset:" + model.toString() + "\"");

  std::vector<const sfs::AssetRecord*> prefabs;

  for (const sfs::AssetRecord& record : database.records())
    if (record.kind == sfs::AssetKind::Prefab)
      prefabs.push_back(&record);

  const auto places = [&](const std::string& text)
  {
    return std::any_of(names.begin(),
                       names.end(),
                       [&](const std::string& name)
                       { return text.find(name) != std::string::npos; });
  };

  // Nothing in a malformed file may stop the editor: it reports and stops.
  try
  {
    return run(database, std::move(prefabs), Mode::Heal, places, write);
  }
  catch (const std::exception& error)
  {
    LOG_ERROR(std::string("Healing parts stopped (") + error.what() + ")");
    return {};
  }
}
