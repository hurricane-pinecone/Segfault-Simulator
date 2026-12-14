#include "engine/runtime/audio/audioDevice.h"

#include "engine/core/logger/logger.h"

#include <glm/glm/common.hpp>
#include <SDL_mixer.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace sfs
{

namespace
{
// The mixer's output: CD-quality stereo, in chunks short enough (about
// 23 ms) that a shot is heard as it's fired.
constexpr int FREQUENCY = 44100;
constexpr int OUTPUT_CHANNELS = 2;
constexpr int CHUNK_SAMPLES = 1024;

// What SDL_mixer's volumes go up to.
constexpr float MIX_MAX = static_cast<float>(MIX_MAX_VOLUME);

int mixVolume(float volume)
{
  return static_cast<int>(
      std::lround(glm::clamp(volume, 0.0f, 1.0f) * MIX_MAX));
}

int fadeMilliseconds(float seconds)
{
  return static_cast<int>(std::lround(glm::max(seconds, 0.0f) * 1000.0f));
}

// SDL's paths are UTF-8.
std::string utf8(const std::filesystem::path& path)
{
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}
} // namespace

AudioDevice::~AudioDevice() { close(); }

int32_t AudioDevice::clip(const std::filesystem::path& file)
{
  if (!isOpen())
    return -1;

  const std::string key = utf8(file.lexically_normal());
  const std::lock_guard lock(m_mutex);

  if (const auto found = m_clipIndex.find(key); found != m_clipIndex.end())
    return m_clips[found->second] ? found->second : -1;

  Mix_Chunk* chunk = Mix_LoadWAV(key.c_str());

  if (!chunk)
    LOG_ERROR("Can't load the sound " + key + ": " + Mix_GetError());

  const auto index = static_cast<int32_t>(m_clips.size());
  m_clips.push_back(chunk);
  m_clipIndex.emplace(key, index);
  return chunk ? index : -1;
}

void AudioDevice::close()
{
  if (!m_open.exchange(false))
    return;

  Mix_HaltChannel(-1);
  Mix_HaltMusic();
  Mix_ChannelFinished(nullptr);
  const std::lock_guard lock(m_mutex);

  for (Mix_Chunk* chunk : m_clips)
    if (chunk)
      Mix_FreeChunk(chunk);

  m_clips.clear();
  m_clipIndex.clear();

  if (m_music)
    Mix_FreeMusic(m_music);

  m_music = nullptr;
  Mix_CloseAudio();
  Mix_Quit();
}

bool AudioDevice::isOpen() const { return m_open.load(); }

bool AudioDevice::open()
{
  if (isOpen())
    return true;

    // Compressed clips need their decoders; .wav needs none. The browser's
    // mixer has no FLAC decoder.
#ifdef __EMSCRIPTEN__
  const int wanted = MIX_INIT_OGG | MIX_INIT_MP3;
#else
  const int wanted = MIX_INIT_OGG | MIX_INIT_MP3 | MIX_INIT_FLAC;
#endif

  if ((Mix_Init(wanted) & wanted) != wanted)
    LOG_WARN(std::string("Some sound formats won't load: ") + Mix_GetError());

  if (Mix_OpenAudio(
          FREQUENCY, MIX_DEFAULT_FORMAT, OUTPUT_CHANNELS, CHUNK_SAMPLES) != 0)
  {
    LOG_WARN(std::string("No sound mixer, the game runs without sound: ") +
             Mix_GetError());
    Mix_Quit();
    return false;
  }

  Mix_AllocateChannels(VOICES);
  Mix_ChannelFinished(&AudioDevice::channelFinished);
  m_open = true;
  applyMusicVolume();
  return true;
}

void AudioDevice::pause(const AudioVoice& voice, bool paused)
{
  if (!current(voice))
    return;

  if (paused)
    Mix_Pause(voice.channel);
  else
    Mix_Resume(voice.channel);
}

AudioVoice AudioDevice::play(int32_t clip, float volume, bool loop)
{
  if (!isOpen() || clip < 0)
    return {};

  const std::lock_guard lock(m_mutex);

  if (clip >= static_cast<int32_t>(m_clips.size()) || !m_clips[clip])
    return {};

  // A free voice, else the oldest sound's. Halting it ends its use of the
  // voice (channelFinished) before this one begins.
  int channel = 0;
  bool free = false;

  for (int i = 0; i < VOICES && !free; ++i)
  {
    const Voice& voice = m_voices[i];
    free = voice.started.load() == voice.finished.load();

    if (free || voice.began < m_voices[channel].began)
      channel = i;
  }

  if (!free)
    Mix_HaltChannel(channel);

  Voice& slot = m_voices[channel];
  slot.began = ++m_plays;
  const uint32_t generation = slot.started.load() + 1;
  slot.finished.store(generation - 1);
  slot.started.store(generation);
  slot.volume = volume;
  slot.placed = false;
  Mix_SetPosition(channel, 0, 0); // unplaced, as a sound with no position is
  applyVolume(channel);

  if (Mix_PlayChannel(channel, m_clips[clip], loop ? -1 : 0) < 0)
  {
    slot.finished.store(generation);
    LOG_WARN(std::string("A sound didn't play: ") + Mix_GetError());
    return {};
  }

  return {channel, generation};
}

bool AudioDevice::playing(const AudioVoice& voice) const
{
  return current(voice);
}

bool AudioDevice::playMusic(const std::filesystem::path& file,
                            float fadeSeconds,
                            bool loop)
{
  if (!isOpen())
    return false;

  const std::string path = utf8(file);
  Mix_Music* music = Mix_LoadMUS(path.c_str());

  if (!music)
  {
    LOG_ERROR("Can't load the music " + path + ": " + Mix_GetError());
    return false;
  }

  const std::lock_guard lock(m_mutex);
  Mix_HaltMusic();

  if (m_music)
    Mix_FreeMusic(m_music);

  m_music = music;
  applyMusicVolume();

  if (Mix_FadeInMusic(m_music, loop ? -1 : 1, fadeMilliseconds(fadeSeconds)) !=
      0)
  {
    LOG_WARN("The music " + path + " didn't play: " + Mix_GetError());
    return false;
  }

  return true;
}

void AudioDevice::setPosition(const AudioVoice& voice, const SpatialMix& mix)
{
  if (!current(voice))
    return;

  Voice& slot = m_voices[voice.channel];

  if (slot.placed && slot.angle == mix.angle && slot.distance == mix.distance)
    return;

  slot.angle = mix.angle;
  slot.distance = mix.distance;
  slot.placed = true;
  Mix_SetPosition(voice.channel, mix.angle, mix.distance);
}

void AudioDevice::setVolume(AudioBus bus, float volume)
{
  const std::lock_guard lock(m_mutex);
  m_buses[static_cast<std::size_t>(bus)] = glm::clamp(volume, 0.0f, 1.0f);

  if (!isOpen())
    return;

  for (int channel = 0; channel < VOICES; ++channel)
    applyVolume(channel);

  applyMusicVolume();
}

void AudioDevice::setVolume(const AudioVoice& voice, float volume)
{
  if (!current(voice))
    return;

  const std::lock_guard lock(m_mutex);
  Voice& slot = m_voices[voice.channel];

  if (slot.volume == volume)
    return;

  slot.volume = volume;
  applyVolume(voice.channel);
}

void AudioDevice::stop(const AudioVoice& voice)
{
  if (current(voice))
    Mix_HaltChannel(voice.channel);
}

void AudioDevice::stopMusic(float fadeSeconds)
{
  if (isOpen())
    Mix_FadeOutMusic(fadeMilliseconds(fadeSeconds));
}

float AudioDevice::volume(AudioBus bus) const
{
  const std::lock_guard lock(m_mutex);
  return m_buses[static_cast<std::size_t>(bus)];
}

void AudioDevice::applyMusicVolume()
{
  Mix_VolumeMusic(
      mixVolume(m_buses[static_cast<std::size_t>(AudioBus::Master)] *
                m_buses[static_cast<std::size_t>(AudioBus::Music)]));
}

void AudioDevice::applyVolume(int channel)
{
  const float buses = m_buses[static_cast<std::size_t>(AudioBus::Master)] *
                      m_buses[static_cast<std::size_t>(AudioBus::Effects)];
  Mix_Volume(channel, mixVolume(m_voices[channel].volume * buses));
}

void AudioDevice::channelFinished(int channel)
{
  if (channel < 0 || channel >= VOICES)
    return;

  Voice& slot = detail::audioDevice().m_voices[channel];
  slot.finished.store(slot.started.load());
}

bool AudioDevice::current(const AudioVoice& voice) const
{
  if (!isOpen() || voice.channel < 0 || voice.channel >= VOICES)
    return false;

  const Voice& slot = m_voices[voice.channel];
  return slot.started.load() == voice.generation &&
         slot.finished.load() != voice.generation;
}

namespace detail
{

AudioDevice& audioDevice()
{
  static AudioDevice device;
  return device;
}

} // namespace detail

} // namespace sfs
