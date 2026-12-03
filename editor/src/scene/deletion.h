#pragma once

#include "engine/core/ecs/entity.h"

#include <string>
#include <vector>

namespace sfs
{
class Scene;
} // namespace sfs

struct EditorContext;

// Deleting entities in the editor. A delete goes through the engine's flush,
// so relationships apply their declared policy: a `delete`-policy source goes
// with its target. A delete that would take such others with it is confirmed
// first, naming what goes and through which relationships.
namespace deletion
{

/** What deleting some entities would also delete, and why. */
struct Cascade
{
  /** The entities that go with them (not in their branches), in the order
   * found. */
  std::vector<sfs::Entity> also;
  /**
   * The display names of the `delete`-policy relationships they go through
   * (a source's whose target is deleted), each once.
   */
  std::vector<std::string> through;
};

/** A Delete waiting to be confirmed: what it deletes, and what goes too. */
struct Request
{
  /** The entities to delete. */
  std::vector<sfs::Entity> doomed;
  /** What goes with them (cascadeOf()), worked out when it was asked for. */
  Cascade cascade;
};

/**
 * What deleting `doomed` (each with everything below it) would also delete:
 * the sources of `delete`-policy relationships pointing into them, and at
 * those in turn (Scene::deletedWith()).
 *
 * @param scene  the scene they're in
 * @param doomed the entities to delete
 * @return what else goes; empty when nothing does
 */
Cascade cascadeOf(sfs::Scene& scene, const std::vector<sfs::Entity>& doomed);

/**
 * The confirmation's sentence: "Deleting Turret also deletes 3 entities that
 * depend on it (Fired By)".
 *
 * @param doomed  the entities to delete
 * @param cascade what cascadeOf() gave for them
 * @return the sentence
 */
std::string confirmation(const std::vector<sfs::Entity>& doomed,
                         const Cascade& cascade);

/**
 * Delete entities and everything below them as one undo step, with whatever
 * their relationships take with them. The selection loses what's gone (inside
 * the step, so undo brings it back selected).
 *
 * @param context the editor (its scene, history and selection)
 * @param doomed  the entities to delete
 */
void destroy(EditorContext& context, const std::vector<sfs::Entity>& doomed);

/**
 * The editor's Delete: destroy() at once, or, when it would take other
 * entities with it, hand them and what goes with them to the app's
 * confirmation (EditorContext::deleteToConfirm).
 *
 * @param context the editor
 * @param doomed  the entities to delete
 */
void request(EditorContext& context, std::vector<sfs::Entity> doomed);

} // namespace deletion
