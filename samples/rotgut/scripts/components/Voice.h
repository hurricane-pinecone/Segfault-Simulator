#pragma once

#include <sfs/sfs.h>

#include <string>
#include <vector>

namespace rotgut
{

/**
 * Something that makes noises now and then where it stands (a zombie's
 * groans): VoiceSystem plays one of its sounds every so often.
 */
struct [[sfs::component]] Voice
{
  /** The sounds it picks from ("asset:<id>" or their paths). */
  std::vector<std::string> sounds;
  /** How loud, 0 to 1. */
  [[sfs::range(0, 1)]] float volume = 0.55f;
  /** Within this, in metres, it's heard at full volume. */
  [[sfs::range(0, 100)]] float nearDistance = 3.0f;
  /** Beyond this, in metres, it isn't heard. */
  [[sfs::range(0, 500)]] float farDistance = 26.0f;
  /** The shortest wait between its noises, in seconds. */
  [[sfs::range(0, 60)]] float minGap = 4.0f;
  /** The longest wait between its noises, in seconds. */
  [[sfs::range(0, 60)]] float maxGap = 11.0f;

  /** Seconds until it next makes a noise. */
  [[sfs::hide]] float nextIn = 2.0f;
};

} // namespace rotgut
