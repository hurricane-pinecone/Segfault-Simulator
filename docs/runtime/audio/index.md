# Audio

Sounds come from two places, as in Unity and Godot:

- **One-off sounds** (a shot, a hit, a click) are played through the `audio()`
  facility, on every `sfs::System`, `sfs::Service`, `sfs::GameObject` and
  `sfs::Scene`. It plays the music too, and sets the volumes.
- **A sound an entity keeps making** (an engine's hum, a fire's crackle, a
  radio) is its `AudioSourceComponent`, which `AudioSystem` plays from where
  the entity is as it moves.

```cpp
#include <sfs/sfs.h>

void WeaponSystem::fire(const glm::vec3& muzzle)
{
  audio().playAt("sounds/shot.wav", muzzle, 0.8f);
}

void ArenaService::onWaveStarted(const WaveStartedEvent&)
{
  audio().playMusic("music/wave.ogg", 2.0f); // fades in over 2 s
}
```

A clip is an audio asset (`.wav`, `.ogg`, `.mp3`, `.flac`; a web build plays
all but `.flac`), named by its
reference (`"asset:<id>"`) or its path in the project (`"sounds/shot.wav"`).
It's decoded the first time it plays and kept: `audio().preload(clip)` loads
it before (as a level starts), so its first play doesn't wait for the file.
Music is streamed from its file instead, and plays on across scenes.

Sounds are presentation. A headless run, or a machine with no sound device,
plays none: `audio().available()` is false, the calls do nothing and a sound
source never starts, so gameplay must never wait on a sound.

## The facility

| Call | What it does |
| --- | --- |
| `play(clip, volume)` | Plays a clip once, the same everywhere (a UI's click). |
| `playAt(clip, position, volume, minDistance, maxDistance)` | Plays a clip once from a point in the world, heard from the listener as it was when the clip began: panned, full within `minDistance` (2 m), fading linearly to nothing at `maxDistance` (40 m). Out of earshot, it doesn't play. |
| `playing(voice)`, `stop(voice)` | Whether the sound `play()` or `playAt()` gave still plays; stop it. |
| `playMusic(clip, fadeSeconds, loop)` | Plays a clip as the music, in place of the music playing. |
| `stopMusic(fadeSeconds)` | Fades the music out. |
| `preload(clip)` | Loads a clip now. |
| `setVolume(bus, volume)`, `volume(bus)` | A bus's volume, 0 to 1, for every scene: `sfs::AudioBus::Master` (everything), `Effects` (every sound but the music), `Music`. A settings menu's sliders; keep the player's choices with [saves](../saves/index.md). |

## Sound sources

`AudioSourceComponent` plays its `clip` while `playing` is set: set it to play,
clear it to stop. A clip that doesn't `loop` clears `playing` as it ends, so
setting it again plays it again. Changing `clip` while it plays starts the new
one. With `spatial` (the default), it's heard from the entity's position,
panned and fading with distance between `minDistance` and `maxDistance`; off,
it's the same everywhere. While the game is paused (`time().paused()`), its
sound pauses with it; one-off sounds play on (a pause menu's clicks).

| Field | Meaning |
| --- | --- |
| `clip` | The sound: `"asset:<id>"` or its path in the project. |
| `volume` | How loud, 0 to 1. |
| `loop` | Whether it starts over when it ends. |
| `playing` | Whether it plays: set to play, cleared to stop. |
| `spatial` | Whether it's heard from where the entity is. |
| `minDistance`, `maxDistance` | Full volume within the first, nothing beyond the second, in metres. |

A source that's destroyed, or loses its component, stops its sound.

## The listener

Sounds are heard from the first entity with an `AudioListenerComponent`, facing
its +X with +Z up; with none, from the active camera. Put the listener on the
player in a game whose camera looks on from afar (a top-down shooter), so
sounds pan and fade around the player rather than around the camera.

## How it works

- `AudioDevice` (`engine/runtime/audio/audioDevice.h`, engine-internal) is the
  process's mixer, on SDL_mixer: 44.1 kHz stereo, in 1024-sample chunks
  (about 23 ms). It has 48 voices; a sound beyond them takes the oldest
  sound's voice. Game opens it once SDL's audio starts, and closes it as it
  ends.
- `AudioSystem` (`engine/runtime/systems/audioSystem.h`) runs late each frame,
  after the game's systems and objects, so a sound started this frame is heard
  this frame. It finds the listener, then goes once over the sources: it
  starts, stops and pauses their sounds, and places each spatial one around
  the listener (`spatialMix()`, `engine/runtime/audio/spatialMix.h`).
- Memory: a voice's state is a few fixed fields (about 1 KB for all 48), and
  the system's own an array of which source each voice plays for, so a source
  that goes stops its sound. A sound in play is `AudioVoice` (the voice, and
  which use of it this is), kept on its source. A clip is decoded to PCM once
  and kept until the game ends. Nothing is allocated per frame or per play
  once a clip is loaded.
- Per frame: one pass over the sources; the mixer is only told what changed (a
  sound's volume, its angle and distance).

Pitch, effects (reverb, filters), mixer groups beyond the three buses, and
sounds blocked by walls aren't there yet.
