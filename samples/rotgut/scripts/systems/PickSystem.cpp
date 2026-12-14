#include "systems/PickSystem.h"

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/logger/logger.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include "components/Companion.h"
#include "components/Gunner.h"
#include "components/Survivor.h"
#include "data/ArenaSpec.h"
#include "data/ArsenalSpec.h"
#include "data/Events.h"
#include "data/Picks.h"
#include "data/RecruitSpec.h"
#include "data/RosterSpec.h"
#include "data/Settings.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>

namespace rotgut
{

namespace
{
// How likely each kind of offer is to be drawn, against the others: a gun
// upgrade's weight is shared between the gunners, so a bigger party doesn't
// crowd out the rest.
constexpr float GUN_WEIGHT = 1.6f;
constexpr float BODY_WEIGHT = 0.8f;
constexpr float RARE_WEIGHT = 0.12f;
// How often a pick offers a different gun, and a survivor to join, after the
// first pick (which always offers someone to join, if there's anyone).
constexpr float WEAPON_CHANCE = 0.3f;
constexpr float RECRUIT_CHANCE = 0.3f;

// What an offer is, for the log.
std::string describe(const Offer& offer)
{
  const Survivor* survivor =
      offer.who.isValid() ? offer.who.getComponent<const Survivor>() : nullptr;
  const std::string who = survivor ? " for " + survivor->name : std::string();

  switch (offer.upgrade)
  {
  case Upgrade::Weapon:
    return offer.weapon.getOrDefault().title + who;
  case Upgrade::Recruit:
    return offer.recruit.getOrDefault().title + " joining";
  default:
    return std::string(upgradeInfo(offer.upgrade).name) + who;
  }
}

bool sameOffer(const Offer& a, const Offer& b)
{
  return a.upgrade == b.upgrade && a.who == b.who &&
         a.weapon.get() == b.weapon.get() && a.recruit.get() == b.recruit.get();
}
} // namespace

void PickSystem::create()
{
  m_random = sfs::random::Stream::named("picks");
  registry->addSceneData<Picks>();
  events().on<LevelUpEvent>(this, &PickSystem::onLevelUp);
  events().on<UpgradeChosenEvent>(this, &PickSystem::onUpgradeChosen);
}

void PickSystem::update(double) {}

void PickSystem::offer(Picks& picks)
{
  m_gunners.clear();

  for (auto [entity, gunner, survivor] :
       registry->query<const Gunner, const Survivor>())
    if (survivor.alive && gunner.armed)
      m_gunners.push_back(entity);

  // Everything that fits the party now.
  m_candidates.clear();
  const float share = GUN_WEIGHT / static_cast<float>(std::max<std::size_t>(
                                       m_gunners.size(), 1));

  for (const sfs::Entity& who : m_gunners)
  {
    const Gunner& gunner = *who.getComponent<const Gunner>();
    const GunKind kind = gunner.weapon.getOrDefault().kind;

    for (int i = 0; i < GUN_UPGRADE_COUNT; ++i)
    {
      const Upgrade upgrade = static_cast<Upgrade>(i);

      if (fitsGun(upgrade, kind, gunner.upgrades))
        m_candidates.push_back(
            {Offer{upgrade, who, {}, {}},
             share * (upgradeInfo(upgrade).rare ? RARE_WEIGHT : 1.0f)});
    }
  }

  for (int i = GUN_UPGRADE_COUNT; i < UPGRADE_COUNT; ++i)
  {
    const Upgrade upgrade = static_cast<Upgrade>(i);
    m_candidates.push_back(
        {Offer{upgrade, {}, {}, {}},
         upgradeInfo(upgrade).rare ? RARE_WEIGHT : BODY_WEIGHT});
  }

  m_candidates.erase(std::remove_if(m_candidates.begin(),
                                    m_candidates.end(),
                                    [this](const Candidate& candidate) {
                                      return sameOffer(candidate.offer, m_last);
                                    }),
                     m_candidates.end());

  // Three different ones, each as likely as its weight.
  for (Offer& choice : picks.choices)
  {
    float total = 0.0f;

    for (const Candidate& candidate : m_candidates)
      total += candidate.weight;

    if (total <= 0.0f)
    {
      choice = Offer{Upgrade::Bandages, {}, {}, {}};
      continue;
    }

    float roll = sfs::math::randomRange(m_random, 0.0f, total);
    std::size_t drawn = 0;

    while (drawn + 1 < m_candidates.size() && roll > m_candidates[drawn].weight)
      roll -= m_candidates[drawn++].weight;

    choice = m_candidates[drawn].offer;
    m_candidates.erase(m_candidates.begin() +
                       static_cast<std::ptrdiff_t>(drawn));
  }

  // Now and then, in places of their own, someone to join and a new gun.
  std::array<std::size_t, 3> slots{0, 1, 2};
  std::shuffle(slots.begin(), slots.end(), m_random);
  std::size_t used = 0;
  Offer special;

  if ((picks.made == 0 || sfs::math::random01(m_random) < RECRUIT_CHANCE) &&
      offerRecruit(special))
    picks.choices[slots[used++]] = special;

  if (sfs::math::random01(m_random) < WEAPON_CHANCE && offerWeapon(special))
    picks.choices[slots[used++]] = special;
}

bool PickSystem::offerRecruit(Offer& offer)
{
  const Settings* settings = registry->sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;
  const RosterSpec* roster = settings ? settings->roster.get() : nullptr;

  if (!arena || !roster || roster->recruits.empty())
    return false;

  // Room for one more, and someone who hasn't joined this run.
  int living = 0;
  std::array<std::size_t, 16> left{};
  std::size_t count = 0;

  for (const Survivor& survivor :
       registry->query<sfs::With<Companion>, const Survivor>())
    living += survivor.alive ? 1 : 0;

  if (living >= arena->maxCompanions)
    return false;

  for (std::size_t i = 0; i < roster->recruits.size() && count < left.size();
       ++i)
  {
    const RecruitSpec* recruit = roster->recruits.get(i);
    bool joined = false;

    for (const Companion& companion : registry->query<const Companion>())
      joined = joined || companion.recruit.get() == recruit;

    if (recruit && !joined)
      left[count++] = i;
  }

  if (count == 0)
    return false;

  offer = Offer{
      Upgrade::Recruit,
      {},
      {},
      sfs::AssetRef<RecruitSpec>(
          roster->recruits.assets[left[sfs::math::randomIndex(m_random, count)]]
              .asset())};
  return true;
}

bool PickSystem::offerWeapon(Offer& offer)
{
  const Settings* settings = registry->sceneData<const Settings>();
  const ArsenalSpec* arsenal = settings ? settings->arsenal.get() : nullptr;

  if (!arsenal || arsenal->weapons.empty() || m_gunners.empty())
    return false;

  // Someone, and a gun they haven't got.
  const sfs::Entity who =
      m_gunners[sfs::math::randomIndex(m_random, m_gunners.size())];
  const WeaponSpec* held = who.getComponent<const Gunner>()->weapon.get();
  std::array<std::size_t, 16> others{};
  std::size_t count = 0;

  for (std::size_t i = 0; i < arsenal->weapons.size() && count < others.size();
       ++i)
    if (arsenal->weapons.get(i) && arsenal->weapons.get(i) != held)
      others[count++] = i;

  if (count == 0)
    return false;

  offer = Offer{Upgrade::Weapon,
                who,
                sfs::AssetRef<WeaponSpec>(
                    arsenal->weapons
                        .assets[others[sfs::math::randomIndex(m_random, count)]]
                        .asset()),
                {}};
  return true;
}

void PickSystem::onLevelUp(const LevelUpEvent&)
{
  Picks* picks = registry->sceneData<Picks>();

  if (picks && ++picks->due == 1)
    offer(*picks);
}

void PickSystem::onUpgradeChosen(const UpgradeChosenEvent& chosen)
{
  Picks* picks = registry->sceneData<Picks>();

  if (!picks || picks->due <= 0)
    return;

  m_last = chosen.offer;
  ++picks->made;
  LOG_INFO("Rotgut: picked " + describe(chosen.offer));

  if (--picks->due > 0)
  {
    offer(*picks);
    return;
  }

  send(PicksDoneEvent{picks->made});
}

} // namespace rotgut
