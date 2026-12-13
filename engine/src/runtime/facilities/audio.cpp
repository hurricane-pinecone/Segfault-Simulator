#include "engine/runtime/facilities/audio.h"

#include "engine/core/ecs/registry.h"
#include "engine/runtime/audio/audioDevice.h"
#include "engine/runtime/audio/spatialMix.h"
#include "engine/runtime/systems/audioSystem.h"

#include <filesystem>
#include <string_view>

namespace sfs::facility
{

bool Audio::available() const
{
  return m_audio && detail::audioDevice().isOpen();
}

Audio Audio::in(Registry* registry)
{
  return Audio(registry ? registry->tryGetSystem<AudioSystem>() : nullptr);
}

AudioVoice Audio::play(std::string_view clip, float volume) const
{
  if (!available())
    return {};

  return detail::audioDevice().play(m_audio->clip(clip), volume, false);
}

AudioVoice Audio::playAt(std::string_view clip,
                         const glm::vec3& position,
                         float volume,
                         float minDistance,
                         float maxDistance) const
{
  if (!available())
    return {};

  const SpatialMix mix =
      spatialMix(m_audio->listener(), position, minDistance, maxDistance);

  if (!mix.audible)
    return {};

  AudioDevice& device = detail::audioDevice();
  const AudioVoice voice = device.play(m_audio->clip(clip), volume, false);
  device.setPosition(voice, mix);
  return voice;
}

bool Audio::playing(const AudioVoice& voice) const
{
  return detail::audioDevice().playing(voice);
}

bool Audio::playMusic(std::string_view clip, float fadeSeconds, bool loop) const
{
  if (!available())
    return false;

  const std::filesystem::path file = m_audio->file(clip);
  return !file.empty() &&
         detail::audioDevice().playMusic(file, fadeSeconds, loop);
}

bool Audio::preload(std::string_view clip) const
{
  return available() && m_audio->clip(clip) >= 0;
}

void Audio::setVolume(AudioBus bus, float volume) const
{
  detail::audioDevice().setVolume(bus, volume);
}

void Audio::stop(const AudioVoice& voice) const
{
  detail::audioDevice().stop(voice);
}

void Audio::stopMusic(float fadeSeconds) const
{
  detail::audioDevice().stopMusic(fadeSeconds);
}

float Audio::volume(AudioBus bus) const
{
  return detail::audioDevice().volume(bus);
}

} // namespace sfs::facility
