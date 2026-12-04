#include "engine/runtime/scriptableObjects/scriptableObjects.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/typeKey.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
std::optional<nlohmann::json> readFile(const AssetDatabase& catalogue,
                                       const AssetRecord& record)
{
  std::ifstream in(catalogue.absolutePath(record));

  if (!in)
    return std::nullopt;

  nlohmann::json contents = nlohmann::json::parse(in, nullptr, false);

  if (contents.is_discarded() || !contents.is_object())
    return std::nullopt;

  return contents;
}

// The registered scriptable object type whose C++ type is `type` (by
// type_info::name(), which every module agrees on).
const reflect::TypeInfo* registeredAs(const std::type_info& type)
{
  const std::string_view name = type.name();

  for (const reflect::TypeInfo& info : reflect::types().types())
    if (info.kind == reflect::TypeKind::ScriptableObject &&
        info.scriptable.cppType && info.scriptable.cppType->name() == name)
      return &info;

  return nullptr;
}
} // namespace

// At exit, objects left may be of a game module's types, and it may be gone:
// left as they are (clear() before unloading one).
ScriptableObjects::~ScriptableObjects() = default;

void ScriptableObjects::clear()
{
  const std::lock_guard lock(m_mutex);

  for (auto& [asset, loaded] : m_loaded)
    destroy(loaded);

  m_loaded.clear();
  m_forgotten.clear();
  m_index.reset();
  dropLists();
}

void ScriptableObjects::clearModule(std::string_view module)
{
  const std::lock_guard lock(m_mutex);

  std::erase_if(m_loaded,
                [module](auto& entry)
                {
                  Loaded& loaded = entry.second;
                  const reflect::TypeInfo* info =
                      reflect::types().find(loaded.type);

                  if (!loaded.object || !info || info->module != module)
                    return false;

                  destroy(loaded);
                  return true;
                });

  dropLists();
}

void ScriptableObjects::destroy(Loaded& loaded)
{
  if (loaded.object && loaded.destroy)
    loaded.destroy(loaded.object);

  loaded.object = nullptr;
}

void ScriptableObjects::dropLists()
{
  m_lists.clear();
  m_retired.clear();
  detail::ScriptableStamp::bump();
}

nlohmann::json ScriptableObjects::fileContents(const std::string& type,
                                               const nlohmann::json& fields)
{
  return {{"formatVersion", 1}, {"type", type}, {"fields", fields}};
}

void ScriptableObjects::fill(detail::ScriptableList& list,
                             const std::type_info& type,
                             const void* (*cast)(const ScriptableObject*))
{
  const reflect::TypeInfo* info = registeredAs(type);

  if (!info)
  {
    LOG_WARN("No scriptable object type " + detail::readableTypeName(type) +
             " is registered (are the scripts built?): it has no assets");
    return;
  }

  for (const detail::ScriptableRecord& record : *list.index)
  {
    if (record.type != info->name &&
        !reflect::types().isA(record.type, info->name))
      continue;

    if (const ScriptableObject* object = load(record.asset))
      if (const void* data = cast(object))
        list.items.push_back({data, &record});
  }

  for (std::size_t i = 1; i < list.items.size(); ++i)
  {
    const detail::ScriptableRecord& first = *list.items[i - 1].record;
    const detail::ScriptableRecord& second = *list.items[i].record;

    if (first.name == second.name)
      LOG_WARN("Two " + info->name + " assets are named '" + second.name +
               "' (" + first.path + ", " + second.path +
               "): finding it by name gives the first");
  }
}

void ScriptableObjects::forget(const AssetId& asset)
{
  if (std::find(m_forgotten.begin(), m_forgotten.end(), asset) ==
      m_forgotten.end())
    m_forgotten.push_back(asset);
}

const ScriptableObject* ScriptableObjects::get(const AssetId& asset)
{
  const std::lock_guard lock(m_mutex);
  return load(asset);
}

const ScriptableObject* ScriptableObjects::get(std::string_view reference)
{
  const std::optional<AssetId> asset = AssetId::parseReference(reference);

  if (!asset)
  {
    if (m_catalogue && !reference.empty())
      LOG_ERROR("No scriptable object " + std::string(reference));

    return nullptr;
  }

  return get(*asset);
}

const ScriptableObjects::Index& ScriptableObjects::index()
{
  if (!m_index)
    m_index = indexOf(nullptr, nullptr);

  return *m_index;
}

