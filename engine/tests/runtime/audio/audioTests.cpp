#include "../../testHarness.h"
#include "engine/core/components/audioListenerComponent.h"
#include "engine/core/components/audioSourceComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/audio/audioDevice.h"
#include "engine/runtime/audio/spatialMix.h"
#include "engine/runtime/facilities/audio.h"
#include "engine/runtime/systems/audioSystem.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <SDL.h>
#include <SDL_stdinc.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

// Sounds: where they're heard from (spatialMix), the mixer's voices
// (AudioDevice, on SDL's silent "dummy" driver), sources (AudioSystem) and
// the audio() facility.
using namespace sfs;

namespace
{

/** The log's lines from its making on, to count errors by. */
struct LogLines
{
  LogLines()
  {
    Logger::flush();
    sink = Logger::addSink([this](Logger::Level, const std::string& line)
                           { lines.push_back(line); });
  }
  ~LogLines() { Logger::removeSink(sink); }

  /** How many lines so far hold `text`. */
  std::size_t count(std::string_view text)
  {
    Logger::flush();
    return static_cast<std::size_t>(
        std::count_if(lines.begin(),
                      lines.end(),
                      [&](const std::string& line)
                      { return line.find(text) != std::string::npos; }));
  }

  std::vector<std::string> lines;
  Logger::SinkId sink;
};

/** Writes a mono 16-bit tone of `seconds` as a .wav file. */
void writeTone(const std::filesystem::path& file, float seconds)
{
  constexpr uint32_t RATE = 22050;
  const auto samples = static_cast<uint32_t>(seconds * RATE);
  const uint32_t bytes = samples * 2;
  std::ofstream out(file, std::ios::binary);
  const auto u32 = [&](uint32_t v)
  { out.write(reinterpret_cast<char*>(&v), 4); };
  const auto u16 = [&](uint16_t v)
  { out.write(reinterpret_cast<char*>(&v), 2); };
  out.write("RIFF", 4);
  u32(36 + bytes);
  out.write("WAVEfmt ", 8);
  u32(16);
  u16(1); // PCM
  u16(1); // mono
  u32(RATE);
  u32(RATE * 2);
  u16(2);
  u16(16);
  out.write("data", 4);
  u32(bytes);

  for (uint32_t i = 0; i < samples; ++i)
    u16(static_cast<uint16_t>(static_cast<int16_t>(
        8000.0 * std::sin(i * 2.0 * 3.14159265 * 440.0 / RATE))));
}

/** Waits up to two seconds for a sound to end. */
bool endsSoon(const AudioDevice& device, const AudioVoice& voice)
{
  for (int i = 0; i < 200 && device.playing(voice); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

  return !device.playing(voice);
}

/** A listener at the origin facing `ahead`, +Z up. */
glm::mat4 facing(const glm::vec3& ahead)
{
  const glm::vec3 up(0.0f, 0.0f, 1.0f);
  glm::mat4 m(1.0f);
  m[0] = glm::vec4(ahead, 0.0f);
  m[1] = glm::vec4(glm::cross(up, ahead), 0.0f);
  m[2] = glm::vec4(up, 0.0f);
  return m;
}

} // namespace

int main()
{
  TEST("a sound should come from where it is, around the listener")
  {
    const glm::mat4 listener = facing({1.0f, 0.0f, 0.0f});
    CHECK(spatialMix(listener, {5.0f, 0.0f, 0.0f}, 2.0f, 40.0f).angle == 0);
    CHECK(spatialMix(listener, {0.0f, -5.0f, 0.0f}, 2.0f, 40.0f).angle == 90);
    CHECK(spatialMix(listener, {-5.0f, 0.0f, 0.0f}, 2.0f, 40.0f).angle == 180);
    CHECK(spatialMix(listener, {0.0f, 5.0f, 0.0f}, 2.0f, 40.0f).angle == 270);

    const glm::mat4 turned = facing({0.0f, 1.0f, 0.0f});
    CHECK(spatialMix(turned, {0.0f, 5.0f, 0.0f}, 2.0f, 40.0f).angle == 0);
    CHECK(spatialMix(turned, {5.0f, 0.0f, 0.0f}, 2.0f, 40.0f).angle == 90);
  }

  TEST("a sound should be full near, fade linearly, and be gone beyond reach")
  {
    const glm::mat4 listener = facing({1.0f, 0.0f, 0.0f});
    const SpatialMix near =
        spatialMix(listener, {1.0f, 0.0f, 0.0f}, 2.0f, 12.0f);
    const SpatialMix half =
        spatialMix(listener, {7.0f, 0.0f, 0.0f}, 2.0f, 12.0f);
    const SpatialMix edge =
        spatialMix(listener, {12.0f, 0.0f, 0.0f}, 2.0f, 12.0f);
    const SpatialMix far =
        spatialMix(listener, {13.0f, 0.0f, 0.0f}, 2.0f, 12.0f);
    CHECK(near.distance == 0);
    CHECK(near.audible);
    CHECK(half.distance == 128);
    CHECK(edge.distance == 255);
    CHECK(edge.audible);
    CHECK(!far.audible);

    const SpatialMix here =
        spatialMix(listener, {0.0f, 0.0f, 0.0f}, 2.0f, 12.0f);
    CHECK(here.angle == 0);
    CHECK(here.distance == 0);
    // A reach shorter than the full-volume distance is read as that distance.
    CHECK(!spatialMix(listener, {3.0f, 0.0f, 0.0f}, 2.0f, 1.0f).audible);
  }

  AudioDevice& device = detail::audioDevice();

  TEST("closed, the device should play nothing")
  {
    CHECK(!device.isOpen());
    CHECK(device.clip("missing.wav") == -1);
    CHECK(device.play(0, 1.0f, false).channel == -1);
    CHECK(!device.playing({0, 1}));
  }

  SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);

