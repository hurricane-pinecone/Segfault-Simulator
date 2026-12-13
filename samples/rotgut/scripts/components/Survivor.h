#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/SurvivorSpec.h"

#include <string>

namespace rotgut
{

/**
 * A survivor's body: the player's or a companion's, from their SurvivorSpec,
 * the lasting upgrades and the party's (SurvivorSystem's). Their gun is their
 * Gunner. The zombies, the HUD and the party's systems read it.
 */
struct [[sfs::component]] Survivor
{
  /** What they start as. */
  sfs::AssetRef<SurvivorSpec> spec;
  /** Whether nothing hurts them (for test runs). */
  bool invulnerable = false;
  /** What they're called on the HUD and the picks. */
  [[sfs::hide]] std::string name = "You";
  /** Health left. */
  [[sfs::hide]] float health = 100.0f;
  /** Health at full. */
  [[sfs::hide]] float maxHealth = 100.0f;
  /** Running speed, m/s. */
  [[sfs::hide]] float speed = 5.5f;
  /** Whether they're alive: down is still alive. */
  [[sfs::hide]] bool alive = true;
  /** Whether their body is set up from their spec. */
  [[sfs::hide]] bool ready = false;
  /** Seconds they can't be hurt for. */
  [[sfs::hide]] float grace = 0.0f;
  /** Seconds a downed companion has left before they're gone (0: not down). */
  [[sfs::hide]] float bleeding = 0.0f;
  /** Seconds of the player's help a downed companion has had getting up. */
  [[sfs::hide]] float revive = 0.0f;
};

/** Seconds a downed companion lasts on their own. */
inline constexpr float BLEED_OUT = 12.0f;
/** Seconds the player must stand by a downed companion to get them up. */
inline constexpr float REVIVE_TIME = 2.5f;

/** A survivor on the ground, waiting for the player to get them up. */
struct [[sfs::tag]] Downed
{
};

} // namespace rotgut
