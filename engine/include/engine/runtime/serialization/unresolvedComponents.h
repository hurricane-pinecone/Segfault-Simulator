#pragma once

#include <nlohmann/json.hpp>

namespace sfs
{

/**
 * Saved data that couldn't be applied when its entity loaded, kept to be
 * written back. SceneSerializer keeps it here, verbatim, instead of dropping
 * it: it is saved back unchanged, and applies the next time the entity loads
 * once it can.
 */
struct [[sfs::component]] UnresolvedComponents
{
  /**
   * Components whose type isn't registered right now (typically a game
   * component whose module hasn't been built or loaded yet), and
   * relationships that couldn't be added (their target missing or null, or
   * refused by one_to_one), each with its "$target" as saved:
   * { "TypeName": { fields... }, ... }. A relationship's is dropped once the
   * entity has that relationship again and is saved.
   */
  nlohmann::json components = nlohmann::json::object();
  /**
   * On an instance root: the parts of its saved entry that name entities its
   * prefab no longer has (a model node renamed or deleted in its source
   * file), in the entry's own form: { "$overrides": { path: patch },
   * "$removed": [ path ], "$added": [ entry ] }, each only if it has any,
   * with "$removedAt" and "$addedAt" giving each list item's place in the
   * entry, so it's saved back there. Null when there are none.
   */
  nlohmann::json overrides;
  /**
   * Entity references whose saved target didn't exist when the entity
   * loaded, as saved: { "TypeName": { "field": value } }, an EntityList's
   * value an array with null for its items that resolved. A value is saved
   * back while its field (or item) stays empty; one relative to an instance
   * is kept relative to the entity's nearest instance root. Null when there
   * are none.
   */
  nlohmann::json refs;
};

/**
 * A scene file's scene data whose type isn't registered right now (typically
 * a game's, whose module hasn't been built or loaded yet), kept by
 * SceneSerializer as the scene's own scene data and saved back unchanged, to
 * apply the next time the scene loads once it can.
 */
struct [[sfs::scene_data]] UnresolvedSceneData
{
  /** { "TypeName": { fields... }, ... }, as read. */
  nlohmann::json types = nlohmann::json::object();
};

} // namespace sfs
