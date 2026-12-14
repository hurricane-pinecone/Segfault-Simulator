# Particles in your game

Getting particles into a rendered game: register the render module, spawn effects,
and make their marks stick. Authoring the effects themselves — the
`ParticleEffectDesc`, shapes, curves — is engine-core; read more in
[Particle engine](../../core/particles/index.md) and [Decals & splatter](../../core/particles/decals/index.md).

## Add the particle module

Particles render through a `ParticleModule` on your `RenderSystem`. It works in
every [style](../rendering/styles/index.md): particles simulate in the game's
own space (a position on its plane and a height), and are drawn as quads facing
the camera. A 2D game's are placed through its `Space2D`, as its sprites are; in
a 3D world a particle's plane is the ground (XY) and its height is up (Z).

```cpp
#include "engine/runtime/rendering/modules/particleModule.h"

auto& particles = render.withModule<sfs::ParticleModule>(assetStore());
particles.registerEffect("spark", makeSparkEffect()); // your authored effect
```

`ParticleModule` is a `ParticleEngine`, so everything below is on the module you
get back from `withModule`. `StandardScene` registers one for you (with stains
on), so a scene made in the editor has it already:

```cpp
auto* particles = graphics().module<sfs::ParticleModule>(); // the graphics facility
```

## Effect assets

An effect is usually an asset: a `ParticleEffectAsset` (`.asset`, made by
right-clicking a folder in the Assets panel, **New Scriptable Object >
Particle Effect Asset**), as Unity's particle
system prefabs and Unreal's Niagara systems are. It holds one
`ParticleEffectDesc`, edited in the Inspector and saved with the project, so an
effect is tuned without a rebuild. Game code names it with an
`sfs::AssetRef<sfs::ParticleEffectAsset>` field (set in the editor, typically
on a settings asset) and bursts it through the `particles()` facility, on any
System, Service, GameObject or Scene:

```cpp
#include <engine/runtime/facilities/particles.h>

struct EffectsSpec : sfs::ScriptableObject
{
  sfs::AssetRef<sfs::ParticleEffectAsset> sparks;
};

// A shot hits a wall: sparks thrown back toward the gun.
sfs::ParticleSpawnParams back;
back.velocity = -glm::vec2(shot.direction) * 3.0f;
particles().burst(effects.sparks, hit.point, back);
```

`burst(effect, at, spawn = {}, ground = 0)` starts the particles at `at` (its
z: how high) and lets them fall to the ground at height `ground`. It gives
`false`, and does nothing, in a scene that draws no particles (a headless
run), so gameplay never depends on one. A ParticleEmitterComponent plays an
asset through its `asset` field.

An asset effect is registered with the particle engine the first time it
plays, under its reference (`"asset:<id>"`); after that a burst of it costs a
lookup of its id, with no allocation. A reference to a missing asset is
warned about once, and its bursts show nothing. The engine reads the asset
itself, not a copy, so an edit to it in the editor shows at once, in bursts
and emitters alike.

Effects built in code are registered by name, as below, and burst by name
(`particles().burst("splash", at)`).

## Spawning

### One-shot burst

```cpp
particles.spawnBurst("splash", position, height);
```

`position` is a point on the game's plane and `height` the ground level the
burst sits on (`0` for a flat game). `spawnBurst` returns `false` if the effect
name isn't registered.

To spawn "on the ground" without looking up the height yourself (once stains
are enabled with a terrain):

```cpp
particles.spawnBurst("splash", pos, particles.groundElevationAt(pos));
```

### Continuous emitter on an entity

Attach a `ParticleEmitterComponent` to emit continuously from a moving entity (a
torch, a wounded actor). The module follows the entity's world transform each
frame, so an emitter that's a child of something moves with it:

```cpp
entity.addComponent<sfs::ParticleEmitterComponent>(
    "smoke",                      // a registered effect with an emitRate
    glm::vec3{0.0f, 0.0f, 0.4f}); // offset from the entity (z: height)
```