std::shared_ptr<const ScriptableObjects::Index>
ScriptableObjects::indexOf(const Index* previous, const AssetId* reread) const
{
  auto made = std::make_shared<Index>();

  if (!m_catalogue)
    return made;

  // What each file held before, so a catalogue change reads only the files
  // that are new or moved.
  std::unordered_map<AssetId, const detail::ScriptableRecord*, AssetIdHash>
      before;

  if (previous)
  {
    before.reserve(previous->size());

    for (const detail::ScriptableRecord& record : *previous)
      before.emplace(record.asset, &record);
  }

  for (const AssetRecord& record : m_catalogue->records())
  {
    if (record.kind != AssetKind::ScriptableObject || !record.id.valid())
      continue;

    detail::ScriptableRecord& added = made->emplace_back();
    added.asset = record.id;
    added.name = record.path.stem().string();
    added.path = record.path.generic_string();
    const auto had = before.find(record.id);

    if (had != before.end() && had->second->path == added.path &&
        !(reread && *reread == record.id))
      added.type = had->second->type;
    else
      added.type = typeOf(record.id);
  }

  std::sort(
      made->begin(),
      made->end(),
      [](const detail::ScriptableRecord& a, const detail::ScriptableRecord& b)
      { return a.name != b.name ? a.name < b.name : a.path < b.path; });

  return made;
}

std::vector<ScriptableObjects::Entry>
ScriptableObjects::list(std::string_view type)
{
  const std::lock_guard lock(m_mutex);
  std::vector<Entry> entries;

  for (const detail::ScriptableRecord& record : index())
    // A type's own assets and those of the types derived from it (a
    // TruckSpec is a VehicleSpec).
    if (type.empty() || record.type == type ||
        reflect::types().isA(record.type, type))
      entries.push_back({record.asset, record.name, record.type});

  return entries;
}

const detail::ScriptableList*
ScriptableObjects::listOf(detail::ScriptableListSlot& slot,
                          const std::type_info& type,
                          const void* (*cast)(const ScriptableObject*))
{
  const std::lock_guard lock(m_mutex);
  const uint64_t stamp = detail::ScriptableStamp::current();
  std::unique_ptr<detail::ScriptableList>& list = m_lists[type.name()];

  if (!list || list->stamp != stamp)
  {
    // A view of the list it replaces may still be read: kept until the
    // lists are dropped.
    if (list)
      m_retired.push_back(std::move(list));

    list = std::make_unique<detail::ScriptableList>();
    list->stamp = stamp;
    list->index = m_index ? m_index : (m_index = indexOf(nullptr, nullptr));
    fill(*list, type, cast);
  }

  slot.list.store(list.get(), std::memory_order_relaxed);
  slot.owner.store(this, std::memory_order_relaxed);
  slot.stamp.store(stamp, std::memory_order_release);
  return list.get();
}

const ScriptableObject* ScriptableObjects::load(const AssetId& asset)
{
  if (const auto it = m_loaded.find(asset); it != m_loaded.end())
    return it->second.object;

  // Read once, even if it fails (logged once).
  Loaded& loaded = m_loaded[asset];
  const AssetRecord* record = m_catalogue ? m_catalogue->find(asset) : nullptr;

  if (!record)
  {
    if (m_catalogue)
      LOG_ERROR("No scriptable object " + asset.reference());

    return nullptr;
  }

  const std::optional<nlohmann::json> contents =
      readFile(*m_catalogue, *record);
  const std::string type =
      contents ? contents->value("type", std::string()) : std::string();
  const reflect::TypeInfo* info = reflect::types().find(type);

  if (!info || info->kind != reflect::TypeKind::ScriptableObject ||
      !info->scriptable.create)
  {
    LOG_ERROR("Can't load " + record->path.generic_string() +
              (type.empty() ? ": it isn't a scriptable object"
                            : ": no scriptable object type '" + type +
                                  "' (are the scripts built?)"));
    return nullptr;
  }

  loaded.type = type;
  loaded.object = static_cast<ScriptableObject*>(info->scriptable.create());
  loaded.object->m_assetName = record->path.stem().string();
  loaded.destroy = info->scriptable.destroy;

  if (const auto fields = contents->find("fields");
      fields != contents->end() && fields->is_object())
    SceneSerializer(reflect::types(), m_meshes)
        .loadObject(*info, loaded.object, *fields);

  return loaded.object;
}

