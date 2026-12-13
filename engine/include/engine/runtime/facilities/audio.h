#pragma once

#include "engine/core/components/audioSourceComponent.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/audio/audioDevice.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <string_view>

namespace sfs
{

class AudioSystem;

namespace facility
{

/**
 * The game's sound, as game code plays it (`audio()` on a System, Service,
 * GameObject or Scene), as Unity's `AudioSource.PlayClipAtPoint` and
 * `AudioMixer`: one-off sounds, here or at a point in the world, the music,
 * and the volumes. A sound an entity keeps making (an engine's hum, a radio)
 * is its AudioSourceComponent.
 *
 *   audio().playAt("sounds/shot.wav", muzzle, 0.8f);
 *   audio().playMusic("music/arena.ogg", 2.0f);
 *   audio().setVolume(sfs::AudioBus::Music, settings.music);
 *
 * A clip is an audio asset: "asset:<id>", or its path in the project. It's
 * loaded the first time it plays (preload() to load it before). Sounds are
 * presentation: a headless run, or a machine with no sound, plays none, and
 * the calls do nothing (play() gives no sound), so gameplay never depends on
 * one.
 *
 * A value handle, valid for the step that got it: get it where it's used and
 * keep it in no member.
 */
class Audio
{
public:
  /** @return whether sounds are heard: a scene with sound, and a device */
  bool available() const;

  /**
   * The audio of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade; with no AudioSystem, only the volumes work
   */
  static Audio in(Registry* registry);

  /**
   * Plays a clip once, the same everywhere (a UI's click, a pickup).
   * @param clip the clip ("asset:<id>", or its path in the project)
   * @param volume how loud, 0 to 1
   * @return the sound, to stop it or ask whether it plays; none if nothing
   *         plays
   */
  AudioVoice play(std::string_view clip, float volume = 1.0f) const;

  /**
   * Plays a clip once from a point in the world, heard from the listener as
   * it was when the clip began: panned, full within `minDistance`, fading to
   * nothing at `maxDistance`.
   * @param clip the clip ("asset:<id>", or its path in the project)
   * @param position where it's heard from
   * @param volume how loud, 0 to 1
   * @param minDistance how near it's heard at full volume, in metres
   * @param maxDistance how far it's heard at all, in metres
   * @return the sound; none if nothing plays (out of earshot, say)
   */
  AudioVoice playAt(std::string_view clip,
                    const glm::vec3& position,
                    float volume = 1.0f,
                    float minDistance = 2.0f,
                    float maxDistance = 40.0f) const;

  /**
   * Whether a sound still plays.
   * @param voice the sound (play(), playAt())
   * @return false once it has ended or been stopped
   */
  bool playing(const AudioVoice& voice) const;

  /**
   * Plays a clip as the music, streamed, in place of the music playing. It
   * plays on across scenes, until stopMusic() or other music.
   * @param clip the clip ("asset:<id>", or its path in the project)
   * @param fadeSeconds how long it fades in
   * @param loop whether it starts over when it ends
   * @return whether it plays
   */
  bool playMusic(std::string_view clip,
                 float fadeSeconds = 1.0f,
                 bool loop = true) const;

  /**
   * Loads a clip now, so its first play doesn't wait for its file (a level's
   * sounds, as it starts).
   * @param clip the clip ("asset:<id>", or its path in the project)
   * @return whether it's loaded
   */
  bool preload(std::string_view clip) const;

  /**
   * Sets a bus's volume, for every scene (a settings menu's sliders).
   * @param bus Master (everything), Effects (every sound but the music) or
   *        Music
   * @param volume 0 to 1
   */
  void setVolume(AudioBus bus, float volume) const;

  /**
   * Stops a sound (nothing if it has ended).
   * @param voice the sound (play(), playAt())
   */
  void stop(const AudioVoice& voice) const;

  /**
   * Stops the music.
   * @param fadeSeconds how long it fades out
   */
  void stopMusic(float fadeSeconds = 1.0f) const;

  /**
   * A bus's volume.
   * @param bus the bus
   * @return 0 to 1
   */
  float volume(AudioBus bus) const;

private:
  inline explicit Audio(AudioSystem* audio) : m_audio(audio) {}

  AudioSystem* m_audio = nullptr;
};

} // namespace facility

inline facility::Audio System::audio() const
{
  return facility::Audio::in(registry);
}

inline facility::Audio Service::audio() const
{
  return facility::Audio::in(m_registry);
}

inline facility::Audio GameObject::audio() const
{
  return m_scene ? m_scene->audio() : facility::Audio::in(nullptr);
}

inline facility::Audio Scene::audio()
{
  return facility::Audio::in(&m_registry);
}

} // namespace sfs
