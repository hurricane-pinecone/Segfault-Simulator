#include "../../testHarness.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/particleEmitterComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/windZoneComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/particles/decal.h"
#include "engine/core/particles/iParticleCollisionSource.h"
#include "engine/core/particles/particleEffect.h"
#include "engine/core/particles/particleEffectAsset.h"
#include "engine/core/particles/particleEngine.h"
#include "engine/core/sceneData/wind.h"
#include "engine/core/types/blendMode.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace sfs;

namespace
{
// Keeps the marks it's given.
struct MarkSink : IDecalSink
{
  void addDecal(const DecalSpawn& spawn) override { marks.push_back(spawn); }
  std::vector<DecalSpawn> marks;
};

// A collision source that counts its sweeps and is never hit.
struct EmptyGround : IParticleCollisionSource
{
  ParticleHit sweep(const ParticleSweep&) const override
  {
    ++sweeps;
    return {};
  }
  mutable int sweeps = 0;
};

// The one effect asset the tests' asset lookup knows, and how often it's
// asked.
const AssetId KNOWN{1, 2};
ParticleEffectAsset s_asset;
int s_lookups = 0;

ParticleEffectDesc burstEffect(int count, float lifetime)
{
  ParticleEffectDesc d;
  d.burstCount = count;
  d.lifetime = FloatRange::of(lifetime);
  d.speed = FloatRange::of(0.0f);
  d.ground = GroundBehavior::None;
  return d;
}

const ScriptableObject* findAsset(const AssetId& asset)
{
  ++s_lookups;
  return asset == KNOWN ? &s_asset : nullptr;
}

// One particle that stays where it's made, carried by the wind toward
// `influence` times it, through drag 2.
ParticleEffectDesc driftEffect(float influence)
{
  ParticleEffectDesc d = burstEffect(1, 100.0f);
  d.drag = 2.0f;
  d.windInfluence = influence;
  return d;
}

// Where the one live particle is.
glm::vec2 onlyParticle(const ParticleEngine& engine)
{
  std::vector<ParticleSpriteBatch> batches;
  engine.sprites(batches);
  return batches.empty() || batches[0].sprites.empty()
             ? glm::vec2(NAN)
             : batches[0].sprites[0].position;
}

// The one particle's speed after `seconds` of 10 ms steps, from its last step.
glm::vec2 settledVelocity(ParticleEngine& engine, float seconds)
{
  constexpr double STEP = 0.01;

  for (double t = 0.0; t < seconds; t += STEP)
    engine.simulate(STEP);

  const glm::vec2 before = onlyParticle(engine);
  engine.simulate(STEP);
  return (onlyParticle(engine) - before) / static_cast<float>(STEP);
}

// A wind zone at `at` reaching `radius` round it.
Entity windZone(Registry& registry,
                const glm::vec2& wind,
                const glm::vec2& at = glm::vec2(0.0f),
                float radius = 100.0f)
{
  Entity zone = registry.createEntity();
  zone.addComponent<TransformComponent>(
      TransformComponent{glm::vec3(at, 0.0f)});
  zone.addComponent<WindZoneComponent>(WindZoneComponent{wind, radius, true});
  return zone;
}

// The scene's wind, blowing `speed` m/s along +X.
void sceneWind(Registry& registry, float speed)
{
  registry.requireSceneData<Wind>() = Wind{.direction = 0.0f, .speed = speed};
}
} // namespace

