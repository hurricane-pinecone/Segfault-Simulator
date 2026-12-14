#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/runtime/input/input.h>
#include <engine/runtime/ui/layer.h>
#include <engine/runtime/ui/ui.h>
#include "components/Gunner.h"
#include "components/Survivor.h"
#include "data/Firing.h"
#include "data/Picks.h"
#include "data/Progress.h"
#include "data/RunState.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <string>
#include <vector>

namespace rotgut
{

/**
 * The HUD: the run's time, health, the party's level, kills, coins and the
 * kill streak while fighting, a surge's warning, the gun in hand top right
 * and the companions bottom left (health and rounds, or how long a downed
 * one has); the pick of three at each level up
 * (Picks); and once the player dies, what the run earned, the shop of
 * lasting upgrades and a way back in. Buttons send what they ask for as
 * events (UpgradeChosenEvent, MetaUpgradeBoughtEvent).
 */
class Hud : public sfs::ui::Layer
{
public:
  sfs::ui::View body() override;

  /** The scene to start again with. */
  std::string sceneFile = "scenes/arena.scene";

protected:
  void onProcessInput(const sfs::Input& input) override;

private:
  sfs::ui::View choosing(const Picks& picks);
  // The companions, bottom left.
  sfs::ui::View companions();
  sfs::ui::View fighting(const RunState& run);
  // A gun offered to someone: whose, and what sets it apart.
  std::vector<sfs::ui::View> gunLines(const Offer& offer);
  // A pick's card, numbered for its key, and taken when pressed.
  sfs::ui::View offerCard(const Offer& offer, int number);
  sfs::ui::View over(const RunState& run, const Progress& progress);
  // Takes an upgrade from the pick showing.
  void pick(const Offer& offer);
  // Someone offered to join, and the gun they bring.
  std::vector<sfs::ui::View> recruitLines(const Offer& offer);
  // Plays the arena again from the start.
  void restart();
  // A gun's rounds left, or its reload as a bar `width` wide.
  sfs::ui::View rounds(const Gunner& gunner,
                       const WeaponSpec& held,
                       const Boosts& boosts,
                       float width);
  // The run's time, the player's health, the party's level, kills and coins,
  // top left.
  sfs::ui::View status(const RunState& run, const Survivor& player);
  // The kill streak, top right, while there's one going.
  sfs::ui::View streak();
  // A surge's warning, and its coming, across the top.
  sfs::ui::View surge();
  // An upgrade offered: who it helps, whether it's rare, and what it does.
  std::vector<sfs::ui::View> upgradeLines(const Offer& offer);
  // The player's gun, top right, with its magazine or reload (none when
  // empty-handed).
  sfs::ui::View weapon(const Gunner& gunner);
  // "Your", or a companion's name and "'s".
  std::string whose(const sfs::Entity& who);
};

} // namespace rotgut
