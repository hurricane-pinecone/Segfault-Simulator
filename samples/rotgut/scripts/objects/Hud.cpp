#include "objects/Hud.h"

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/audio.h>
#include <engine/runtime/game/game.h>
#include <engine/runtime/input/gamepadInput.h>
#include <engine/runtime/input/input.h>
#include <engine/runtime/input/keyboardInput.h>
#include <engine/runtime/ui/ui.h>
#include "components/Companion.h"
#include "components/Gunner.h"
#include "components/Leader.h"
#include "components/Survivor.h"
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Firing.h"
#include "data/Party.h"
#include "data/Picks.h"
#include "data/Progress.h"
#include "data/RecruitSpec.h"
#include "data/RunState.h"
#include "data/Settings.h"
#include "data/Upgrades.h"
#include "data/WeaponSpec.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace rotgut
{

namespace
{
using namespace sfs::ui;

constexpr Color BLOOD = Color::rgb(170, 18, 14);
constexpr Color BONE = Color::rgb(232, 222, 196);
constexpr Color ROT = Color::rgb(150, 190, 90);
constexpr Color GOLD = Color::rgb(236, 190, 70);
// The endless reserve beside the magazine (the font has no infinity sign).
const char* const INFINITY_ICON = "assets/textures/icons/infinity.png";

// Seconds as minutes and seconds ("4:07").
std::string clock(float seconds)
{
  const int whole = static_cast<int>(std::max(seconds, 0.0f));
  const int s = whole % 60;
  return std::to_string(whole / 60) + (s < 10 ? ":0" : ":") + std::to_string(s);
}

Fill card()
{
  return {
      Color::rgb(24, 10, 10, 0.88f), 10.0f, BLOOD.opacity(0.8f), 2.0f, 10.0f};
}

// A rare pick's card: edged in gold.
Fill rareCard()
{
  return {Color::rgb(30, 20, 6, 0.92f), 10.0f, GOLD.opacity(0.9f), 3.0f, 10.0f};
}

// A streak's multiplier, which goes up in halves: "x1", "x1.5".
std::string multiplierText(float multiplier)
{
  const int whole = static_cast<int>(multiplier);
  const bool half = multiplier - static_cast<float>(whole) > 0.25f;
  return "x" + std::to_string(whole) + (half ? ".5" : "");
}

// Whether the player pressed the key or button for the pick at `index`:
// 1, 2 and 3 on the keyboard, or a pad's left, top and right face buttons.
bool pickPressed(const sfs::Input& input, int index)
{
  constexpr sfs::GamepadButton BUTTONS[] = {sfs::GamepadButton::West,
                                            sfs::GamepadButton::North,
                                            sfs::GamepadButton::East};
  const auto key =
      static_cast<sfs::Key>(static_cast<int>(sfs::Key::Num1) + index);
  return input.keyboard().keyPressed(key) ||
         input.gamepad().buttonPressed(BUTTONS[index]);
}
} // namespace

View Hud::body()
{
  const RunState* run = scene().sceneData<const RunState>();
  const Progress* progress = scene().sceneData<const Progress>();
  const Picks* picks = scene().sceneData<const Picks>();

  if (!run || !progress)
    return Empty();

  switch (run->phase)
  {
  case RunPhase::Choosing:
    return picks && picks->due > 0 ? choosing(*picks) : fighting(*run);
  case RunPhase::Over:
    return over(*run, *progress);
  default:
    return fighting(*run);
  }
}

void Hud::onProcessInput(const sfs::Input& input)
{
  const RunState* run = scene().sceneData<const RunState>();
  const Picks* picks = scene().sceneData<const Picks>();

  if (!run)
    return;

  if (run->phase == RunPhase::Choosing && picks && picks->due > 0)
    for (int i = 0; i < static_cast<int>(picks->choices.size()); ++i)
      if (pickPressed(input, i))
      {
        pick(picks->choices[i]);
        break;
      }

  if (run->phase == RunPhase::Over &&
      (input.keyboard().keyPressed(sfs::Key::R) ||
       input.gamepad().buttonPressed(sfs::GamepadButton::Start)))
    restart();
}

View Hud::choosing(const Picks& picks)
{
  std::vector<View> cards;

  for (std::size_t i = 0; i < picks.choices.size(); ++i)
    cards.push_back(offerCard(picks.choices[i], static_cast<int>(i) + 1));

  const Party* party = scene().sceneData<const Party>();
  const int level = party ? party->level : 1;

  return VStack{
      Text("LEVEL " + std::to_string(level)).font(Font::title()).color(GOLD),
      Text("Pick one").font(Font::body()).color(BONE),
      HStack(std::move(cards)).spacing(18),
  }
      .spacing(16)
      .align(Alignment::Center);
}

View Hud::companions()
{
  const Boosts boosts = partyBoosts(
      scene().sceneData<const Party>(), scene().sceneData<const Progress>());
  std::vector<View> rows;

  for (auto [survivor, gunner] :
       scene()
           .query<sfs::With<Companion>, const Survivor, const Gunner>()
           .components())
  {
    const WeaponSpec& gun = gunner.weapon.getOrDefault();
    View state = Empty();

    // Gone, down (how long they've got, how far they're helped up), or
    // fighting.
    if (!survivor.alive)
      state = Text("GONE").font(Font::caption()).color(BONE.opacity(0.5f));
    else if (survivor.bleeding > 0.0f)
      state = VStack(Alignment::Leading,
                     {
                         Text("DOWN - get to them!")
                             .font(Font::caption())
                             .color(BLOOD),
                         ProgressBar(survivor.bleeding / BLEED_OUT)
                             .frame(150, 6)
                             .tint(BLOOD),
                         ProgressBar(survivor.revive / REVIVE_TIME)
                             .frame(150, 6)
                             .tint(ROT),
                     })
                  .spacing(3);
    else
      state = VStack(Alignment::Leading,
                     {
                         ProgressBar(survivor.health /
                                     std::max(survivor.maxHealth, 1.0f))
                             .frame(150, 8)
                             .tint(BLOOD),
                         rounds(gunner, gun, boosts, 150),
                     })
                  .spacing(3);

    rows.push_back(HStack{
        Image(gun.icon).frame(60, 24),
        VStack(Alignment::Leading,
               {Text(survivor.name).font(Font::body()).color(BONE),
                std::move(state)})
            .spacing(2),
    }
                       .spacing(10));
  }

  if (rows.empty())
    return Empty();

  return VStack(std::move(rows), Alignment::Leading)
      .spacing(8)
      .padding(12)
      .background(card())
      .padding(16)
      .align(Alignment::BottomLeading);
}

View Hud::fighting(const RunState& run)
{
  const Survivor* player = nullptr;
  const Gunner* held = nullptr;

  for (auto [survivor, gunner] :
       scene()
           .query<sfs::With<Leader>, const Survivor, const Gunner>()
           .components())
  {
    player = &survivor;
    held = &gunner;
    break;
  }

  if (!player)
    return Empty();

  return ZStack{
      status(run, *player), weapon(*held), streak(), surge(), companions()};
}

std::vector<View> Hud::gunLines(const Offer& offer)
{
  // A gun for someone, and what sets it apart.
  const WeaponSpec& gun = offer.weapon.getOrDefault();
  return {
      Text(whose(offer.who) + " new gun").font(Font::caption()).color(ROT),
      Image(gun.icon).frame(96, 40),
      Text(gun.title).font(Font::headline()).color(GOLD),
      Text(gun.trait).font(Font::caption()).color(ROT),
  };
}

View Hud::offerCard(const Offer& offer, int number)
{
  std::vector<View> lines{Text(std::to_string(number))
                              .font(Font::caption())
                              .color(BONE.opacity(0.6f))};
  std::vector<View> said;
  bool rare = false;

  if (offer.upgrade == Upgrade::Recruit)
    said = recruitLines(offer);
  else if (offer.upgrade == Upgrade::Weapon)
    said = gunLines(offer);
  else
  {
    rare = upgradeInfo(offer.upgrade).rare;
    said = upgradeLines(offer);
  }

  std::move(said.begin(), said.end(), std::back_inserter(lines));
  View face = VStack(std::move(lines))
                  .spacing(6)
                  .padding(16)
                  .frame(230, 200)
                  .background(rare ? rareCard() : card());
  return Button(std::move(face), [this, offer] { pick(offer); });
}

View Hud::over(const RunState& run, const Progress& progress)
{
  std::vector<View> shop;

  for (int i = 0; i < META_UPGRADE_COUNT; ++i)
  {
    const MetaUpgrade upgrade = static_cast<MetaUpgrade>(i);
    const int level = levelOf(progress, upgrade);
    const int cost = metaCost(level);
    shop.push_back(HStack{
        VStack(Alignment::Leading,
               {
                   Text(std::string(META_TEXT[i].name) + "  " +
                        std::to_string(level))
                       .font(Font::body())
                       .color(BONE),
                   Text(META_TEXT[i].detail).font(Font::caption()).color(ROT),
               })
            .minWidth(240),
        Button(std::to_string(cost) + " coins",
               [this, upgrade]
               { scene().events().send(MetaUpgradeBoughtEvent{upgrade}); })
            .disabled(progress.coins < cost),
    }
                       .spacing(16));
  }

  return VStack{
      Text("YOU WERE EATEN").font(Font::title().sized(48)).color(BLOOD),
      Text("Survived " + clock(run.time) + "   Kills " +
           std::to_string(run.kills) + "   Best " + clock(progress.bestTime))
          .font(Font::body())
          .color(BONE),
      Text("Coins " + std::to_string(progress.coins))
          .font(Font::headline())
          .color(GOLD),
      VStack(std::move(shop), Alignment::Leading)
          .spacing(10)
          .padding(16)
          .background(card()),
      Button("Go again  (R)", [this] { restart(); }),
  }
      .spacing(16)
      .align(Alignment::Center);
}

void Hud::pick(const Offer& offer)
{
  audio().play("assets/sounds/pick.wav", 0.6f);
  scene().events().send(UpgradeChosenEvent{offer});
}

std::vector<View> Hud::recruitLines(const Offer& offer)
{
  // Someone to join, and the gun they bring.
  const RecruitSpec& recruit = offer.recruit.getOrDefault();
  const WeaponSpec& gun = recruit.weapon.getOrDefault();
  return {
      Text("Survivor joins").font(Font::caption()).color(ROT),
      Text(recruit.title).font(Font::headline()).color(GOLD),
      Image(gun.icon).frame(80, 32),
      Text(gun.title).font(Font::caption()).color(BONE),
      Text(recruit.blurb).font(Font::caption()).color(ROT),
  };
}

void Hud::restart()
{
  if (sfs::Game* game = scene().tryGame())
    game->loadScene(sceneFile);
}

View Hud::rounds(const Gunner& gunner,
                 const WeaponSpec& held,
                 const Boosts& boosts,
                 float width)
{
  // Rounds left, or how far the reload's come.
  const int magazine = magazineSize(gunner, held, boosts);

  if (gunner.reloading > 0.0f)
    return ProgressBar(
               1.0f - gunner.reloading /
                          std::max(reloadDuration(gunner, held, boosts), 0.01f))
        .frame(width, 8)
        .tint(BLOOD);

  return HStack{
      Text(std::to_string(gunner.ammo) + " /").font(Font::body()),
      Image(INFINITY_ICON).frame(24, 12).tint(),
  }
      .spacing(6)
      .color(gunner.ammo * 4 <= magazine ? BLOOD : BONE);
}

View Hud::status(const RunState& run, const Survivor& player)
{
  const Party* party = scene().sceneData<const Party>();
  const Settings* settings = scene().sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;
  const int level = party ? party->level : 1;
  const float xp = party ? static_cast<float>(party->xp) : 0.0f;
  const float xpToNext =
      arena ? static_cast<float>(xpForLevel(*arena, level)) : 1.0f;
  const float health = player.health;
  const float maxHealth = std::max(player.maxHealth, 1.0f);

  return VStack(
             Alignment::Leading,
             {
                 Text(clock(run.time)).font(Font::headline()).color(BONE),
                 HStack{
                     Text("HP").font(Font::body()).color(BLOOD),
                     ProgressBar(health / maxHealth).frame(220, 14).tint(BLOOD),
                     Text(std::to_string(static_cast<int>(std::ceil(health))))
                         .font(Font::body())
                         .color(BONE),
                 }
                     .spacing(10),
                 HStack{
                     Text("Lv " + std::to_string(level))
                         .font(Font::body())
                         .color(GOLD),
                     ProgressBar(xp / std::max(xpToNext, 1.0f))
                         .frame(220, 10)
                         .tint(GOLD),
                 }
                     .spacing(10),
                 HStack{
                     Text("Kills " + std::to_string(run.kills))
                         .font(Font::body())
                         .color(ROT),
                     Text("Coins " + std::to_string(run.coins))
                         .font(Font::body())
                         .color(GOLD),
                 }
                     .spacing(18),
             })
      .spacing(8)
      .padding(16)
      .background(card())
      .padding(16)
      .align(Alignment::TopLeading);
}

View Hud::streak()
{
  const Combo* combo = scene().sceneData<const Combo>();

  if (!combo || combo->count < COMBO_SHOWN_FROM)
    return Empty();

  // The streak, and what it makes each kill worth, the time left to keep it
  // going below.
  return VStack{
      Text(std::to_string(combo->count) + " KILL STREAK")
          .font(Font::headline())
          .color(combo->multiplier > 1.0f ? GOLD : BONE),
      Text(multiplierText(combo->multiplier)).font(Font::title()).color(GOLD),
      ProgressBar(std::clamp(combo->left / COMBO_WINDOW, 0.0f, 1.0f))
          .frame(140, 6)
          .tint(GOLD),
  }
      .spacing(4)
      .padding(Insets{.top = 140.0f, .trailing = 28.0f})
      .align(Alignment::TopTrailing);
}

View Hud::surge()
{
  const Horde* horde = scene().sceneData<const Horde>();
  const Settings* settings = scene().sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (!horde || !arena ||
      (horde->surging == 0 && horde->surgeIn > arena->surgeWarning))
    return Empty();

  return Text(horde->surging > 0 ? "HERE THEY COME" : "THE HORDE IS COMING")
      .font(Font::title().sized(40))
      .color(BLOOD)
      .padding(Insets{.top = 90.0f})
      .align(Alignment::Top);
}

std::vector<View> Hud::upgradeLines(const Offer& offer)
{
  const UpgradeInfo& info = upgradeInfo(offer.upgrade);
  std::string helps;

  // A gun upgrade says whose gun; the rest help everyone.
  if (info.scope == UpgradeScope::Gun)
  {
    const Gunner* gunner =
        offer.who.isValid() ? offer.who.getComponent<const Gunner>() : nullptr;
    const std::string held =
        gunner ? gunner->weapon.getOrDefault().title : std::string();
    helps = whose(offer.who) + " " + held;
  }
  else
    helps = info.scope == UpgradeScope::Party ? "Whole party" : "Everyone";

  std::vector<View> lines{Text(helps).font(Font::caption()).color(ROT)};

  if (info.rare)
    lines.push_back(Text("RARE").font(Font::caption()).color(GOLD));

  lines.push_back(
      Text(info.name).font(Font::headline()).color(info.rare ? GOLD : BONE));
  lines.push_back(Text(info.detail).font(Font::body()).color(ROT));
  return lines;
}

View Hud::weapon(const Gunner& gunner)
{
  if (gunner.weapon.empty())
    return Empty();

  const WeaponSpec& held = gunner.weapon.getOrDefault();
  const Boosts boosts = partyBoosts(
      scene().sceneData<const Party>(), scene().sceneData<const Progress>());

  return VStack{
      Image(held.icon).frame(128, 52),
      Text(held.title).font(Font::body()).color(BONE),
      rounds(gunner, held, boosts, 128),
  }
      .spacing(4)
      .padding(14)
      .background(card())
      .padding(16)
      .align(Alignment::TopTrailing);
}

std::string Hud::whose(const sfs::Entity& who)
{
  const Survivor* survivor =
      who.isValid() ? who.getComponent<const Survivor>() : nullptr;

  if (!survivor || !who.hasComponent<Companion>())
    return "Your";

  return survivor->name + "'s";
}

} // namespace rotgut
