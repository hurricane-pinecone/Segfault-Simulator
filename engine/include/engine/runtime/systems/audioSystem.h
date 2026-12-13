#pragma once

#include "engine/core/components/audioSourceComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/audio/audioDevice.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>

namespace sfs
{

class AssetStore;

/**
 * Plays the scene's sounds: each AudioSourceComponent's clip, started and
 * stopped as its `playing` says, placed around the listener (the first
 * AudioListenerComponent, else the active camera) each frame, and paused
 * while the game is. One-off sounds are played through it by facility::Audio.
 * The sounds go out through the process's AudioDevice; a headless run, which
 * presents nothing, has none.
 *
 * Its own data: the listener's matrix, and which entity each voice plays for
 * (an index from voice to source, so a source that goes stops its sound).
 * Per frame: one pass over the sources, telling the mixer only what changed;
 * nothing allocated once their clips are loaded.
 *
 * Every StandardScene has one. Game code uses it through components and its
 * audio() facility (facility::Audio).
 */
class AudioSystem : public System
{
public:
  /**
   * @param assets the scene's asset store, for clips named by asset; null:
   *        clips are only files
   */
  explicit AudioSystem(AssetStore* assets);
  /** Stops its sources' sounds. */
  ~AudioSystem() override;

  /** Sounds are only heard: a headless run leaves the system out. */
  bool presentation() const override { return true; }

  /**
   * A clip's index in the AudioDevice, loading it the first time. A name
   * that's no asset or file is logged once.
   * @param clip an audio asset ("asset:<id>"), its path in the project, or a
   *        file's absolute path
   * @return its index; -1 when it isn't found or there's no sound
   */
  int32_t clip(std::string_view clip);

  /**
   * The file a clip names.
   * @param clip an audio asset ("asset:<id>"), its path in the project, or a
   *        file's absolute path
   * @return its absolute path; empty (logged once a name) when it names none
   */
  std::filesystem::path file(std::string_view clip);

  /** @return the listener's world matrix as of the system's last update */
  inline const glm::mat4& listener() const { return m_listener; }

protected:
  void create() override;
  void lateUpdate(double deltaTime) override;
  void onEntityRemoved(const Entity& entity) override;

private:
  static constexpr uint64_t NO_OWNER = std::numeric_limits<uint64_t>::max();

  // A voice's sound, and the source it plays for (Entity::getKey()).
  struct Owner
  {
    uint64_t key = NO_OWNER;
    AudioVoice voice;
  };

  // The world matrix of the scene's listener; the identity with none.
  glm::mat4 findListener() const;
  // Forgets which source a sound played for.
  void release(const AudioVoice& voice);
  // Starts, stops, places and pauses one source's sound.
  void updateSource(const Entity& entity,
                    AudioSourceComponent& source,
                    AudioDevice& device,
                    bool paused);

  AssetStore* m_assets = nullptr;
  glm::mat4 m_listener{1.0f};
  std::array<Owner, AudioDevice::VOICES> m_owners{};
  bool m_paused = false;
  std::unordered_set<std::string> m_unresolved;
};

} // namespace sfs