bool ScriptableObjects::reindex()
{
  bool changed = false;

  // An asset gone from the catalogue: its object goes too. One that couldn't
  // be loaded is tried again on its next use, since its file (or its .meta)
  // may have arrived since: what was cached for it, nothing, may change.
  std::erase_if(m_loaded,
                [&](auto& entry)
                {
                  if (entry.second.object && m_catalogue->find(entry.first))
                    return false;

                  changed = true;
                  destroy(entry.second);
                  return true;
                });

  // A renamed asset keeps its object, which takes the new name. Nothing
  // cached holds the name but the index, made again below.
  for (auto& [asset, loaded] : m_loaded)
  {
    if (!loaded.object)
      continue;

    if (const AssetRecord* record = m_catalogue->find(asset))
      if (std::string name = record->path.stem().string();
          name != loaded.object->m_assetName)
        loaded.object->m_assetName = std::move(name);
  }

  if (!m_index)
    return changed;

  std::shared_ptr<const Index> made = indexOf(m_index.get(), nullptr);

  if (*made == *m_index)
    return changed;

  m_index = std::move(made);
  return true;
}

bool ScriptableObjects::reload(const AssetId& asset)
{
  const AssetRecord* record = m_catalogue ? m_catalogue->find(asset) : nullptr;
  const std::optional<nlohmann::json> contents =
      record ? readFile(*m_catalogue, *record) : std::nullopt;
  const std::string type =
      contents ? contents->value("type", std::string()) : std::string();
  bool changed = false;

  // Its type in the index, if the file now holds another.
  if (m_index)
  {
    const auto it = std::find_if(m_index->begin(),
                                 m_index->end(),
                                 [&](const detail::ScriptableRecord& indexed)
                                 { return indexed.asset == asset; });

    if (it != m_index->end() && it->type != type)
    {
      m_index = indexOf(m_index.get(), &asset);
      changed = true;
    }
  }

  const auto it = m_loaded.find(asset);

  if (it == m_loaded.end())
    return changed;

  Loaded& loaded = it->second;
  const reflect::TypeInfo* info = reflect::types().find(type);

  // Unreadable before or now, or of another type: made afresh when next
  // asked for.
  if (!loaded.object || type != loaded.type || !info || !info->scriptable.reset)
  {
    destroy(loaded);
    m_loaded.erase(it);
    return true;
  }

  // In place: back to its defaults, then the file's values, so every
  // pointer to it stays good.
  info->scriptable.reset(loaded.object);

  if (const auto fields = contents->find("fields");
      fields != contents->end() && fields->is_object())
    SceneSerializer(reflect::types(), m_meshes)
        .loadObject(*info, loaded.object, *fields);

  return changed;
}

void ScriptableObjects::setCatalogue(const AssetDatabase* catalogue)
{
  clear();
  m_catalogue = catalogue;
  m_catalogueVersion = catalogue ? catalogue->version() : 0;
}

void ScriptableObjects::setMeshes(MeshLibrary* meshes)
{
  if (meshes == m_meshes)
    return;

  clear();
  m_meshes = meshes;
}

void ScriptableObjects::sync()
{
  const bool catalogueChanged =
      m_catalogue && m_catalogue->version() != m_catalogueVersion;

  // Held while the editor plays: planning jobs read assets across frames, and
  // an in-place reload or delete would free what a job is still reading.
  // What waited applies once Play stops.
  if (m_held || (m_forgotten.empty() && !catalogueChanged))
    return;

  const std::lock_guard lock(m_mutex);
  bool changed = false;

  if (catalogueChanged)
  {
    m_catalogueVersion = m_catalogue->version();
    changed |= reindex();
  }

  for (const AssetId& asset : m_forgotten)
    changed |= reload(asset);

  m_forgotten.clear();

  if (changed)
    detail::ScriptableStamp::bump();
}

std::string ScriptableObjects::typeOf(const AssetId& asset) const
{
  const AssetRecord* record = m_catalogue ? m_catalogue->find(asset) : nullptr;

  if (!record)
    return {};

  const std::optional<nlohmann::json> contents =
      readFile(*m_catalogue, *record);
  return contents ? contents->value("type", std::string()) : std::string();
}

void ScriptableObjects::typesChanged()
{
  const std::lock_guard lock(m_mutex);
  std::erase_if(
      m_loaded, [](const auto& entry) { return !entry.second.object; });
  dropLists();
}

ScriptableObjects& detail::scriptableObjects()
{
  static ScriptableObjects assets;
  // AssetRef<T>::get() (core) finds assets through it from now on.
  static const bool resolving = []
  {
    detail::setScriptableObjectResolver([](const AssetId& asset)
                                        { return assets.get(asset); });
    return true;
  }();
  (void)resolving;
  return assets;
}

namespace
{
// Installed as the runtime loads, so AssetRef<T>::get() works before
// anything else has asked for the process-wide assets.
[[maybe_unused]] const bool g_resolverInstalled =
    (detail::scriptableObjects(), true);
} // namespace

} // namespace sfs
