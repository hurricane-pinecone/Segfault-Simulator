#include "scene/references.h"

#include "engine/core/components/sceneIdComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "engine/runtime/serialization/unresolvedComponents.h"
#include "scene/entityLabel.h"
#include "scene/fieldEdits.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace references
{

using sfs::SceneSerializer;
using sfs::reflect::FieldInfo;
using sfs::reflect::FieldKind;
using sfs::reflect::TypeInfo;

namespace
{
// The entity a reference names: the field's value, or a list's item.
sfs::Entity& slotOf(const FieldInfo& field, void* object, uint32_t item)
{
  if (field.kind == FieldKind::Entity)
    return field.in<sfs::Entity>(object);

  return field.in<std::vector<sfs::Entity>>(object)[item];
}

// How an inbound reference finds `target` again once the instance under
// `root` is rebuilt: through the scene entry that names it, or by its path
// from the root. False if it has neither.
bool locate(const sfs::Entity& target, const sfs::Entity& root, Inbound& ref)
{
  const auto& [through, path] = SceneSerializer::sceneHolderOf(target);

  if (const sfs::SceneIdComponent* sceneId =
          through.getComponent<const sfs::SceneIdComponent>())
  {
    ref.sceneId = sceneId->id;
    ref.path = path;
    return true;
  }

  const std::optional<std::string> fromRoot =
      SceneSerializer::pathInInstance(target, root);

  if (!fromRoot)
    return false;

  ref.path = *fromRoot;
  return true;
}
} // namespace

sfs::Entity contextRoot(const sfs::Entity& entity, bool prefabContent)
{
  if (!entity.isValid())
    return {};

  const sfs::Entity root = SceneSerializer::entryRootOf(entity);

  if (root.isValid() || !prefabContent)
    return root;

  return sfs::hierarchy::rootOf(entity);
}

const std::string* keptValue(const sfs::Entity& entity,
                             const TypeInfo& type,
                             const FieldInfo& field,
                             uint32_t item)
{
  const nlohmann::json* kept =
      SceneSerializer::keptReference(entity, type, field, item);
  return kept ? &kept->get_ref<const std::string&>() : nullptr;
}

void forgetKept(const sfs::Entity& entity,
                const TypeInfo& type,
                const FieldInfo& field,
                uint32_t item)
{
  nlohmann::json* kept = SceneSerializer::keptReferences(entity, type, field);

  if (!kept)
    return;

  if (item == NO_ITEM)
    *kept = nullptr;
  else if (kept->is_array() && item < kept->size())
    (*kept)[item] = nullptr;
}

void editKeptItems(const sfs::Entity& entity,
                   const TypeInfo& type,
                   const FieldInfo& field,
                   const fieldEdits::ListEdit& edit,
                   std::size_t count)
{
  nlohmann::json* kept = SceneSerializer::keptReferences(entity, type, field);

  if (!kept || !kept->is_array())
    return;

  // Kept values may stop short of the list's end: the items after them
  // resolved.
  while (kept->size() < count)
    kept->push_back(nullptr);

  fieldEdits::applyListEdit(*kept, edit);
}

std::string refusal(sfs::Scene& scene,
                    std::span<const sfs::Entity> holders,
                    const sfs::Entity& target,
                    bool prefabContent,
                    const TypeInfo* relation)
{
  if (!target.isValid())
    return "That entity is gone";

  if (!scene.getEntity(sfs::EntityView(target)).isValid())
    return "That entity is in another scene";

  if (prefabContent && !holders.empty() &&
      sfs::hierarchy::rootOf(target) != sfs::hierarchy::rootOf(holders[0]))
    return "A prefab can only name its own entities";

  if (!relation)
    return {};

  const auto among = [&](const sfs::Entity& entity) {
    return std::find(holders.begin(), holders.end(), entity) != holders.end();
  };

  if (among(target))
    return "An entity can't be its own " + relation->displayName;

  if (!relation->relationOps.oneToOne)
    return {};

  if (holders.size() > 1)
    return entityLabel(target) + " can have one " + relation->displayName +
           ": set it on one entity at a time";

  std::vector<sfs::EntityView> sources;
  relation->relationOps.sources(target, sources);

  for (const sfs::EntityView& view : sources)
    if (const sfs::Entity source = scene.getEntity(view); !among(source))
      return entityLabel(target) + " already has a " + relation->displayName +
             " from " + entityLabel(source);

  return {};
}

nlohmann::json comparableTarget(const sfs::Entity& holder,
                                const sfs::Entity& target,
                                bool prefabContent)
{
  if (!target.isValid())
    return nullptr;

  if (const std::optional<std::string> path = SceneSerializer::pathInInstance(
          target, contextRoot(holder, prefabContent)))
    return *path;

  return target.getId();
}

nlohmann::json comparable(const sfs::Entity& holder,
                          const TypeInfo& type,
                          const FieldInfo& field,
                          void* object,
                          bool prefabContent)
{
  const auto one = [&](const sfs::Entity& target,
                       uint32_t item) -> nlohmann::json
  {
    if (target.isValid())
      return comparableTarget(holder, target, prefabContent);

    if (const std::string* kept = keptValue(holder, type, field, item))
      return {{"missing", *kept}};

    return nullptr;
  };

  if (field.kind == FieldKind::Entity)
    return one(field.in<sfs::Entity>(object), NO_ITEM);

  nlohmann::json list = nlohmann::json::array();
  const auto& targets = field.in<std::vector<sfs::Entity>>(object);

  for (std::size_t i = 0; i < targets.size(); ++i)
    list.push_back(one(targets[i], static_cast<uint32_t>(i)));

  return list;
}

std::optional<sfs::Entity> copied(const sfs::Entity& target,
                                  const sfs::Entity& from,
                                  const sfs::Entity& to,
                                  bool prefabContent)
{
  if (!target.isValid())
    return target;

  const sfs::Entity fromRoot = contextRoot(from, prefabContent);
  const std::optional<std::string> path =
      SceneSerializer::pathInInstance(target, fromRoot);

  if (!path)
    return target; // outside its root: the same entity for every object

  const sfs::Entity root = contextRoot(to, prefabContent);
  const sfs::Entity found = SceneSerializer::entityAtPath(root, *path);

  if (!found.isValid())
  {
    LOG_WARN("Copying a reference to " + entityLabel(target) + ": " +
             entityLabel(to) + "'s " + entityLabel(root) +
             " has no entity at its place (" + namePath(target, fromRoot) +
             "); left as it was");
    return std::nullopt;
  }

  return found;
}

bool copy(const TypeInfo& type,
          const FieldInfo& field,
          const sfs::Entity& from,
          void* fromObject,
          const sfs::Entity& to,
          void* toObject,
          bool prefabContent)
{
  if (field.kind == FieldKind::Entity)
  {
    const std::optional<sfs::Entity> target =
        copied(field.in<sfs::Entity>(fromObject), from, to, prefabContent);

    if (!target)
      return false;

    field.in<sfs::Entity>(toObject) = *target;
  }
  else
  {
    const auto& source = field.in<std::vector<sfs::Entity>>(fromObject);
    std::vector<sfs::Entity> targets;
    targets.reserve(source.size());

    for (const sfs::Entity& each : source)
    {
      const std::optional<sfs::Entity> target =
          copied(each, from, to, prefabContent);

      if (!target)
        return false;

      targets.push_back(*target);
    }

    field.in<std::vector<sfs::Entity>>(toObject) = std::move(targets);
  }

  // What's kept for empty items goes with them: a cleared one forgets it, and
  // a list's stays with its items.
  const nlohmann::json* kept =
      SceneSerializer::keptReferences(from, type, field);

  if (nlohmann::json* own = SceneSerializer::keptReferences(to, type, field))
    *own = kept ? *kept : nlohmann::json();
  else if (kept && !kept->is_null() && to.isValid())
  {
    sfs::Entity holder = to;

    if (!holder.hasComponent<sfs::UnresolvedComponents>())
      holder.addComponent<sfs::UnresolvedComponents>();

    holder.getComponent<sfs::UnresolvedComponents>()
        ->refs[type.name][field.name] = *kept;
  }

  return true;
}

std::vector<Inbound> inboundTo(sfs::Scene& scene, const sfs::Entity& root)
{
  std::vector<Inbound> out;

  if (!root.isValid())
    return out;

  const auto inside = [&](const sfs::Entity& entity)
  { return entity == root || sfs::hierarchy::isAncestor(root, entity); };

  for (const TypeInfo* type : sfs::reflect::types().referencingTypes())
  {
    for (const sfs::Entity& holder : scene.holdersOf(*type))
    {
      if (inside(holder))
        continue; // the instance's own: its entry names them

      void* object = type->component.get(holder);

      if (!object)
        continue;

      const auto note =
          [&](const FieldInfo& field, uint32_t item, const sfs::Entity& target)
      {
        if (!target.isValid() || !inside(target))
          return;

        Inbound ref{holder, type, &field, item};

        if (!locate(target, root, ref))
        {
          LOG_WARN(entityLabel(holder) + " " + type->name + "." + field.name +
                   " names " + entityLabel(target) +
                   ", which its instance can't name again once rebuilt");
          return;
        }

        out.push_back(std::move(ref));
      };

      for (const FieldInfo& field : type->fields)
        if (field.kind == FieldKind::Entity)
          note(field, NO_ITEM, field.in<sfs::Entity>(object));
        else if (field.kind == FieldKind::EntityList)
        {
          const auto& targets = field.in<std::vector<sfs::Entity>>(object);

          for (std::size_t i = 0; i < targets.size(); ++i)
            note(field, static_cast<uint32_t>(i), targets[i]);
        }
    }
  }

  // Relationships onto the instance's entities, found from their side: the
  // sources of each relationship type that targets one of them.
  std::vector<sfs::Entity> branch{root};

  for (const sfs::Entity& entity : sfs::hierarchy::descendants(root))
    branch.push_back(entity);

  const SceneSerializer serializer(sfs::reflect::types(), nullptr);
  std::vector<sfs::EntityView> sources;

  for (const TypeInfo& type : sfs::reflect::types().types())
  {
    if (!type.relation)
      continue;

    for (const sfs::Entity& target : branch)
    {
      if (!type.relationOps.hasSources(target))
        continue;

      type.relationOps.sources(target, sources);

      for (const sfs::EntityView& view : sources)
      {
        const sfs::Entity source = scene.getEntity(view);

        if (inside(source))
          continue; // the instance's own: its entry names them

        Inbound ref{source, &type};
        void* object = type.component.get(source);
        ref.data = serializer.saveObject(type, object);

        // saveObject() leaves entity fields out: they're kept as they are.
        for (const FieldInfo& field : type.fields)
          if (field.kind == FieldKind::Entity)
            ref.entities.push_back({field.in<sfs::Entity>(object)});
          else if (field.kind == FieldKind::EntityList)
            ref.entities.push_back(field.in<std::vector<sfs::Entity>>(object));

        // One that can't be found again is still taken off before the
        // rebuild, so the instance's destruction doesn't take its source
        // with it; restore() then logs it as removed.
        ref.located = locate(target, root, ref);

        if (!ref.located)
          LOG_WARN(entityLabel(source) + "'s " + type.displayName + " " +
                   entityLabel(target) +
                   " can't be named again once its instance is rebuilt");

        out.push_back(std::move(ref));
      }
    }
  }

  return out;
}

void detach(const std::vector<Inbound>& refs)
{
  for (const Inbound& ref : refs)
    if (!ref.field && ref.holder.isValid())
      ref.type->relationOps.unrelate(ref.holder);
}

void restore(const std::vector<Inbound>& refs,
             const sfs::Entity& root,
             sfs::Scene& scene)
{
  std::optional<std::unordered_map<uint32_t, sfs::Entity>> byId;
  const auto targetOf = [&](const Inbound& ref)
  {
    sfs::Entity through = root;

    if (ref.sceneId)
    {
      if (!byId)
        byId = SceneSerializer::sceneIdHolders(scene);

      const auto it = byId->find(*ref.sceneId);
      through = it != byId->end() ? it->second : sfs::Entity();
    }

    return through.isValid() ? SceneSerializer::entityAtPath(through, ref.path)
                             : sfs::Entity();
  };

  // Relationships first: their data comes back with them, before any entity
  // field in it is pointed at the instance again below.
  const SceneSerializer serializer(sfs::reflect::types(), nullptr);

  for (const Inbound& ref : refs)
  {
    if (ref.field || !ref.holder.isValid())
      continue;

    const sfs::Entity target = ref.located ? targetOf(ref) : sfs::Entity();

    if (!target.isValid())
    {
      LOG_WARN(entityLabel(ref.holder) + "'s " + ref.type->displayName +
               ": its target is gone from " + entityLabel(root) +
               "; the relationship is removed");
      continue;
    }

    if (!ref.type->relationOps.relate(ref.holder, target))
      continue;

    void* object = ref.type->component.get(ref.holder);
    serializer.loadObject(*ref.type, object, ref.data);
    std::size_t kept = 0;

    for (const FieldInfo& field : ref.type->fields)
    {
      if (!sfs::reflect::isEntityField(field) || kept >= ref.entities.size())
        continue;

      const std::vector<sfs::Entity>& targets = ref.entities[kept++];

      if (field.kind == FieldKind::Entity)
        field.in<sfs::Entity>(object) =
            targets.empty() ? sfs::Entity() : targets.front();
      else
        field.in<std::vector<sfs::Entity>>(object) = targets;
    }
  }

  for (const Inbound& ref : refs)
  {
    void* object = ref.field && ref.holder.isValid()
                       ? ref.type->component.get(ref.holder)
                       : nullptr;

    if (!object)
      continue;

    if (ref.item != NO_ITEM &&
        ref.item >= ref.field->in<std::vector<sfs::Entity>>(object).size())
      continue;

    const sfs::Entity target = targetOf(ref);

    if (!target.isValid())
      LOG_WARN(entityLabel(ref.holder) + " " + ref.type->name + "." +
               ref.field->name + ": its target is gone from " +
               entityLabel(root) + "; left empty");

    slotOf(*ref.field, object, ref.item) = target;
  }
}

std::string namePath(const sfs::Entity& entity, const sfs::Entity& root)
{
  std::vector<std::string> names;

  for (sfs::Entity at = entity; at.isValid() && at != root;
       at = sfs::hierarchy::parentOf(at))
    names.push_back(entityLabel(at));

  std::string path;

  for (auto it = names.rbegin(); it != names.rend(); ++it)
    path += (path.empty() ? "" : "/") + *it;

  return path;
}

} // namespace references
