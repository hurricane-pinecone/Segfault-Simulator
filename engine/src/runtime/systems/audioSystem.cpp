#include "engine/runtime/systems/audioSystem.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/components/audioListenerComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/audio/spatialMix.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/rendering/util/activeCamera.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <filesystem>
#include <string>
#include <system_error>

namespace sfs
{

AudioSystem::AudioSystem(AssetStore* assets) : m_assets(assets) {}

AudioSystem::~AudioSystem()
{
  AudioDevice& device = detail::audioDevice();

  for (const Owner& owner : m_owners)
    if (owner.key != NO_OWNER)
      device.stop(owner.voice);
}

void AudioSystem::create()
{
  registerComponent<AudioSourceComponent>();
  registerComponent<TransformComponent>();
  setTimeStep(TimeStep::Real);
}

void AudioSystem::lateUpdate(double)
{
  m_listener = findListener();
  AudioDevice& device = detail::audioDevice();

  if (!device.isOpen())
    return;

  const bool paused = time().paused();

  for (auto [entity, source] : getEntities<AudioSourceComponent>())
    updateSource(entity, source, device, paused);

  m_paused = paused;
}

void AudioSystem::onEntityRemoved(const Entity& entity)
{
  // A source that's destroyed, or loses its component, takes its sound with
  // it, even when the component can't be read any more.
  const uint64_t key = entity.getKey();
  AudioDevice& device = detail::audioDevice();

  for (Owner& owner : m_owners)
    if (owner.key == key)
    {
      device.stop(owner.voice);
      owner = {};
    }
}

int32_t AudioSystem::clip(std::string_view clip)
{
  AudioDevice& device = detail::audioDevice();

  if (!device.isOpen() || clip.empty())
    return -1;

  const std::filesystem::path found = file(clip);
  return found.empty() ? -1 : device.clip(found);
}

std::filesystem::path AudioSystem::file(std::string_view clip)
{
  const AssetDatabase* database = m_assets ? m_assets->database() : nullptr;

  if (database)
  {
    if (const std::optional<AssetId> id = AssetId::parseReference(clip))
    {
      if (const AssetRecord* record = database->find(*id))
        return database->absolutePath(*record);
    }
    else if (const AssetRecord* record =
                 database->findByPath(std::filesystem::path(clip)))
      return database->absolutePath(*record);
  }

  std::error_code error;
  const std::filesystem::path file(clip);

  if (file.is_absolute() && std::filesystem::is_regular_file(file, error))
    return file;

  if (m_unresolved.emplace(clip).second)
    LOG_ERROR("No sound \"" + std::string(clip) +
              "\": it's no audio asset or file");

  return {};
}

glm::mat4 AudioSystem::findListener() const
{
  if (!registry)
    return glm::mat4(1.0f);

  for (auto [entity] :
       registry
           ->query<With<AudioListenerComponent>, With<TransformComponent>>())
    return hierarchy::worldMatrix(entity);

  if (const Entity camera = findActiveCamera(*registry))
    return hierarchy::worldMatrix(camera);

  return glm::mat4(1.0f);
}

void AudioSystem::release(const AudioVoice& voice)
{
  if (voice.channel >= 0 && voice.channel < AudioDevice::VOICES)
    m_owners[voice.channel] = {};
}

void AudioSystem::updateSource(const Entity& entity,
                               AudioSourceComponent& source,
                               AudioDevice& device,
                               bool paused)
{
  if (source.voice.channel >= 0)
  {
    // Ended by itself (or its voice was taken for a newer sound): it has
    // played. Stopped, or its clip changed: done with, and a new clip starts.
    if (!device.playing(source.voice))
      source.playing = false;
    else if (source.playing && source.clip == source.clipPlayed)
    {
      if (paused != m_paused)
        device.pause(source.voice, paused);
    }
    else
      device.stop(source.voice);

    if (!device.playing(source.voice))
    {
      release(source.voice);
      source.voice = {};
    }
  }

  // A sound starts once the game goes on.
  if (source.voice.channel < 0)
  {
    if (!source.playing || paused)
      return;

    source.clipPlayed = source.clip;
    source.voice = device.play(clip(source.clip), source.volume, source.loop);

    // Nothing to play: logged as its clip was looked up.
    if (source.voice.channel < 0)
    {
      source.playing = false;
      return;
    }

    m_owners[source.voice.channel] = {entity.getKey(), source.voice};
  }

  float volume = source.volume;

  if (source.spatial)
  {
    const SpatialMix mix =
        spatialMix(m_listener,
                   glm::vec3(hierarchy::worldMatrix(entity)[3]),
                   source.minDistance,
                   source.maxDistance);
    device.setPosition(source.voice, mix);
    volume = mix.audible ? volume : 0.0f;
  }

  device.setVolume(source.voice, volume);
}

} // namespace sfs
