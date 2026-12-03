#include "scene/deletion.h"

#include "editorContext.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/reflection/reflection.h"
#include "engine/runtime/sceneManager/scene.h"
#include "history/editorHistory.h"
#include "scene/editorScene.h"
#include "scene/entityLabel.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace deletion
{

Cascade cascadeOf(sfs::Scene& scene, const std::vector<sfs::Entity>& doomed)
{
  Cascade cascade;
  std::vector<sfs::Entity> branches;

  for (const sfs::Entity& entity : doomed)
  {
    if (!entity.isValid())
      continue;

    branches.push_back(entity);

    for (const sfs::Entity& below : sfs::hierarchy::descendants(entity))
      branches.push_back(below);
  }

  std::vector<sfs::Entity> found;
  scene.deletedWith(branches, found);
  const auto inBranches = [&](const sfs::Entity& entity)
  {
    return std::any_of(
        doomed.begin(),
        doomed.end(),
        [&](const sfs::Entity& top)
        { return top == entity || sfs::hierarchy::isAncestor(top, entity); });
  };

  for (const sfs::Entity& entity : found)
    if (!inBranches(entity))
      cascade.also.push_back(entity);

  if (cascade.also.empty())
    return cascade;

  // The delete-policy relationships the cascade goes through: those whose
  // sources go because their targets do.
  std::vector<sfs::Entity::EntityId> deleted;
  deleted.reserve(branches.size() + found.size());

  for (const sfs::Entity& entity : branches)
    deleted.push_back(entity.getId());

  for (const sfs::Entity& entity : found)
    deleted.push_back(entity.getId());

  std::sort(deleted.begin(), deleted.end());

  for (const sfs::reflect::TypeInfo& type : sfs::reflect::types().types())
  {
    if (!type.relation ||
        type.relationOps.onDeleteTarget != sfs::OnDeleteTarget::Delete)
      continue;

    const auto through = [&](const sfs::Entity& entity)
    {
      const sfs::EntityView target = type.relationOps.target(entity);
      return target.isValid() &&
             std::binary_search(deleted.begin(), deleted.end(), target.getId());
    };

    if (std::any_of(cascade.also.begin(), cascade.also.end(), through))
      cascade.through.push_back(type.displayName);
  }

  return cascade;
}

std::string confirmation(const std::vector<sfs::Entity>& doomed,
                         const Cascade& cascade)
{
  const bool one = doomed.size() == 1;
  const std::string what = one ? entityLabel(doomed.front())
                               : std::to_string(doomed.size()) + " entities";
  const std::string count =
      cascade.also.size() == 1
          ? std::string("1 entity that depends")
          : std::to_string(cascade.also.size()) + " entities that depend";
  std::string through;

  for (const std::string& name : cascade.through)
    through += (through.empty() ? "" : ", ") + name;

  return "Deleting " + what + " also deletes " + count + " on " +
         (one ? "it" : "them") + " (" + through + ")";
}

void destroy(EditorContext& context, const std::vector<sfs::Entity>& doomed)
{
  if (!context.scene || !context.history)
    return;

  context.history->change(
      [&]
      {
        for (const sfs::Entity& entity : doomed)
          if (entity.isValid())
            context.scene->destroyBranch(entity);

        // Whatever went, its own branch or with a relationship, leaves the
        // selection.
        std::erase_if(context.selectionGroup,
                      [](const sfs::Entity& entity)
                      { return !entity.isValid(); });

        if (!context.selection.isValid())
        {
          context.selection = {};
          context.selectionGroup.clear();
        }
      });
}

void request(EditorContext& context, std::vector<sfs::Entity> doomed)
{
  if (!context.scene || doomed.empty())
    return;

  Cascade cascade = cascadeOf(*context.scene, doomed);

  if (cascade.also.empty())
  {
    destroy(context, doomed);
    return;
  }

  context.deleteToConfirm = Request{std::move(doomed), std::move(cascade)};
}

} // namespace deletion
