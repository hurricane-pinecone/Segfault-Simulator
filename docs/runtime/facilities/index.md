# Engine facilities

Game code reaches the engine's features (raycasts, path orders, render
modules, debug lines, prefab copies) through its **facilities**: named
accessors on every `sfs::System`, `sfs::Service`, `sfs::GameObject` and
`sfs::Scene`, as Unity has `Physics.Raycast`, `NavMeshAgent.SetDestination` and
`Debug.DrawLine`.

```cpp
#include <sfs/sfs.h>

class TurretSystem : public sfs::System
{
protected:
  void create() override { registerComponent<Aim>(); }

  void update(double) override
  {
    const sfs::facility::Physics3D world = physics();
    const sfs::facility::DebugDraw lines = debugDraw();

    for (auto [turret, aim] : getEntities<Aim>())
    {
      sfs::Ray ray;
      ray.origin = aim.origin;
      ray.direction = aim.direction;

      if (const auto hit = world.raycast(ray, aim.range))
        lines.line(aim.origin, hit->point, glm::vec4(1, 0, 0, 1));
    }
  }
};
```

A facility call is the engine's API, answered at once: an order given to the
navigation reads back in the same step, a raycast answers now. It isn't an
[event](../../core/events/index.md): events are for what game systems and
services tell each other. How an engine part's own work turns out comes back as
news where it takes time (`nav::AgentEvent`: an agent arrived, is blocked, gives
way).

Game code never looks a system up (`getSystem`, `tryGetSystem`, `hasSystem`,
`forEachSystem`): engine features come from the facilities, game state from
components and scene data, and what one part tells another goes by event. The
`system-lookup` lint flags a lookup in a project's code; lookups are for hosts
and tools (the game loop, the editor, tests).

## The facilities

Each accessor returns a small handle in `sfs::facility::`, declared in
`engine/runtime/facilities/<name>.h` (all of them come with `<sfs/sfs.h>`).

