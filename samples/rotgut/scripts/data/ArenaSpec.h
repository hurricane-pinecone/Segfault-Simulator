#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/assets/scriptableObject.h>

#include <string>
#include <vector>

namespace rotgut
{

/** The arena's run: who comes, how many and how fast, and how the party
 *  grows. */
struct ArenaSpec : sfs::ScriptableObject
{
  /** The common zombie prefabs, there from the start. */
  std::vector<sfs::PrefabRef> zombies;
  /** Runners: fast, there from `runnersFrom`. */
  std::vector<sfs::PrefabRef> runners;
  /** Bloaters: they burst, there from `bloatersFrom`. */
  std::vector<sfs::PrefabRef> bloaters;
  /** Brutes: huge, there from `brutesFrom`. */
  std::vector<sfs::PrefabRef> brutes;
  /** Minutes into a run runners start to come. */
  [[sfs::range(0, 30)]] float runnersFrom = 1.0f;
  /** Minutes into a run bloaters start to come. */
  [[sfs::range(0, 30)]] float bloatersFrom = 2.0f;
  /** Minutes into a run brutes start to come. */
  [[sfs::range(0, 30)]] float brutesFrom = 3.0f;
  /** Of every zombie once their kind has come, how many are runners,
   *  bloaters and brutes (each a share, 0 to 1). */
  [[sfs::range(0, 1)]] float runnerShare = 0.2f;
  [[sfs::range(0, 1)]] float bloaterShare = 0.08f;
  [[sfs::range(0, 1)]] float bruteShare = 0.04f;
  /** Zombies a second, as a run starts. */
  [[sfs::range(0.1, 20)]] float spawnRate = 1.2f;
  /** Zombies a second added each minute. */
  [[sfs::range(0, 20)]] float spawnRateGrowth = 0.9f;
  /** Zombies alive at once at most, as a run starts. */
  [[sfs::range(1, 500)]] int maxAlive = 40;
  /** Zombies alive at once added each minute. */
  [[sfs::range(0, 200)]] int maxAliveGrowth = 25;
  /** The most alive at once, however long the run. */
  [[sfs::range(1, 1000)]] int maxAliveCap = 220;
  /** How much faster zombies get each minute (0.05: 5%). */
  [[sfs::range(0, 1)]] float speedGrowth = 0.04f;
  /** Seconds between surges, and the warning before one. */
  [[sfs::range(10, 600)]] float surgeEvery = 65.0f;
  [[sfs::range(0, 10)]] float surgeWarning = 3.0f;
  /** Zombies in the first surge, and how many each surge adds. */
  [[sfs::range(1, 500)]] int surgeSize = 25;
  [[sfs::range(0, 200)]] int surgeGrowth = 15;
  /** Zombies a second while a surge pours in. */
  [[sfs::range(1, 100)]] float surgeRate = 14.0f;
  /** How far from the player zombies come in, metres (off screen). */
  [[sfs::range(5, 60)]] float spawnNear = 17.0f;
  [[sfs::range(5, 60)]] float spawnFar = 21.0f;
  /** Props that blow up, scattered about and kept topped up (gas cans,
   *  propane tanks). */
  std::vector<sfs::PrefabRef> props;
  /** How many of them lie about at most. */
  [[sfs::range(0, 100)]] int mostProps = 10;
  /** Seconds between one being put down, while there are fewer. */
  [[sfs::range(0.5, 120)]] float propEvery = 6.0f;
  /** How far from the player one is put down at least, metres. */
  [[sfs::range(0, 50)]] float propClearance = 7.0f;
  /** How far from the player one is put down at most, metres. */
  [[sfs::range(0, 60)]] float propReach = 20.0f;
  /** Experience the party's second level takes. */
  [[sfs::range(1, 100)]] int firstLevelXp = 5;
  /** How much more each level after takes. */
  [[sfs::range(0, 100)]] int levelXpGrowth = 4;
  /** Companions at most, besides the player. */
  [[sfs::range(0, 8)]] int maxCompanions = 3;
  /** The music ("asset:<id>" or its path). */
  std::string music;
  /** A surge's warning ("asset:<id>" or its path). */
  std::string surgeSound;
};

} // namespace rotgut