  if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0 || !device.open())
  {
    LOG_ERROR(std::string("No dummy audio: ") + SDL_GetError());
    return 1;
  }

  std::error_code error;
  const std::filesystem::path folder =
      std::filesystem::temp_directory_path(error) / "sfsAudioTests";
  std::filesystem::create_directories(folder, error);
  const std::filesystem::path blip = folder / "blip.wav";
  const std::filesystem::path hum = folder / "hum.wav";
  writeTone(blip, 0.05f);
  writeTone(hum, 1.0f);

  TEST("a clip should load once, and a missing one fail once, logged")
  {
    LogLines log;
    const int32_t first = device.clip(blip);
    CHECK(first >= 0);
    CHECK(device.clip(blip) == first);
    CHECK(device.clip(folder / "none.wav") == -1);
    CHECK(device.clip(folder / "none.wav") == -1);
    CHECK(log.count("Can't load the sound") == 1u);
  }

  TEST("a sound should play until it ends, or is stopped")
  {
    const AudioVoice once = device.play(device.clip(blip), 1.0f, false);
    CHECK(once.channel >= 0);
    CHECK(device.playing(once));
    CHECK(endsSoon(device, once));

    const AudioVoice looped = device.play(device.clip(hum), 1.0f, true);
    CHECK(device.playing(looped));
    device.stop(looped);
    CHECK(!device.playing(looped));
  }

  TEST("with every voice taken, a new sound should take the oldest's")
  {
    const int32_t clip = device.clip(hum);
    std::vector<AudioVoice> voices;

    for (int i = 0; i <= AudioDevice::VOICES; ++i)
      voices.push_back(device.play(clip, 0.1f, true));

    CHECK(!device.playing(voices.front()));
    CHECK(device.playing(voices.back()));
    CHECK(voices.back().channel == voices.front().channel);

    for (const AudioVoice& voice : voices)
      device.stop(voice);

    CHECK(!device.playing(voices.back()));
  }

  TEST("a bus's volume should be kept from 0 to 1")
  {
    device.setVolume(AudioBus::Music, 2.0f);
    CHECK(device.volume(AudioBus::Music) == 1.0f);
    device.setVolume(AudioBus::Effects, -1.0f);
    CHECK(device.volume(AudioBus::Effects) == 0.0f);
    device.setVolume(AudioBus::Effects, 1.0f);
  }

  Registry registry;
  AudioSystem& system = registry.addSystem<AudioSystem>(nullptr);

  const auto source = [&](const std::filesystem::path& clip, bool loop)
  {
    Entity entity = registry.createEntity();
    entity.addComponent<TransformComponent>();
    AudioSourceComponent sound;
    sound.clip = clip.string();
    sound.loop = loop;
    sound.playing = true;
    entity.addComponent<AudioSourceComponent>(sound);
    registry.flushEntities();
    return entity;
  };

  TEST("a source should play while `playing` is set, and stop when cleared")
  {
    const Entity entity = source(hum, true);
    registry.lateUpdateSystem(system, 0.016);
    auto* sound = entity.getComponent<AudioSourceComponent>();
    const AudioVoice voice = sound->voice;
    CHECK(device.playing(voice));

    sound->playing = false;
    registry.lateUpdateSystem(system, 0.016);
    CHECK(!device.playing(voice));
    CHECK(sound->voice.channel == -1);
    registry.destroyEntity(entity);
    registry.flushEntities();
  }

  TEST("a source whose clip ends should clear `playing`, to play again")
  {
    const Entity entity = source(blip, false);
    registry.lateUpdateSystem(system, 0.016);
    auto* sound = entity.getComponent<AudioSourceComponent>();
    CHECK(endsSoon(device, sound->voice));
    registry.lateUpdateSystem(system, 0.016);
    CHECK(!sound->playing);

    sound->playing = true;
    registry.lateUpdateSystem(system, 0.016);
    CHECK(device.playing(sound->voice));
    registry.destroyEntity(entity);
    registry.flushEntities();
  }

  TEST("a destroyed source should take its sound with it")
  {
    const Entity entity = source(hum, true);
    registry.lateUpdateSystem(system, 0.016);
    const AudioVoice voice = entity.getComponent<AudioSourceComponent>()->voice;
    CHECK(device.playing(voice));
    registry.destroyEntity(entity);
    registry.flushEntities();
    CHECK(!device.playing(voice));
  }

  TEST("a source that loses its component should stop its sound")
  {
    const Entity entity = source(hum, true);
    registry.lateUpdateSystem(system, 0.016);
    const AudioVoice voice = entity.getComponent<AudioSourceComponent>()->voice;
    entity.removeComponent<AudioSourceComponent>();
    registry.flushEntities();
    CHECK(!device.playing(voice));
    registry.destroyEntity(entity);
    registry.flushEntities();
  }

  TEST("a source whose clip changes should play the new one")
  {
    const Entity entity = source(hum, true);
    registry.lateUpdateSystem(system, 0.016);
    auto* sound = entity.getComponent<AudioSourceComponent>();
    const AudioVoice first = sound->voice;
    sound->clip = blip.string();
    registry.lateUpdateSystem(system, 0.016);
    CHECK(!device.playing(first));
    CHECK(sound->clipPlayed == blip.string());
    CHECK(sound->playing);
    registry.destroyEntity(entity);
    registry.flushEntities();
  }

  TEST("a source with a clip that's no sound should stop, logged once")
  {
    LogLines log;
    const Entity entity = source(folder / "none.ogg", false);
    registry.lateUpdateSystem(system, 0.016);
    auto* sound = entity.getComponent<AudioSourceComponent>();
    CHECK(!sound->playing);
    sound->playing = true;
    registry.lateUpdateSystem(system, 0.016);
    CHECK(log.count("No sound") == 1u);
    registry.destroyEntity(entity);
    registry.flushEntities();
  }

  TEST("the listener should be the entity marked as one")
  {
    Entity ear = registry.createEntity();
    TransformComponent placed;
    placed.position = glm::vec3(3.0f, 4.0f, 0.0f);
    ear.addComponent<TransformComponent>(placed);
    ear.addComponent<AudioListenerComponent>();
    registry.flushEntities();
    registry.lateUpdateSystem(system, 0.016);
    CHECK(glm::vec3(system.listener()[3]) == glm::vec3(3.0f, 4.0f, 0.0f));
    registry.destroyEntity(ear);
    registry.flushEntities();
  }

  TEST("audio() should play one-off sounds, none out of earshot")
  {
    const facility::Audio audio = facility::Audio::in(&registry);
    CHECK(audio.available());
    const AudioVoice voice = audio.play(hum.string(), 0.5f);
    CHECK(audio.playing(voice));
    audio.stop(voice);
    CHECK(!audio.playing(voice));

    const AudioVoice near =
        audio.playAt(blip.string(), glm::vec3(1.0f, 0.0f, 0.0f));
    CHECK(near.channel >= 0);
    const AudioVoice far =
        audio.playAt(blip.string(), glm::vec3(500.0f, 0.0f, 0.0f));
    CHECK(far.channel == -1);
    CHECK(audio.preload(blip.string()));
    CHECK(!audio.preload((folder / "none.flac").string()));
  }

  TEST("with no audio system, audio() should only set volumes")
  {
    Registry bare;
    const facility::Audio audio = facility::Audio::in(&bare);
    CHECK(!audio.available());
    CHECK(audio.play(hum.string()).channel == -1);
    audio.setVolume(AudioBus::Master, 0.5f);
    CHECK(audio.volume(AudioBus::Master) == 0.5f);
    audio.setVolume(AudioBus::Master, 1.0f);
  }

  device.close();
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
  std::filesystem::remove_all(folder, error);
  return testing::report("audioTests");
}
