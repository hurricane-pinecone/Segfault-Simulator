#pragma once

#include <engine/runtime/game/gameObject.h>
#include "data/Upgrades.h"

#include <vector>

namespace rotgut
{

/**
 * Takes each level up's pick by itself, for test runs no one plays: after
 * `delay` seconds it takes the first offer (or a survivor to join, with
 * `recruit`, or the first offer of an upgrade in `prefer`), as the HUD's
 * buttons would. Set on the command line, e.g.
 * `--set 'AutoPick:AutoPick.delay=0.3'`; with the default delay of 0 it does
 * nothing.
 */
class AutoPick : public sfs::GameObject
{
public:
  /** Seconds a pick waits before it's taken (0: never). */
  float delay = 0.0f;
  /** Upgrades taken before the first offer when offered, after a recruit. */
  std::vector<Upgrade> prefer;
  /** Whether a survivor offered to join is taken before the first offer. */
  bool recruit = false;

protected:
  void onUpdate(double deltaTime) override;

private:
  // Real seconds the pick showing has waited.
  float m_waited = 0.0f;
};

} // namespace rotgut
