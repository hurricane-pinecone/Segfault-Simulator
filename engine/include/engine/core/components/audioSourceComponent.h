#pragma once

#include <cstdint>
#include <string>

namespace sfs
{

/**
 * A sound as it plays: the mixer's voice it plays on, and which use of that
 * voice it is, so a voice taken for another sound since reads as finished.
 * Given by facility::Audio's play() and playAt(), and kept on an
 * AudioSourceComponent while its clip plays. Default: no sound.
 */
struct AudioVoice
{
  /** The voice; -1: none. */
  int32_t channel = -1;
  /** Which use of the voice this sound is (counting from 1). */
  uint32_t generation = 0;
};

/**
 * A sound an entity makes, as Unity's AudioSource and Godot's
 * AudioStreamPlayer3D: a clip that plays from the entity's position (or
 * everywhere, not `spatial`), heard from the scene's listener
 * (AudioListenerComponent, else the active camera). AudioSystem plays it.
 *
 * Set `playing` to play it, clear it to stop it; a clip that doesn't loop
 * clears it as it ends, so setting it again plays it again. Sounds are
 * presentation: a headless run plays none, so gameplay never waits on one.
 * One-off sounds (a shot, a hit) need no entity: facility::Audio's play() and
 * playAt().
 *
 * @param std::string clip - the sound: an audio asset ("asset:<id>", or its
 *        path in the project: "sounds/door.ogg"), .wav, .ogg, .mp3 or .flac
 * @param float volume - how loud, 0 to 1
 * @param bool loop - whether it starts over when it ends (an engine's hum,
 *        a fire's crackle)
 * @param bool playing - whether it's playing: set to play, cleared to stop
 * @param bool spatial - whether it's heard from where the entity is (panned
 *        and fainter with distance); off: the same everywhere (music, a UI)
 * @param float minDistance - how near it's heard at full volume, in metres
 * @param float maxDistance - how far it's heard at all, in metres
 */
struct [[sfs::component]] AudioSourceComponent
{
  std::string clip;
  [[sfs::range(0, 1)]] float volume = 1.0f;
  bool loop = false;
  bool playing = false;
  bool spatial = true;
  [[sfs::range(0, 100)]] float minDistance = 2.0f;
  [[sfs::range(0, 1000)]] float maxDistance = 40.0f;

  /** The clip `voice` plays, to tell when `clip` changes (AudioSystem's). */
  [[sfs::hide]] std::string clipPlayed;
  /** The voice its clip plays on, while it plays (AudioSystem's). */
  [[sfs::hide]] AudioVoice voice;
};

} // namespace sfs