Set `enabled = false` on the component to stop emitting; existing particles drain
out naturally. The component is reflected, so emitters can be placed in the
editor.

An emitter on a vehicle that turns and moves, fed by something that varies (a
dirt bike's rear wheel, a fire truck's hose):

```cpp
auto& emitter = entity.addComponent<sfs::ParticleEmitterComponent>("dust");
emitter.turnWithEntity = true; // offset, shape and launch direction turn with
                               // the entity's heading: the effect's +X is its +x
emitter.inheritVelocity = 1.0f; // particles leave with the entity's velocity
emitter.rate = flow;            // a share of the effect's emitRate (0: none)
emitter.tint = {0.9f, 0.75f, 0.45f, 1.0f}; // multiplies the effect's colour
```

| Field | Does |
| --- | --- |
| `asset` | the effect asset it emits (set: it wins over `effect`) |
| `effect`, `offset`, `enabled` | with no `asset`, which effect registered in code; from where (z: height above the entity); whether it emits |
| `rate` | how much of the effect's `emitRate` it emits (1 as authored) |
| `turnWithEntity` | the offset, emission shape and launch direction turn with the entity's heading |
| `inheritVelocity` | how much of the entity's own velocity (from how far it moved last frame) its particles leave with |
| `tint` | multiplies the effect's colour and alpha: one effect in many colours |
| `shapeScale` | scales where the effect's emission shape spawns, per axis, before it turns with the entity (Unity's `ShapeModule.scale`): one dust effect as wide as each vehicle |
| `maxParticles` | this emitter's own capacity (0: the effect's `maxParticles`), e.g. scaled with `shapeScale` |

An entity emitter that moved since last frame spreads that frame's particles
along the way it came, so a fast one (or any in a sped-up game) leaves an even
trail rather than a clump each frame.

### Wind

