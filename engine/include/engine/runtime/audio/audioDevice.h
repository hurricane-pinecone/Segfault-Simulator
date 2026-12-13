#pragma once

#include "engine/core/components/audioSourceComponent.h"
#include "engine/runtime/audio/spatialMix.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct Mix_Chunk;
struct _Mix_Music;

namespace sfs
{

/** A group of sounds whose volume is set together. */
enum class AudioBus : uint8_t
{
  /** Everything. */
  Master,
  /** Every sound but the music. */
  Effects,
  /** The music. */
  Music,
};

/**
 * The game's sound output, one per process: SDL_mixer's mixer, a fixed set of
 * voices, the clips loaded and the music playing. Game opens it once SDL's
 * audio starts, and closes it as it ends; closed (a headless run, no audio
 * device, a tool or test), everything is a no-op. Engine-internal: game code
 * plays sounds through facility::Audio and AudioSourceComponent.
 *
 * Memory: the voices' state is fixed arrays of VOICES each (about 1 KB); a
 * clip is decoded to PCM when first played and kept until the device closes
 * (SDL_mixer's Mix_Chunk, its index in a list and its file in a map). Playing
 * allocates nothing once its clip is loaded. Thread-safe: any thread may play.
 */
class AudioDevice
{
public:
  AudioDevice() = default;

  AudioDevice(const AudioDevice&) = delete;

  ~AudioDevice();

  AudioDevice& operator=(const AudioDevice&) = delete;

  /**
   * A clip's index, loading its file the first time it's asked for. A file
   * that can't be loaded is logged once, and not tried again.
   * @param file the clip's file (.wav, .ogg, .mp3, .flac)
   * @return its index; -1 when it can't be loaded or the device is closed
   */
  int32_t clip(const std::filesystem::path& file);

  /** Stops every sound and the music, and frees the clips. */
  void close();

  /** @return whether it's open: sounds are heard */
  bool isOpen() const;

  /**
   * Opens the mixer on SDL's audio, which must have started. Logs why when
   * it can't: the game then runs silent.
   * @return whether it's open
   */
  bool open();

  /**
   * Pauses or resumes a sound.
   * @param voice the sound
   * @param paused whether it's paused
   */
  void pause(const AudioVoice& voice, bool paused);

  /**
   * Plays a clip on a free voice, or the oldest sound's when none is free.
   * @param clip the clip's index (clip())
   * @param volume how loud, 0 to 1, before the Effects and Master buses
   * @param loop whether it starts over when it ends
   * @return the sound; none (channel -1) if it can't play
   */
  AudioVoice play(int32_t clip, float volume, bool loop);

  /**
   * Whether a sound is still playing: it hasn't ended or been stopped, and
   * its voice hasn't been taken for another.
   * @param voice the sound
   * @return whether it plays (paused counts)
   */
  bool playing(const AudioVoice& voice) const;

  /**
   * Plays a file as the music, streamed (not decoded whole), replacing the
   * music playing, which fades out first.
   * @param file the music's file
   * @param fadeSeconds how long it fades in
   * @param loop whether it starts over when it ends
   * @return whether it plays
   */
  bool
  playMusic(const std::filesystem::path& file, float fadeSeconds, bool loop);

  /**
   * Places a sound around the listener; only told to the mixer when it
   * changed.
   * @param voice the sound
   * @param mix where it's heard from (spatialMix())
   */
  void setPosition(const AudioVoice& voice, const SpatialMix& mix);

  /**
   * Sets a bus's volume.
   * @param bus the bus
   * @param volume 0 to 1
   */
  void setVolume(AudioBus bus, float volume);

  /**
   * Sets a sound's volume.
   * @param voice the sound
   * @param volume 0 to 1, before the Effects and Master buses
   */
  void setVolume(const AudioVoice& voice, float volume);

  /**
   * Stops a sound (no-op if it has ended).
   * @param voice the sound
   */
  void stop(const AudioVoice& voice);

  /**
   * Stops the music.
   * @param fadeSeconds how long it fades out
   */
  void stopMusic(float fadeSeconds);

  /**
   * A bus's volume.
   * @param bus the bus
   * @return 0 to 1
   */
  float volume(AudioBus bus) const;

  /** How many sounds play at once; a sound beyond it takes the oldest's voice.
   */
  static constexpr int VOICES = 48;

private:
  // A voice's state; `started` and `finished` count the uses it began and
  // ended (the mixer's thread ends them), so a voice plays use `started`
  // while they differ.
  struct Voice
  {
    std::atomic<uint32_t> started{0};
    std::atomic<uint32_t> finished{0};
    // When its sound began, counted in plays, to find the oldest.
    uint64_t began = 0;
    float volume = 1.0f;
    int16_t angle = 0;
    uint8_t distance = 0;
    bool placed = false;
  };

  void applyMusicVolume();
  // Tells the mixer a voice's volume, its buses' applied.
  void applyVolume(int channel);
  // The mixer's thread, as a voice ends.
  static void channelFinished(int channel);
  // Whether `voice` names a use of a voice that's still playing.
  bool current(const AudioVoice& voice) const;

  std::array<float, 3> m_buses{1.0f, 1.0f, 1.0f};
  std::vector<Mix_Chunk*> m_clips;
  std::unordered_map<std::string, int32_t> m_clipIndex;
  _Mix_Music* m_music = nullptr;
  mutable std::mutex m_mutex;
  std::atomic<bool> m_open{false};
  uint64_t m_plays = 0;
  std::array<Voice, VOICES> m_voices;
};

namespace detail
{

/** @return the process's sound output */
AudioDevice& audioDevice();

} // namespace detail

} // namespace sfs
