#pragma once

namespace sfs
{

/**
 * Destroys its entity, and everything below it, once its time runs out, as
 * Unreal's SetLifeSpan and Unity's Destroy(object, delay) do: a spent shell,
 * a gib, a corpse left lying. Add it to a spawned entity (or put it on a
 * prefab) and it goes on its own: the LifespanSystem every playing scene has
 * counts it down, so it never runs out while a scene is edited.
 */
struct [[sfs::component]] LifespanComponent
{
  /** Seconds of play left before it goes; set it again to give it longer. */
  [[sfs::range(0, 3600)]] float seconds = 5.0f;
};

} // namespace sfs