The wind particles feel is the scene's `sfs::Wind`
([scene data](../rendering/light-and-sky/index.md#wind): its `speed` along its
`direction`), plus the `WindZoneComponent`s their emitter is in. A
`WindZoneComponent` is a local wind, as Unity's spherical WindZone: within its
`radius` of its entity (across the plane: the entity's x and y; it needs a
`TransformComponent`) it adds its `wind` (metres a second across the world's
XY), fully at its middle, fading to nothing at its edge, while it's `enabled`.

An effect is carried by the wind only if its `windInfluence` is above 0: its
particles get `drag * windInfluence * wind` added to their planar
acceleration, so their drag carries them toward `windInfluence` times the
wind (dust 0.5, smoke near 1, sparks 0). Each update the particle engine reads
the scene's Wind and gathers the zones once; each emitter's wind is worked out
where it is. A game's weather writes the Wind:

```cpp
if (sfs::Wind* wind = registry->sceneData<sfs::Wind>())
{
  wind->direction = glm::degrees(std::atan2(gust.y, gust.x));
  wind->speed = glm::length(gust);
}
```

A `ParticleEngine` with no registry (a tool, a test) has no wind.

### Pausing

A scene's `ParticleModule` follows the scene's clock: it simulates the frame's
real time times its time scale (`time().timeScale()`), so a game at 4x has its
particles at 4x too, and while the game is paused (`time().paused()`) every
particle is frozen where it is and all emission stops. A game pauses or speeds
up its particles only through the registry (`registry->setTimeScale()`,
`registry->setPaused()`).

`particles.setTimeScale(scale)` is a further multiplier on top (1 by default),
for a standalone `ParticleEngine` (a tool, a test): `0` freezes it, `4` runs
it four times as fast.

### Spawn momentum

Inject the impulse of whatever caused the burst (a bullet, an explosion) so the
same effect sprays along the impact direction:

```cpp
sfs::ParticleSpawnParams impact;
impact.velocity = dir * 12.0f;   // added to every particle's launch velocity
impact.aimAlongVelocity = true;  // fan the spray along that direction
particles.spawnBurst("splash", pos, height, impact);
```

`impact.height` lifts the burst's particles above the ground they land on, as
an emitter's `offset.z` does: blood from a hit at head height, falling to the
floor it marks (`spawnBurst(name, pos, floor, impact)` with `impact.height` the
hit's height above that floor).

## Making decals stick

An effect with `leavesDecal = true` stamps a mark where a particle lands. Marks
are drawn by a `DecalModule` (see
[Render modules](../rendering/render-modules/index.md#decalmodule)). Turn
stains on once, with the decal module as the sink:

```cpp
auto& decals = render.withModule<sfs::DecalModule>(assetStore());
auto& particles = render.withModule<sfs::ParticleModule>(assetStore());

// Land on the scene's solids (SolidObject + BoxCollider2D), clipped to them:
particles.enableStains(decals);

// Or land on a terrain (an ITerrainSurfaceSource, such as a VoxelWorld):
// ground, walls and water.
particles.enableStains(decals, &voxelWorld);
```

With no stains enabled, decal-leaving particles just fall to their spawn plane and
leave nothing. Marks lie on a 2D game's plane, so they show in flat and
isometric games. Tuning what a mark looks like — `DecalSpec`, `GroundBehavior`,
custom shaping — is authoring; see [Decals & splatter](../../core/particles/decals/index.md).

## Performance & budgets

- **Global cap.** `particles.setMaxParticles(n)` bounds total live particles across
  every effect; over the cap, new emissions are dropped gracefully so stacked
  effects can't run the frame cost away. Each effect also has its own
  `maxParticles` capacity per live occurrence.
- **Emitters are a pool.** Entity emitters live in one dense array; each
  `ParticleEmitterComponent` holds its slot (`instance`, hidden). An emitter
  finds its effect again only when the effect it names, or the registered
  effects, change, so a frame costs no lookups. When its entity goes, its
  particles drain, and its slot, with their memory, serves the next emitter.
- **See-through.** Particles are see-through (or glowing, for
  `BlendMode::Additive`), so they draw after everything solid, back to front.
  Each live emitter or burst is one instanced draw.
- **Lit or not.** By default a particle shows its own colour (light: sparks,
  embers, magic). An effect with `lit = true` is lit by the scene as matter is
  (sun, sky, lamps, shadows), shaded as a surface facing up and toward the
  camera: dust, sand, spray in a lit 3D world, which unlit would look dim by
  day under a physical sky and glow at night.
- **Landing cheaply.** With stains enabled, every colliding particle sweeps the
  collision source each step. An effect with `landsOnPlane = true` lands on its
  emitter's own plane instead (the emitter entity's height: put it on the ground,
  or on whatever the particles fall onto, and raise the `offset`'s z), skipping
  the sweep.
- **Bounded marks.** `decals.setMaxDecals(n)` caps how many marks are kept (the
  oldest go first, 20000 by default), and `decals.setCoverage(cellSize,
  perCell)` keeps a spot that's hit again and again from piling up marks (4
  lasting marks a spot by default, a spot being twice a mark's size unless
  `cellSize` is given).

## Module API

| Call | Purpose |
| --- | --- |
| `registerEffect(name, desc)` | register or replace an effect by name |
| `spawnBurst(name, position, height, spawn={})` | one-shot burst, by a registered name or an asset's reference |
| `spawnBurst(assetId, position, height, spawn={})` | one-shot burst of an effect asset, registered the first time |
| `enableStains(decals, terrain = nullptr)` | make decal effects land and stick |
| `groundElevationAt(position)` | surface height for a terrain-aware spawn |
| `setMaxParticles(n)` | global live-particle ceiling |
| `setTimeScale(scale)` | a multiplier on how fast particles' time runs (1; 0 freezes them) |
| `liveParticleCount()` | current live count (debug / HUD) |
| `hasEffect(name)` / `effect(name)` / `effectNames()` | inspect registered effects |

`ParticleModule` is a [render module](../rendering/render-modules/index.md);
`ParticleEmitterComponent` is the continuous entity-bound emitter component.
