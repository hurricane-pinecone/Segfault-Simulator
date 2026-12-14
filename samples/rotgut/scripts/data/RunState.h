#pragma once

#include <cstdint>

namespace rotgut
{

/** Where a run is. */
enum class [[sfs::reflect]] RunPhase : uint8_t
{
  /** The horde coming. */
  Playing,
  /** A level up: the game stands still while the player picks an upgrade. */
  Choosing,
  /** The player died. */
  Over,
};

/**
 * The run under way: how long it's lasted and its tally.
 * RunSystem's; everything else reads it.
 */
struct [[sfs::scene_data]] RunState
{
  /** Where the run is. */
  RunPhase phase = RunPhase::Playing;
  /** Seconds the run has lasted (game time: not while a pick's up). */
  float time = 0.0f;
  /** Zombies killed this run. */
  int kills = 0;
  /** Coins earned this run. */
  int coins = 0;
  /** Where the run goes back to once the picks are made. */
  RunPhase resume = RunPhase::Playing;
  /** When a heavy hit's catch ends, in real seconds since play began (the
   *  game stands still until then). */
  [[sfs::hide]] double caughtUntil = 0.0;
};

/**
 * The horde as it comes: when the next zombie and the next surge are due.
 * HordeSystem's; the HUD reads it to warn of a surge.
 */
struct [[sfs::scene_data]] Horde
{
  /** Zombies alive. */
  int alive = 0;
  /** Seconds until the next zombie comes. */
  float nextIn = 1.0f;
  /** Seconds until the next surge comes. */
  float surgeIn = 60.0f;
  /** Surges so far this run. */
  int surges = 0;
  /** Whether the run's start has been told (RunStartedEvent). */
  bool started = false;
  /** Zombies still to come in the surge under way (0: none). */
  int surging = 0;
  /** Which way the surge under way comes from, radians. */
  float surgeFrom = 0.0f;
};

/**
 * The kill streak: kills in quick succession, and what they're worth.
 * ComboSystem's; coins and experience are multiplied by `multiplier`.
 */
/** Seconds a kill streak waits for the next kill. */
inline constexpr float COMBO_WINDOW = 2.5f;
/** Kills in a streak before the HUD shows it. */
inline constexpr int COMBO_SHOWN_FROM = 3;

struct [[sfs::scene_data]] Combo
{
  /** Kills in the streak. */
  int count = 0;
  /** Seconds before the streak ends without another kill. */
  float left = 0.0f;
  /** What a kill's coins and experience are multiplied by. */
  float multiplier = 1.0f;
  /** The longest streak this run. */
  int best = 0;
};

} // namespace rotgut