| Accessor | Behind it | Queries | Commands |
| --- | --- | --- | --- |
| `physics()` | `PhysicsSystem3D` | `raycast(ray, max)`, `raycastAll(ray, out, max)` (every body along it, nearest first: a shot that goes through), `overlap(shape, position, rotation, out, filter)`, `overlaps(shape, position, rotation, filter)`, `revision()`, `hasBody(e)`, `velocity(e)`, `angularVelocity(e)`, `sleeping(e)`, `gravity()` | `addForce`, `addImpulse`, `addImpulseAt`, `addExplosionImpulse`, `launch` (a character's jump or throw), `setGravity` (writes the scene's `Gravity` scene data, which anything deriving motion from weight reads with `requireSceneData<const sfs::Gravity>()`, physics or not) |
| `navigation()` | `NavigationSystem` | per agent: `isAgent`, `state`, `solid`, `handDriven`, `pose`, `speed`, `along`, `curvature`, `hitchAngle`, `path`, `spec`, `counters`, `footprint`, `schedule`, `ranksAbove(a, b)`, `ahead`, `standHit(agent, pose, ask)`, `standsClear(agent, pose, ask)`, `standCheck(agent, ask)` (worker-safe), `touchesAlong(agent, from, hitch, segments)`, `worldFor(agent, ask)` (worker-safe); the world: `world()` (worker-safe: the costmap, the overlay, the cost layers and the planning state), `shapes(rect)` (the obstacle shapes meeting an area, from the costmap), `settings()`, `laneGraph(name)`, `scheduler()`, `planningState()` | per agent: `requestGoal(s)`, `setPath`, `cancel`, `setControls`, `takeWheel`, `handBack`, `setPlanning`, `cooperate`, `refresh`, `planAhead`, `planNow`; the world: `setLaneGraph`, `setCostLayer`, `setGround`, `setRigProvider` |
| `graphics()` | `RenderSystem` | `module<T>()` (the engine's render modules: grass, puddles, particles, UI...; or a game's own), `stats()`, `visualStyle()`, `temporalAntiAliasing()`, `renderScale()`, `headless()` (nothing drawn is seen: a [headless run](../headless/index.md), or a scene that doesn't render) | `addModule<T>(args...)` (a game's own module), `updateTexture(texture, from, to)`, `setVisualStyle(name)`, `setTemporalAntiAliasing(on)` (over the scene's and its style's; empty: theirs), `setRenderScale(scale)` (the 3D scene's share of the window's resolution, each way: [render scale](../rendering/backends/index.md#render-scale)) |
| `decals()` | the scene's `DecalModule` | `available()` | `add(mark)` (a `DecalSpawn`, flat or [projected](../../core/particles/decals/index.md#projected-marks)), `setAtlasSize(texels)`, `setStainLayer(settings)` ([laying marks](../../core/particles/decals/index.md#laying-marks-directly)) |
| `particles()` | the scene's `ParticleModule` | `available()` | `burst(effect, at, spawn, ground)` (`effect`: an `AssetRef<ParticleEffectAsset>`, a registered name or `"asset:<id>"`: [particles](../particles/index.md#effect-assets)) |
| `deformation()` | `DeformationSystem` | `map(ground)` (made the first time it's asked for), `offsetAt(ground, point)`, `heightAt(ground, point)`, `save(ground)` | `stamp(ground, center, heading, size, depth, shape)`, `relax(ground, smooth, fade)`, `relax(ground, tiles, corners)`, `clearRegion(ground, polygon)` (or a rectangle), `load(ground, bytes)`, `setSoftness(ground, softness)`, `setContacts(ground, callback)` ([deformation](../rendering/meshes-and-lighting/index.md#deformation)) |
| `meshes()` | the scene's `MeshLibrary` | `find(name)`, `nameOf(mesh)`, `bounds(mesh)`, `positions(mesh)`, `raycast(mesh, world, ray)`, `pickEntity(ray)`, `pickSurface(ray)` (what a ray meets, by the meshes as drawn) | `add(mesh, name)`, `remove(mesh)`, `resolve(name)`, `setMaterial(name, material)` |
| `cameras()` | `CameraSystem` (`active()`), `RenderSystem` (the rest) | `active()` (the active camera entity), `rendered()` (the camera as last drawn), `screenRay(pixel)`, `worldToScreen(point)` (the pixel a point shows at) | `shake(camera, strength, duration, decay)` (a following camera; with no camera, the active one) |
| `debugDraw()` | the frame's `DebugLines` | `enabled()` | `line`, `box`, `circle`, `sphere`, `capsule`, `forceColliders(on)`; `DebugDraw::pack(colour)` |
| `prefabs()` | `PrefabSystem` | | `spawn(prefab, transform, parent)` (`prefab`: an `sfs::PrefabRef` or `"asset:<id>"`), `despawn(root)` |
| `animation()` | `AnimationSystem` | `clips(animator)`, `clipNames(animator)`, `length(animator, clip)` (a clip, or a controller's state in any layer), `inState(animator, state)` (in any [layer](../animation/index.md#animator-controllers)), `getFloat(animator, parameter)` | `setFloat`, `setBool`, `trigger` (a controller's parameters, by `sfs::animationName`), `play(animator, clip, fade)` (the base layer), `restart(animator)` |
| `assets()` | the scriptable object catalogue (process-wide); the scene's `AssetStore` | `all<T>()` (every asset of a [scriptable object](../../editor/scripting/index.md#every-asset-of-a-type) type, a cached view), `find<T>(name)` | `requestModel(id, &model)` (loaded, loading or failed) |
| `jobs()` | the scene's `JobSystem` | | `submit(job)` (a [background job](../jobs/index.md) on a worker thread; its `AsyncResult` is polled with `ready()`, then `get()` or `take()`) |
| `audio()` | `AudioSystem`; the process's mixer | `available()`, `playing(voice)`, `volume(bus)` | `play(clip, volume)`, `playAt(clip, position, volume, minDistance, maxDistance)`, `stop(voice)`, `playMusic(clip, fade, loop)`, `stopMusic(fade)`, `preload(clip)`, `setVolume(bus, volume)` ([audio](../audio/index.md)) |
| `saves()` | the game's saves folder (process-wide; set by the host) | `available()`, `exists(name)`, `folder()` | `save(name, data)`, `load(name, data)`, `remove(name)` ([saves](../saves/index.md)) |
| `time()` | the scene's step clock | `gameTime()` (seconds of game time played, as the current step ends), `realTime()` (seconds of frames run, unscaled), `frame()` (frames begun), `step()` (steps begun: every step of every frame counts, so it names a step where game time can't; key what's kept for some steps on it), `timeScale()`, `paused()` (whether the game is paused: the engine's animations and particles stand still, each system decides what a pause stops for it), `pace()` (game seconds a real second, eased; exact under fixed frames), `realNow()` (the wall clock, or under fixed frames the start plus `realTime()`, so a deadline in real time holds the same in every run) | |

What the engine keeps on a component is written there, not called:

- an agent's hitch, speed cap and whether it's an agent now are
  `NavAgentComponent::hitch`, `speedCap` and `active`
  ([navigation](../navigation/index.md));
- an animator's steady state is its `AnimatorComponent` (`playing`, `time`,
  `speed`; [animation](../animation/index.md)); a one-off cross-fade or
  restart is `animation().play()` or `restart()`;
- a camera feed's picture is `CameraFeedComponent::picture`, made each frame
  before the objects run.

### Time

`time()` reads the scene's clock: always there, with no engine part behind it to
be missing (an object not yet in a scene reads a clock that hasn't started).
Use it for anything measured in time, rather than the wall clock: a run on
[fixed frames](../headless/index.md) then plays the same every time. To time
how long something took, for a log line, use `sfs::Stopwatch`. sfs-lsp's
[`wall-clock`](../../editor/sfs-lsp/index.md#facilities) lint flags a game's
reads of the wall clock.

```cpp
void Spawner::update(double deltaTime)
{
  if (time().gameTime() < m_nextSpawn)
    return;

  m_nextSpawn = time().gameTime() + m_interval;
  spawnOne();
}
```

`step()` names the step under way. Something kept for a while, such as a
cache a system fills and reads again later, is kept for a number of steps,
not game seconds: two steps of a long game may share a game time's float, but
never a step count.

```cpp
if (m_cache.step + m_keepSteps < time().step())
  m_cache = {};
```

`pace()` turns game time into real time, for work done off the game's clock:
a background job due before an agent reaches the end of its way is due in
`secondsLeft / time().pace()` real seconds. A planning job needn't: its
deadline takes the game seconds themselves,
`nav::PlanScheduler::Deadline::in(secondsLeft)`, and the scheduler turns them
into real time.

## Who may use them

- **Systems**: all of them, in `create()`, `update()`, `lateUpdate()`, the
  hooks and their event handlers.
- **Services**: the same, in their handlers: a raycast, a path order, a prefab
  copy. A facility hands out answers, never lists of entities. A service may
  read an entity a facility query gives (a raycast's hit) and what it leads to
  (its parent, its parts), but it changes only the entities its events hand
  it (and those it makes itself). A service has no update, so a
  debug line it draws shows for one frame: drawing every frame is a System's
  job.

- **Game objects** (UI layers included): the same, as their scene's.
- **Scenes**: the same, public: a scene's own code (its `onInit()`, its
  `onUpdate()`) and the host that runs it.
- **Utils** take what they need as a parameter: a facility by value
  (`sfs::facility::Navigation navigation`), or what it handed out (a
  snapshot, a module), never a registry or a scene to get it from.

An answer about an entity the code reached is read-only, an `sfs::EntityView`
([relationships](../../core/relationships/index.md#what-a-lookup-gives-entityview)):
a raycast's hit (`RaycastHit3D::entity`), a mesh pick's (`PickHit::entity`
and `part`), the active camera (`cameras().active()`), the entities an
overlap finds (`physics().overlap(shape, at, rotation, out)`),
and a navigation event's other agent (`nav::AgentEvent::other`). The facilities' questions
about an entity (`velocity(e)`, `hasBody(e)`, `pose(agent)`, `speed(agent)`,
`state(agent)`, `clips(animator)`, ...) take a view, so they answer for a
reached entity too, and their orders (`addForce`, `addImpulse`,
`requestGoal`, `cancel`, `play`, ...) take an `sfs::Entity`, so a service
gives them only to the entities it was handed. A system that means to order a
reached entity takes its handle from the registry, `registry->getEntity(view)`
(a game object from its scene, `scene().getEntity(view)`).

```cpp
// A util: what it needs comes in.
bool clearAhead(sfs::facility::Physics3D physics, const sfs::Ray& ray, float reach)
{
  return !physics.raycast(ray, reach);
}
```

## Lifetime and threads

A facility is a value handle (a pointer or two), made where it's asked for at
the cost of one lookup in a fixed table: get it where it's used.

- **Valid for the step that got it.** Like a `string_view`, keep it in no
  member: the `keeps-facility` lint flags a facility field in a system,
  service, game object, scene or component. A plain struct a util takes,
  holding facilities for one call, is fine.
- **The scene's thread only**: system updates, service handlers, object
  callbacks. A worker gets what a facility hands out to share, which is
  immutable and ref-counted: `navigation().world()` (its costmap snapshot,
  `nav::CostmapSnapshot`), `navigation().scheduler()`,
  `navigation().laneGraph(name)`. A job copies those, never the facility.
  Debug drawing is scene-thread only.
- **Some answers point into the engine and are valid for this step only**:
  `navigation().path(agent)`, `navigation().spec(agent)`,
  `navigation().settings()`,
  `graphics().module<T>()`, `graphics().stats()`, `meshes().bounds(mesh)`,
  `meshes().positions(mesh)`, `cameras().rendered()`. Compare or read them
  now, never keep them. Anything that may outlive the step is a `shared_ptr`.
- **Take it once before a loop.** Getting a facility is cheap, but not free (a
  lookup each time): in a loop over many entities, take it into a local first,
  `const sfs::facility::Physics3D world = physics();`.

```cpp
void update(double) override
{
  // A job gets the costmap and the scheduler, never the facilities.
  std::shared_ptr<const sfs::nav::CostmapSnapshot> map = navigation().world().map;
  std::shared_ptr<sfs::nav::PlanScheduler> scheduler = navigation().scheduler();

  if (scheduler && map)
    m_job = scheduler->submitOne(owner, "fit check", deadline,
        [map](const std::atomic<bool>&) { return std::any(fits(*map)); });
}
```

## When the engine part isn't there

A scene may leave an engine part out (no physics, no navigation; a tool or a
test with no renderer). Its facility is then absent:

- its queries give empty answers: `nullopt`, a null pointer, `false`, an
  invalid entity, zero, or the default settings;
- its commands do nothing;
- the first use logs one warning naming the missing part (`physics() used
  where there's no PhysicsSystem3D`), once per process (in the editor, once a
  session, whichever Play first hits it);
- `available()` tells code that does something else without it:

```cpp
if (!navigation().available())
  return; // a scene without agents
```

Systems are made in the order the scene lists them, so in your `create()` an
engine system listed after yours isn't there yet, and its facility is absent:
a command given then is dropped. Set up through it in your first update
instead, behind `available()`.

`debugDraw()` is different: it's off, and silent, whenever debug features are
off (a release export, where its calls compile away) or the scene doesn't
render. `enabled()` says whether it draws, so code can skip working out what
it would draw.

## Reference

- `engine/runtime/facilities/`: `physics3D.h`, `navigation.h`, `graphics.h`,
  `meshes.h`, `cameras.h`, `debugDraw.h`, `prefabs.h`, `animation.h`,
  `assets.h`, `time.h`.
- [Headless and fixed-frame runs](../headless/index.md): what `time()` gives
  when a game runs on fixed frames.
- `engine/core/ecs/facilityAccess.h`: the accessors' declarations.
- The lints: `system-lookup` and `keeps-facility`
  ([sfs-lsp](../../editor/sfs-lsp/index.md#facilities)).
