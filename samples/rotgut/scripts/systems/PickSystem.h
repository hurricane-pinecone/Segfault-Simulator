#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include <engine/core/util/random.h>
#include "data/Events.h"
#include "data/Picks.h"
#include "data/Upgrades.h"

#include <vector>

namespace rotgut
{

/**
 * The picks level ups earn (Picks): for each level up (LevelUpEvent), three
 * different offers drawn from what fits the party now: gun upgrades that fit
 * someone's gun (its kind, what's on it), body upgrades, now and then a rare
 * one for the whole party, a different gun for someone, or a survivor to
 * join (the scene's RosterSpec, "roster", while there's room). Each pick
 * made (UpgradeChosenEvent) brings the next one due, or, the last made,
 * PicksDoneEvent.
 *
 * Its own data: the draw's candidates and the party's gunners, buffers
 * reused, and its random draws. Per pick: a pass over the gunners and the
 * upgrades; nothing per step.
 */
class PickSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // An offer, and how likely it is to be drawn.
  struct Candidate
  {
    Offer offer;
    float weight = 1.0f;
  };

  // Draws the pick showing.
  void offer(Picks& picks);
  // A survivor to join, if there's room and someone left; false if not.
  bool offerRecruit(Offer& offer);
  // A different gun for someone, if there's one in the arsenal; false if not.
  bool offerWeapon(Offer& offer);
  void onLevelUp(const LevelUpEvent& levelled);
  void onUpgradeChosen(const UpgradeChosenEvent& chosen);

  std::vector<Candidate> m_candidates;
  // The party's living gunners.
  std::vector<sfs::Entity> m_gunners;
  // The pick just made: not offered again straight away.
  Offer m_last;
  sfs::random::Stream m_random;
};

} // namespace rotgut
