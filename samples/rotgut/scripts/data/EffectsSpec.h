#pragma once

#include <engine/core/assets/scriptableObject.h>

#include <string>

namespace rotgut
{

/** The pictures the game's particles are drawn with ("effects"), each white
 *  and tinted by its effect ("asset:<id>" of an image). */
struct EffectsSpec : sfs::ScriptableObject
{
  /** A drop of blood. */
  std::string drop;
  /** A wisp of flame. */
  std::string flame;
  /** A puff of smoke, or of mist. */
  std::string smoke;
};

} // namespace rotgut
