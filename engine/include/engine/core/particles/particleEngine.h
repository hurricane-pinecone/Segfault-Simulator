#pragma once

#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h" // IWYU pragma: keep -- registry->query<T>()
#include "engine/core/particles/decal.h"
#include "engine/core/particles/iParticleCollisionSource.h"
#include "engine/core/particles/particle.h"
#include "engine/core/particles/particleEffect.h"
#include "engine/core/particles/particleEffectAsset.h"
#include "engine/core/types/blendMode.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sfs
{

struct ParticleEmitterComponent;

// Per-spawn physics override, layered on top of the effect's own emission. Lets
// a caller inject the momentum of whatever produced the burst (a bullet hit, an
// explosion, a footstep) so the same effect can spray in any direction.
struct ParticleSpawnParams
{
  // Added to every emitted particle's initial velocity (world tiles/sec, and
  // height/sec for Z). This is the inherited/impact momentum.
  glm::vec2 velocity{0.0f, 0.0f};
  float velocityZ = 0.0f;

  // Added to every particle's start height: a burst from above the ground it
  // lands on (a hit at head height whose spray falls to the floor), as an
  // emitter's offset.z lifts its particles.
  float height = 0.0f;

  // When true and `velocity` is non-zero, the emission spread/cone is centred
  // on the velocity's direction instead of +X, so the spray fans along the
  // impact.
  bool aimAlongVelocity = true;
};

// A live particle as it's drawn, in the game's own 2D space (Space2D places it
// in the world), or in screen pixels when its effect simulates there.
struct ParticleSprite
{
  glm::vec2 position{0.0f};
  float height = 0.0f; // above the ground it moves over
  float size = 1.0f;   // across, in the game's units (pixels on screen)
  float rotation = 0.0f;
  // How fast it's moving: across the plane, and up (a stretched effect's
  // streaks lie along it).
  glm::vec3 velocity{0.0f};
  glm::vec4 color{1.0f}; // linear RGB, and alpha (not premultiplied)
  glm::vec4 uvRect{0.0f, 0.0f, 1.0f, 1.0f}; // its texture's frame
};

// One effect's live particles (every occurrence of it), sharing a texture and
// blending: drawn together.
struct ParticleSpriteBatch
{
  const std::string* textureId = nullptr;
  BlendMode blend = BlendMode::Alpha;
  bool lit = false;     // lit by the scene's light (ParticleEffectDesc::lit)
  float stretch = 0.0f; // streaks along velocity (ParticleEffectDesc::stretch)
  std::vector<ParticleSprite> sprites;
};

// Render-free particle engine: simulates particles in simulate(), in the game's
// own space (a position on its plane and a height), and hands the live ones
// out as ParticleSprites (sprites()); a render module (ParticleModule) draws
// them.
//
// Effects are registered by name as POD ParticleEffectDesc. Two spawn paths:
//   - spawnBurst(name, worldPos, elevation): fire-and-forget one-shots.
//   - ParticleEmitterComponent on an entity: continuous effect that follows it.
class ParticleEngine
{
public:
  ParticleEngine& operator=(const ParticleEngine&) = delete;

  // The registered effect's description, or nullptr if unknown. Lets a live
  // editor read a desc, tweak fields, and re-register it (registerEffect
  // replaces by name) to reconfigure the running game.
  const ParticleEffectDesc* effect(const std::string& name) const;

  // Names of every registered effect, for discovery (e.g. a Lua console listing
  // what can be spawned/configured).
  std::vector<std::string> effectNames() const;

  // Ground elevation at a world position, from the collision source (0 if none
  // is set). Lets a caller spawn a burst on the terrain without its own lookup.
  float groundElevationAt(glm::vec2 worldPos) const
  {
    return m_collisionSource ? m_collisionSource->groundElevation(worldPos)
                             : 0.0f;
  }

  bool hasEffect(const std::string& name) const;

  int liveParticleCount() const;

  // Register (or replace) an effect under a name. The name keys spawnBurst()
  // and ParticleEmitterComponent::effect.
  void registerEffect(const std::string& name, const ParticleEffectDesc& desc);

  // The surface particles collide with and stick to (terrain heightfield or
  // scene colliders). When set, world particles with a GroundBehavior stick to
  // it and leave decals via the sink; it also answers ground-elevation for
  // terrain-aware spawns. Without one, particles fall to their spawn plane.
  void setCollisionSource(const IParticleCollisionSource* source)
  {
    m_collisionSource = source;
  }

  // Optional decal sink. When set, particles whose effect has leavesDecal stamp
  // a persistent mark on the surface they hit.
  void setDecalSink(IDecalSink* sink) { m_decalSink = sink; }

  // Global ceiling on total live particles across every emitter + burst. Once
  // reached, new emissions are dropped (graceful) so stacked effects can't run
  // the particle count -- and the frame cost -- away.
  void setMaxParticles(int max) { m_maxParticles = max; }

  // The registry the entity-emitter sync reads from (set by the owning module).
  void setRegistry(Registry* r) { registry = r; }

  // How fast particles' time runs (1 as it is; 0 freezes them where they are
  // and stops emitting: a paused game).
  void setTimeScale(float scale) { m_timeScale = glm::max(scale, 0.0f); }

  // Advance every emitter and burst.
  void simulate(double deltaTime);

  // Fire a one-shot burst at a world tile position sitting on the given ground
  // elevation level. The optional spawn params inject impact
  // momentum/direction. Returns false if the effect name is unknown.
  bool spawnBurst(const std::string& effect,
                  glm::vec2 worldPos,
                  float elevation = 0.0f,
                  const ParticleSpawnParams& spawn = {});

  /**
   * Fires a one-shot burst of an effect asset (a ParticleEffectAsset), as
   * spawnBurst() by name. The asset is registered under its reference
   * ("asset:<id>") the first time it plays, so a component emitter may name
   * it so too; after that a burst of it looks up an id, allocating nothing.
   * @param effect the effect asset's id
   * @param worldPos where on the plane it bursts
   * @param elevation the ground level it sits on
   * @param spawn the momentum and height it's given
   * @return false if there's no such asset (warned about once)
   */
  bool spawnBurst(const AssetId& effect,
                  glm::vec2 worldPos,
                  float elevation = 0.0f,
                  const ParticleSpawnParams& spawn = {});

  // The live particles as drawn: a batch an effect, every occurrence of it
  // (its entity emitters' and its bursts') in it, so a hundred fires are one
  // batch, not a hundred. `out`'s batches and their room are reused: kept
  // from frame to frame it allocates nothing once grown.
  void sprites(std::vector<ParticleSpriteBatch>& out) const;

  float timeScale() const { return m_timeScale; }

private:
  using EffectId = int;

  struct EmitterInstance
  {
    EffectId effect = -1;

    // Origin: a point of the plane + its ground (height) level.
    glm::vec2 origin{0.0f, 0.0f};
    float groundLevel = 0.0f;
    float spawnHeightBias = 0.0f; // emitter height offset added to startHeight
    // Turned with its entity (ParticleEmitterComponent::turnWithEntity): the
    // emission shape turns by this (radians about the up axis; the launch
    // direction by aimAngle).
    float yaw = 0.0f;
    // An entity emitter's: its emit rate's scale, and its colour's.
    float rate = 1.0f;
    glm::vec4 tint{1.0f};
    // An entity emitter's scale of its emission shape, and its own capacity
    // (0: the effect's).
    glm::vec2 shapeScale{1.0f};
    int maxParticles = 0;
    // Its entity's velocity (from where its origin was last frame), and how
    // much of it particles leave with.
    glm::vec2 lastOrigin{0.0f, 0.0f};
    float lastHeight = 0.0f;
    bool hasLast = false;
    float inherit = 0.0f;
    // An entity emitter that moved since last frame: where it was then (its
    // particles this frame are spread along the way from there, so a fast
    // one, or one in a sped-up game, leaves a trail rather than clumps).
    glm::vec2 trailFrom{0.0f, 0.0f};
    bool trails = false;

    // Impact momentum added to each emitted particle, and the spread centre
    // (radians) the emission fans around (0 = +X). Set from
    // ParticleSpawnParams.
    glm::vec2 baseVelocity{0.0f, 0.0f};
    float baseVelocityZ = 0.0f;
    float aimAngle = 0.0f;

    // Continuous component emitters track an entity and re-emit; a finished
    // entity (removed/disabled) stops emitting and drains.
    bool emitting = true;

    // Emission bookkeeping.
    float emitAccumulator = 0.0f;
    float burstTimer = 0.0f;
    int pendingBurst = 0;

    std::vector<Particle> particles;
    uint32_t rng = 0x9e3779b9u;
  };

  // A registered effect: its own description, or, for an effect asset, the
  // asset it reads live (so an edit to the asset shows at once), the copy
  // made as it registered standing in should the asset go.
  struct Effect
  {
    ParticleEffectDesc own;
    AssetRef<ParticleEffectAsset> asset;
  };

  // An entity's emitter, in the pool its ParticleEmitterComponent::instance
  // indexes. It outlives its entity until its particles drain.
  struct EntityEmitter
  {
    EmitterInstance emitter;
    // The entity whose component holds it (a copied component's handle
    // names someone else's, and gets its own).
    Entity::EntityId owner{};
    // What its effect was found from, and the effects' revision then: found
    // again only when one changes.
    AssetId boundAsset;
    std::string boundName;
    uint32_t boundRevision = 0;
    bool used = false;
    // Whether its entity was seen with its component this update.
    bool seen = false;
  };

  // The scene's wind this update (Wind: its velocity across the plane), and
  // the enabled wind zones there (WindZoneComponent): where each is, how far
  // it reaches and its wind. Rebuilt each update; its room is kept.
  struct WindZoneArea
  {
    glm::vec2 center{0.0f};
    float radius = 0.0f;
    glm::vec2 wind{0.0f};
  };

  // Adds or replaces an effect under a name; a non-empty `asset` is read
  // live, `desc` its stand-in.
  EffectId addEffect(const std::string& name,
                     const ParticleEffectDesc& desc,
                     const AssetRef<ParticleEffectAsset>& asset);

  static void applySpawnParams(EmitterInstance& inst,
                               const ParticleSpawnParams& spawn);

  // Finds an emitter's effect again if what it names, or the effects, have
  // changed since it was last found; a new effect starts it afresh.
  void bindEffect(EntityEmitter& slot,
                  const ParticleEmitterComponent& component,
                  Entity::EntityId entity);

  // A registered effect's description: its asset's, live, or its own.
  const ParticleEffectDesc& descOf(EffectId id) const;

  // A registered effect's id; a name that's an asset reference registers its
  // asset. -1 if there's none.
  EffectId effectIdOf(const std::string& name);
  // An effect asset's id, registered the first time it's asked for; -1 if
  // there's none (kept, so a missing one is looked for and warned about once).
  EffectId effectIdOf(const AssetId& asset);

  // Stamp the splatter for a collision: the shaper produces the marks, then the
  // hit's surface (ground/water vs wall) decides how they're placed.
  void emitDecal(EmitterInstance& inst,
                 const ParticleEffectDesc& desc,
                 const Particle& p,
                 const ParticleHit& hit);

  void emitParticles(EmitterInstance& inst,
                     const ParticleEffectDesc& desc,
                     int count);

  // Read the scene's wind and its zones (none without a registry).
  void gatherWind();

  // The pool slot an entity's component plays through, given one if it has
  // none (or holds a handle that isn't its own).
  EntityEmitter& slotFor(Entity::EntityId entity,
                         ParticleEmitterComponent& component);

  // A burst of a registered effect, by its id.
  bool spawnBurstOf(EffectId fx,
                    glm::vec2 worldPos,
                    float elevation,
                    const ParticleSpawnParams& spawn);

  void
  stepInstance(EmitterInstance& inst, const ParticleEffectDesc& desc, float dt);

  void syncComponentEmitters(float dt);

  // The wind at a point of the plane: the scene's, and each zone's there.
  glm::vec2 windAt(const glm::vec2& point) const;

  Registry* registry = nullptr;
  const IParticleCollisionSource* m_collisionSource = nullptr;
  IDecalSink* m_decalSink = nullptr;

  std::vector<Effect> m_effects;
  std::unordered_map<std::string, EffectId> m_effectIds;
  // Moves whenever an effect is added or replaced.
  uint32_t m_effectsRevision = 1;
  // Effect assets by id: their registered effect, or -1 for one not found.
  std::unordered_map<AssetId, EffectId, AssetIdHash> m_assetEffectIds;

  // Continuous emitters bound to an entity (a pool their components hold
  // handles into, its free slots listed, each keeping its particles' room)
  // and transient fire-and-forget bursts. Both drain their particles before
  // being dropped.
  std::vector<EntityEmitter> m_entityEmitters;
  std::vector<int32_t> m_freeEntityEmitters;
  std::vector<EmitterInstance> m_bursts;
  // Finished bursts kept with their particles' room, to be the next ones
  // (bursts come and go many times a second: none allocates once warm).
  std::vector<EmitterInstance> m_spareBursts;
  // Each effect's batch in sprites()' output this call (-1: none yet).
  mutable std::vector<int> m_batchOf;
  glm::vec2 m_wind{0.0f};
  std::vector<WindZoneArea> m_windZones;
  // Global live-particle ceiling (see setMaxParticles).
  int m_maxParticles = 6000;
  float m_timeScale = 1.0f;

  uint32_t m_burstSeed = 0x6d2b79f5u;
};

} // namespace sfs