int main()
{
  TEST("effects should register, replace by name, and list sorted")
  {
    ParticleEngine engine;
    CHECK(!engine.hasEffect("spark"));
    CHECK(engine.effect("spark") == nullptr);

    engine.registerEffect("spark", burstEffect(5, 1.0f));
    engine.registerEffect("smoke", burstEffect(3, 2.0f));
    CHECK(engine.hasEffect("spark"));
    CHECK(engine.effect("spark") != nullptr);

    // an empty texture draws with the built-in shape texture
    CHECK(particleTexture(*engine.effect("spark")) == std::string("white_dot"));

    const std::vector<std::string> names = engine.effectNames();
    CHECK(names.size() == 2);
    CHECK(names[0] == "smoke"); // effectNames() is sorted
    CHECK(names[1] == "spark");

    // re-registering a name replaces rather than duplicates
    engine.registerEffect("spark", burstEffect(9, 1.0f));
    CHECK(engine.effectNames().size() == 2);
    CHECK(engine.effect("spark")->burstCount == 9);
  }

  TEST("spawnBurst should reject an unknown effect and emit on simulate")
  {
    ParticleEngine engine;
    engine.registerEffect("spark", burstEffect(5, 1.0f));

    CHECK(!engine.spawnBurst("does-not-exist", {0.0f, 0.0f}));
    CHECK(engine.spawnBurst("spark", {0.0f, 0.0f}));

    // burst particles materialise on the next simulate(), not at spawn time
    CHECK(engine.liveParticleCount() == 0);
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 5);
  }

  TEST("a burst's spawn height should lift its particles above its ground")
  {
    ParticleEngine engine;
    ParticleEffectDesc lifted = burstEffect(3, 10.0f);
    lifted.startHeight = FloatRange::of(0.25f);
    engine.registerEffect("spray", lifted);
    ParticleSpawnParams spawn;
    spawn.height = 1.5f;
    engine.spawnBurst("spray", {0.0f, 0.0f}, 0.0f, spawn);
    engine.simulate(0.01);

    std::vector<ParticleSpriteBatch> batches;
    engine.sprites(batches);
    CHECK(batches.size() == 1u);
    CHECK(batches.size() == 1u && batches[0].sprites.size() == 3u);

    for (const ParticleSprite& sprite : batches[0].sprites)
      CHECK(std::abs(sprite.height - 1.75f) < 1e-3f);
  }

  TEST("many bursts of one effect should draw as one batch, another effect "
       "as another, and the batches should be reused from call to call")
  {
    ParticleEngine engine;
    engine.registerEffect("flame", burstEffect(2, 10.0f));
    ParticleEffectDesc glow = burstEffect(1, 10.0f);
    glow.blend = BlendMode::Additive;
    engine.registerEffect("glow", glow);

    for (int i = 0; i < 100; ++i)
      engine.spawnBurst("flame", {static_cast<float>(i), 0.0f});

    engine.spawnBurst("glow", {0.0f, 5.0f});
    engine.simulate(0.01);

    std::vector<ParticleSpriteBatch> batches;
    engine.sprites(batches);
    CHECK(batches.size() == 2u);
    std::size_t flames = 0;

    for (const ParticleSpriteBatch& batch : batches)
      if (batch.blend == BlendMode::Alpha)
        flames = batch.sprites.size();

    CHECK(flames == 200u);
    const ParticleSprite* first = batches.empty() || batches[0].sprites.empty()
                                      ? nullptr
                                      : batches[0].sprites.data();
    engine.sprites(batches);
    CHECK(batches.size() == 2u);
    CHECK(!batches.empty() && batches[0].sprites.data() == first);
  }

  TEST("a staining effect that lands on its plane should mark where it lands")
  {
    ParticleEngine engine;
    MarkSink sink;
    EmptyGround ground;
    engine.setDecalSink(&sink);
    engine.setCollisionSource(&ground);
    ParticleEffectDesc drops = burstEffect(4, 10.0f);
    drops.startHeight = FloatRange::of(0.5f);
    drops.gravityZ = -10.0f;
    drops.ground = GroundBehavior::Die;
    drops.landsOnPlane = true;
    drops.leavesDecal = true;
    drops.decal.normalTexture = "asset:wet";
    drops.decal.roughness = 0.2f;
    engine.registerEffect("drops", drops);
    engine.spawnBurst("drops", {2.0f, 3.0f}, 0.0f);

    for (int step = 0; step < 100; ++step)
      engine.simulate(0.01);

    // One mark a drop (a pool, and streaks for a fast one), all on the
    // ground where they fell, and the collider sweep skipped.
    CHECK(sink.marks.size() >= 4u);
    CHECK(ground.sweeps == 0);
    CHECK(engine.liveParticleCount() == 0);

    for (const DecalSpawn& mark : sink.marks)
      CHECK(mark.surface == DecalSurface::Ground &&
            glm::distance(mark.worldPos, glm::vec2(2.0f, 3.0f)) < 0.5f &&
            mark.roughness == 0.2f);

    // A particle that sticks marks once, as it lands, not each step after.
    sink.marks.clear();
    drops.ground = GroundBehavior::Stick;
    drops.stickDuration = 5.0f;
    drops.burstCount = 1;
    drops.decal.streaks.maxCount = 0;
    engine.registerEffect("drops", drops);
    engine.spawnBurst("drops", {0.0f, 0.0f}, 0.0f);

    for (int step = 0; step < 100; ++step)
      engine.simulate(0.01);

    CHECK(sink.marks.size() == 1u);
  }

  TEST("particles should age out and drain the burst")
  {
    ParticleEngine engine;
    engine.registerEffect("spark", burstEffect(4, 1.0f));
    engine.spawnBurst("spark", {0.0f, 0.0f});
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 4);
    engine.simulate(2.0); // past the 1s lifetime
    CHECK(engine.liveParticleCount() == 0);
  }

  TEST("the global cap should drop over-budget emissions")
  {
    ParticleEngine engine;
    engine.setMaxParticles(3);
    engine.registerEffect("spark", burstEffect(10, 1.0f));
    engine.spawnBurst("spark", {0.0f, 0.0f});
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 3);
  }

  TEST("sprites should hand out the live particles, an effect a batch")
  {
    ParticleEngine engine;
    engine.registerEffect("spark", burstEffect(6, 1.0f));
    engine.spawnBurst("spark", {2.0f, 3.0f});
    engine.simulate(0.1);

    std::vector<ParticleSpriteBatch> batches;
    engine.sprites(batches);
    CHECK(batches.size() == 1);
    CHECK(batches[0].sprites.size() == 6);
    CHECK(testing::approx(batches[0].sprites[0].position.x, 2.0f));
    CHECK(batches[0].blend == BlendMode::Alpha);

    // with no live particles, no batch is handed out
    engine.simulate(5.0);
    std::vector<ParticleSpriteBatch> empty;
    engine.sprites(empty);
    CHECK(empty.empty());
  }

  TEST("an additive effect should carry its blend mode to the batch")
  {
    ParticleEngine engine;
    ParticleEffectDesc d = burstEffect(2, 1.0f);
    d.blend = BlendMode::Additive;
    engine.registerEffect("glow", d);
    engine.spawnBurst("glow", {0.0f, 0.0f});
    engine.simulate(0.1);

    std::vector<ParticleSpriteBatch> batches;
    engine.sprites(batches);
    CHECK(batches.size() == 1);
    CHECK(batches[0].blend == BlendMode::Additive);
  }

  TEST("an emitter's shape scale should stretch where a box spawns, and its "
       "cap override the effect's")
  {
    Registry registry;
    ParticleEngine engine;
    engine.setRegistry(&registry);
    ParticleEffectDesc d = burstEffect(0, 10.0f);
    d.shape = EmissionShape::Box;
    d.boxExtents = {1.0f, 2.0f};
    d.emitRate = 2000.0f;
    d.maxParticles = 512;
    engine.registerEffect("dust", d);

    Entity entity = registry.createEntity();
    entity.addComponent<TransformComponent>();
    ParticleEmitterComponent emitter("dust");
    emitter.shapeScale = {3.0f, 0.5f};
    entity.addComponent<ParticleEmitterComponent>(emitter);
    registry.flushEntities();
    engine.simulate(0.1);

    std::vector<ParticleSpriteBatch> batches;
    engine.sprites(batches);
    CHECK(batches.size() == 1 && batches[0].sprites.size() == 200);
    bool within = true;
    float widest = 0.0f;

    for (const ParticleSprite& sprite : batches[0].sprites)
    {
      within = within && std::abs(sprite.position.x) <= 3.0f + 1e-4f &&
               std::abs(sprite.position.y) <= 1.0f + 1e-4f;
      widest = std::max(widest, std::abs(sprite.position.x));
    }

    CHECK(within);
    CHECK(widest > 2.0f); // past the effect's own extent

    auto& own = *entity.getComponent<ParticleEmitterComponent>();
    own.maxParticles = 600;
    engine.simulate(0.3);
    CHECK(engine.liveParticleCount() == 600); // over the effect's 512
    own.maxParticles = 0;
    ParticleEffectDesc capped = d;
    capped.maxParticles = 20;
    engine.registerEffect("capped", capped);
    own.effect = "capped";
    own.maxParticles = 50;
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 50);
  }

  TEST("a particle with drag d and wind influence k should settle at k times "
       "the scene's wind")
  {
    Registry registry;
    sceneWind(registry, 5.0f);
    ParticleEngine engine;
    engine.setRegistry(&registry);
    engine.registerEffect("dust", driftEffect(0.5f));
    engine.spawnBurst("dust", {0.0f, 0.0f});
    const glm::vec2 velocity = settledVelocity(engine, 5.0f);
    // A step's damping keeps it a hair (d * dt) under.
    CHECK(testing::approx(velocity.x, 2.5f, 0.07f));
    CHECK(testing::approx(velocity.y, 0.0f, 1e-4f));
  }

  TEST("with no wind, or no influence, a particle should run as before")
  {
    Registry registry;
    ParticleEngine engine;
    engine.setRegistry(&registry);
    engine.registerEffect("dust", driftEffect(0.5f));
    engine.spawnBurst("dust", {1.0f, 2.0f});
    CHECK(glm::length(settledVelocity(engine, 1.0f)) < 1e-4f);

    Registry windy;
    sceneWind(windy, 5.0f);
    windZone(windy, {5.0f, 0.0f});
    windy.flushEntities();
    ParticleEngine still;
    still.setRegistry(&windy);
    still.registerEffect("dust", driftEffect(0.0f));
    still.spawnBurst("dust", {1.0f, 2.0f});
    CHECK(glm::length(settledVelocity(still, 1.0f)) < 1e-4f);
  }

  TEST("wind zones should add to the scene's wind within their reach, fading "
       "to their edge, and a disabled one blow nothing")
  {
    Registry registry;
    sceneWind(registry, 3.0f);
    windZone(registry, {0.0f, 4.0f});
    windZone(registry, {0.0f, 2.0f}, {5.0f, 0.0f}, 10.0f);    // half way out
    windZone(registry, {40.0f, 0.0f}, {100.0f, 0.0f}, 10.0f); // out of reach
    Entity off = windZone(registry, {50.0f, 50.0f});
    off.getComponent<WindZoneComponent>()->enabled = false;
    registry.flushEntities();
    ParticleEngine engine;
    engine.setRegistry(&registry);
    engine.registerEffect("dust", driftEffect(1.0f));
    engine.spawnBurst("dust", {0.0f, 0.0f});
    const glm::vec2 velocity = settledVelocity(engine, 5.0f);
    CHECK(testing::approx(velocity.x, 3.0f, 0.08f));
    CHECK(testing::approx(velocity.y, 5.0f, 0.12f));
  }

  TEST("an effect asset should register the first time it bursts, under its "
       "reference, and a missing one be looked for once")
  {
    s_asset.effect = burstEffect(5, 10.0f);
    s_lookups = 0;
    detail::setScriptableObjectResolver(&findAsset);
    ParticleEngine engine;
    CHECK(engine.spawnBurst(KNOWN, {0.0f, 0.0f}));
    CHECK(engine.spawnBurst(KNOWN, {1.0f, 0.0f}));
    CHECK(s_lookups == 1);
    CHECK(engine.hasEffect(KNOWN.reference()));
    // By its reference, as a component names it.
    CHECK(engine.spawnBurst(KNOWN.reference(), {2.0f, 0.0f}));
    CHECK(s_lookups == 1);
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 15);

    const AssetId missing{3, 4};
    CHECK(!engine.spawnBurst(missing, {0.0f, 0.0f}));
    CHECK(!engine.spawnBurst(missing, {0.0f, 0.0f}));
    CHECK(s_lookups == 2);
    CHECK(!engine.spawnBurst("no such effect", {0.0f, 0.0f}));
    detail::setScriptableObjectResolver(nullptr);
  }

  TEST("an emitter with an effect asset should emit it, over its effect name")
  {
    s_asset.effect = burstEffect(0, 10.0f);
    s_asset.effect.emitRate = 100.0f;
    s_lookups = 0;
    detail::setScriptableObjectResolver(&findAsset);
    Registry registry;
    ParticleEngine engine;
    engine.setRegistry(&registry);
    engine.registerEffect("dust", burstEffect(0, 10.0f));

    Entity entity = registry.createEntity();
    entity.addComponent<TransformComponent>();
    ParticleEmitterComponent emitter("dust");
    emitter.asset = AssetRef<ParticleEffectAsset>(KNOWN);
    entity.addComponent<ParticleEmitterComponent>(emitter);
    registry.flushEntities();
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 10);
    CHECK(s_lookups == 1);
    detail::setScriptableObjectResolver(nullptr);
  }

  TEST("an edit to an effect asset should show at once, without registering "
       "it again")
  {
    s_asset.effect = burstEffect(5, 10.0f);
    s_lookups = 0;
    detail::setScriptableObjectResolver(&findAsset);
    ParticleEngine engine;
    CHECK(engine.spawnBurst(KNOWN, {0.0f, 0.0f}));
    engine.simulate(0.05);
    CHECK(engine.liveParticleCount() == 5);

    // The editor reloads an asset in place.
    s_asset.effect.burstCount = 8;
    CHECK(engine.spawnBurst(KNOWN, {0.0f, 0.0f}));
    engine.simulate(0.05);
    CHECK(engine.liveParticleCount() == 13);
    CHECK(engine.effect(KNOWN.reference())->burstCount == 8);
    CHECK(s_lookups == 1);
    detail::setScriptableObjectResolver(nullptr);
  }

  TEST("an entity emitter should hold its own pool slot, drain when its entity "
       "goes, and its slot then serve the next one")
  {
    Registry registry;
    ParticleEngine engine;
    engine.setRegistry(&registry);
    ParticleEffectDesc smoke = burstEffect(0, 0.5f);
    smoke.emitRate = 100.0f;
    engine.registerEffect("smoke", smoke);

    Entity first = registry.createEntity();
    first.addComponent<TransformComponent>();
    first.addComponent<ParticleEmitterComponent>("smoke");
    registry.flushEntities();
    engine.simulate(0.1);
    const int32_t firstSlot =
        first.getComponent<ParticleEmitterComponent>()->instance;
    CHECK(firstSlot >= 0);
    CHECK(engine.liveParticleCount() == 10);

    // A copy of the first's component, its handle and all, gets its own.
    Entity second = registry.createEntity();
    second.addComponent<TransformComponent>();
    second.addComponent<ParticleEmitterComponent>(
        *first.getComponent<ParticleEmitterComponent>());
    registry.flushEntities();
    engine.simulate(0.1);
    const int32_t secondSlot =
        second.getComponent<ParticleEmitterComponent>()->instance;
    CHECK(secondSlot >= 0 && secondSlot != firstSlot);
    CHECK(first.getComponent<ParticleEmitterComponent>()->instance ==
          firstSlot);
    CHECK(engine.liveParticleCount() == 30); // 20 + 10

    // Gone, its particles drain (they live 0.5 s), then its slot is free.
    registry.destroyEntity(first);
    registry.flushEntities();
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() > 30);
    engine.simulate(0.6);

    Entity third = registry.createEntity();
    third.addComponent<TransformComponent>();
    third.addComponent<ParticleEmitterComponent>("smoke");
    registry.flushEntities();
    engine.simulate(0.1);
    CHECK(third.getComponent<ParticleEmitterComponent>()->instance ==
          firstSlot);
  }

  TEST("an emitter naming an effect registered later should start once it's "
       "registered")
  {
    Registry registry;
    ParticleEngine engine;
    engine.setRegistry(&registry);
    Entity entity = registry.createEntity();
    entity.addComponent<TransformComponent>();
    entity.addComponent<ParticleEmitterComponent>("late");
    registry.flushEntities();
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 0);

    ParticleEffectDesc late = burstEffect(0, 10.0f);
    late.emitRate = 100.0f;
    engine.registerEffect("late", late);
    engine.simulate(0.1);
    CHECK(engine.liveParticleCount() == 10);
  }

  return testing::report("particleEngineTests");
}
