# Which API for which job

Look up what you're trying to do, and use what the row names. Each row links to
the page that explains it. SFS already ships most of what a game reaches for:
before writing a helper that searches, scans or keeps a list, check here.

Include each header you use, as named in the rows (`<engine/...>`), rather
than an umbrella header.

## Where data lives

| You want | Use | Header |
| --- | --- | --- |
| Data about one entity (its health, speed, what it's doing) | A component: a plain struct, no logic. Fields the editor shouldn't show are `[[sfs::hide]]`; what the thing always has is a nested `[[sfs::reflect]]` struct. [ECS](../core/ecs/index.md) | your own header |
| Data about the scene, not any one entity (a clock, the weather, a run's score) | Scene data: a struct marked `[[sfs::scene_data]]`, which every scene holds one of (at its defaults unless the scene sets it), written by one owner with `registry->requireSceneData<T>()`, read by everyone else with `requireSceneData<const T>()`. [ECS](../core/ecs/index.md) | `<engine/core/ecs/sceneData.h>` |
| Data shared by many entities (a model's specs, a weapon type) | A ScriptableObject asset (`struct WeaponSpec : sfs::ScriptableObject`), held with `sfs::AssetRef<T>`, lists with `sfs::AssetRefList<T>`; found by name with `assets().find<T>("name")`, all of a type with `assets().all<T>()`. [Game scripts](../editor/scripting/index.md) | `<engine/core/assets/scriptableObject.h>` |
| Something to spawn later (a bullet, a car, a gib) | An `sfs::PrefabRef` field, spawned with `prefabs().spawn(ref, transform, parent)` and removed with `prefabs().despawn(root)`. [Prefab system](../runtime/systems/prefab-system/index.md) | `<engine/core/assets/prefabRef.h>`, `<engine/runtime/facilities/prefabs.h>` |
| Something gone after a while (a shell, a gib, a corpse) | An `sfs::LifespanComponent` (`seconds`), added as it's spawned or put on its prefab: it's destroyed with everything below it when its time runs out. Never an age field and a countdown of your own. [Lifespans](../runtime/systems/index.md#lifespans) | `<engine/core/components/lifespanComponent.h>` |

## Linking entities

| You want | Use | Header |
| --- | --- | --- |
| A link read from both sides, or one that must end when its target goes (a rider and its mount, a limb and its body, a member and its team) | A relationship: `struct [[sfs::relationship]] PartOf { ... };`, `part.addRelation<PartOf>(body)`, read with `part.relation<PartOf>()` (its target) and `body.relations<PartOf>()` (its sources). Never an entity field you scan for the other side. [Relationships](../core/relationships/index.md) | `<engine/core/ecs/entity.h>` |
| A model's own part, set once (its muzzle, its ragdoll node) | A plain `sfs::Entity` field on the component, set when the part is found or spawned. Not a search each time you need it. [ECS](../core/ecs/index.md) | `<engine/core/ecs/entity.h>` |
| Parent and children (what moves with what) | The hierarchy: `hierarchy::setParent`, `setParentKeepWorld`, `parentOf`, `rootOf`, `childrenOf`, `findChild<T>`, `findDescendant<T>`, `findAncestor<T>` (what a struck bone or collider belongs to), `descendants`, `worldPosition`. [Parents & children](../core/hierarchy/index.md) | `<engine/core/hierarchy/hierarchy.h>` |

To get from an entity to something linked to it, follow the link: a
relationship, an entity field, or the hierarchy. What a part belongs to (the
enemy a hit bone is part of) is `findAncestor<Enemy>(bone)`, and a part below
an entity is `findDescendant<Tag>(entity)`: never a hand-written loop over
`parentOf` or the children. A loop comparing an array's entries, or every
row's field, with an entity you hold means a link is missing: make it a
relationship. sfs-lsp reports those (`ancestor-search`, `descendant-search`,
`reverse-scan`).

## Finding entities

| You want | Use | Header |
| --- | --- | --- |
| The entities your system works on | `registerComponent<T>()` in `create()`, then `getEntities<Ts...>()` in `update()`. [ECS](../core/ecs/index.md) | `<engine/core/ecs/system.h>` |
| Some other kind of entity | `registry->query<Ts...>()` (scripts: `scene().query<Ts...>()`): cached, kept current, shared. [ECS](../core/ecs/index.md) | `<engine/core/ecs/query.h>` |
| Only entities that have a component you don't read | `sfs::With<T>` in the query (it binds nothing); without one, `sfs::Excluding<T>`; one of several, `sfs::Any<A, B>`. Loop over `.components()` when you don't use the entity. | `<engine/core/ecs/query.h>` |
| To set up or release something as entities join or leave | `onEntityAdded` / `onEntityRemoved` on a system, or `observe<Ts...>(added, removed)` for another kind. Never a list of your own. [ECS](../core/ecs/index.md) | `<engine/core/ecs/system.h>` |

## Systems talking to each other

| You want | Use | Header |
| --- | --- | --- |
| To say something happened | News: a struct marked `[[sfs::event_news]]` (named `...Event`), or `[[sfs::event_entity_news]]` when it's about one entity; `send(E{...})`. [Events](../core/events/index.md) | `<engine/core/events/events.h>` |
| To hear it | `events().on<E>(this, &MySystem::onE)` in `create()`. | `<engine/core/events/events.h>` |
| To ask for something and get an answer | A request (`[[sfs::event_request(...)]]`, `...Request`) sent through an `sfs::EventRequester` member, answered by `...Response`s only it gets. [Events](../core/events/index.md) | `<engine/core/events/eventConsumer.h>` |
| Logic that only runs when an event brings it work | A Service (`sfs::Service`): no update, no queries; it works on what its events hand it. [Services](../core/services/index.md) | `<engine/core/ecs/service.h>` |
| Work too slow for one frame | A background job: `jobs().submit(job)`. [Background jobs](../runtime/jobs/index.md) | `<engine/runtime/facilities/jobs.h>` |

Never a flag or request field on a component, a `getSystem` call or a callback
to tell another system something.

## Asking the world

All through the engine's facilities, called directly
([facilities](../runtime/facilities/index.md)).

| You want | Use | Header |
| --- | --- | --- |
| What a line hits | `physics().raycast(ray, max)`; everything along it, `raycastAll`. | `<engine/runtime/facilities/physics3D.h>` |
| What's in a space | `physics().overlap(shape, position, rotation, out, filter)`, or just whether anything is: `overlaps(...)`. | `<engine/runtime/facilities/physics3D.h>` |
| A body's velocity, or to push it | `physics().velocity(e)`; `addForce`, `addImpulse`, `addImpulseAt` (at a point: it spins too); or set the rigid body's `velocity`. Cap its speed with the rigid body's `maxSpeed`, never by clamping its velocity yourself. [3D physics](../runtime/physics-3d/index.md) | `<engine/runtime/facilities/physics3D.h>` |
| Moving a character that walks (player, NPC, enemy) | A `CharacterController3DComponent` with a `CapsuleCollider3DComponent`: write its `velocity` each update; a jump or a throw is `physics().launch(e, velocity)`. It steps up kerbs, won't climb what's too steep, and crowds can't lift it. Never a rigid capsule steered by hand, unless it should be pushed about. [Characters](../runtime/physics-3d/index.md#characters) | `<engine/core/components/characterController3DComponent.h>` |
| A blast's push | `physics().addExplosionImpulse(e, strength, centre, radius, upwards)` on each body an `overlap` finds. Never a falloff and direction of your own. [Pushes at a point, and blasts](../runtime/physics-3d/index.md#pushes-at-a-point-and-blasts) | `<engine/runtime/facilities/physics3D.h>` |
| Whether a body has come to rest | `physics().sleeping(e)` (fully at rest, with all it touches); for "slow enough to look settled", its `velocity(e)` against a threshold of your own. [Sleeping](../runtime/physics-3d/index.md#sleeping) | `<engine/runtime/facilities/physics3D.h>` |
| When bodies touch (impact damage, a trigger zone) | A system: tick the rigid body's `sendsContacts` (triggers always send), consume `sfs::ContactBegunEvent` / `ContactEndedEvent` / `ContactDeepenedEvent` about it, and find what the body belongs to with `findAncestor`. A game object: `onCollisionEnter` / `onTriggerEnter`. Never poll overlaps each frame for contact. [Contact events](../runtime/physics-3d/index.md#contact-events) | `<engine/runtime/systems/contactEvents3D.h>` |
| What's solid in an area (for AI, a placement, an outline) | `navigation().shapes(rect)`: the obstacle shapes the agents plan round, each with its entity, part and height band, from the navigation costmap built from the collider components (no physics needed). Whether an agent fits at a pose: `navigation().standsClear(agent, pose, ask)` (what it touches: `standHit`). Never a 2D outline of your own. [What's solid](../runtime/navigation/index.md#whats-solid-the-costmap) | `<engine/runtime/facilities/navigation.h>` |
| Whether a vehicle's own way is clear | `navigation().touchesAlong(agent, from, hitch, segments)`; on a worker, `nav::vehicle::touchesAlong(request, ...)` with the request's `map` and `overlay` from `navigation().worldFor(agent)`, or one kept `nav::vehicle::RigCheck` for a check every frame. Never a collision test of your own. [The one check](../runtime/navigation/index.md#the-one-check) | `<engine/runtime/facilities/navigation.h>`, `<engine/runtime/navigation/vehicle/rig.h>` |
| Gravity (for motion derived from weight) | `requireSceneData<const sfs::Gravity>()` (`acceleration`); set it with `physics().setGravity()`. Never a 9.81 of your own. [Scene data](../core/ecs/index.md#scene-data) | `<engine/core/sceneData/gravity.h>` |
| What's under the mouse | `cameras().screenRay(pixel)`, then a raycast; or `meshes().pickEntity(ray)`. | `<engine/runtime/facilities/cameras.h>` |
| Time | `update(deltaTime)`'s step; `time().gameTime()`, `realTime()`, `paused()`. | `<engine/runtime/facilities/time.h>` |

## Doing things

| You want | Use | Header |
| --- | --- | --- |
| Sound | `audio().play(clip, volume)`, `playAt(clip, position, ...)`, `playMusic`. [Audio](../runtime/audio/index.md) | `<engine/runtime/facilities/audio.h>` |
| Camera shake | `cameras().shake(strength, duration, decay)`. | `<engine/runtime/facilities/cameras.h>` |
| Particles | A `ParticleEffectAsset` (an `AssetRef<sfs::ParticleEffectAsset>` field), burst with `particles().burst(effect, at, spawn)`, or followed by an entity's `ParticleEmitterComponent` (`asset`). Never `graphics().module<sfs::ParticleModule>()` in game code. [Particles in your game](../runtime/particles/index.md#effect-assets) | `<engine/runtime/facilities/particles.h>`, `<engine/core/particles/particleEffectAsset.h>` |
| Decals (marks on surfaces) | Marks from a particle effect's `DecalSpec`, or laid with `decals().add(mark)` (a `DecalSpawn`); in 3D, projected onto walls, cars and bodies (its `depth`, `facing`, and `follow` to move with an entity), or placed in a scene as a `DecalProjectorComponent`. Never `graphics().module<sfs::DecalModule>()` in game code. [Laying marks](../core/particles/decals/index.md#laying-marks-directly) | `<engine/runtime/facilities/decals.h>` |
| Animation | An `AnimatorComponent`; `animation().play(animator, clip, fade)`. [Skeletal animation](../runtime/animation/index.md) | `<engine/runtime/facilities/animation.h>` |
| Picking clips from gameplay (state machines, blend spaces) | An `AnimatorController` asset on `AnimatorComponent::controller`; set its parameters with `animation().setFloat/setBool/trigger(animator, sfs::animationName("speed"), ...)`, ask `inState()`. Two things at once (attacking while walking) is a controller layer over the joints it moves (`AnimatorController::layers`), never a second animator or a pose blended by hand. Never pick clips by writing `clip` each frame. [Animator controllers](../runtime/animation/index.md#animator-controllers) | `<engine/runtime/facilities/animation.h>`, `<engine/core/animation/animatorController.h>` |
| When a clip reaches a moment (a footstep, a hit landing) | A marker in the model's `.meta`; read `sfs::AnimationMarkerEvent` about the animator. Never time clips by hand with `length()`. [Clip markers](../runtime/animation/index.md#clip-markers) | `<engine/runtime/animation/animationMarkerEvent.h>` |
| Player input | A GameObject's `onProcessInput(input)`: `input.keyboard().keyHeld(sfs::Key::W)`, `input.gamepad().leftStick()`. [Input](../runtime/input/index.md) | `<engine/runtime/input/input.h>` |
| On-screen UI | `sfs::ui` views from a layer's `body`. [Game UI](../runtime/ui/index.md) | `<engine/runtime/ui/ui.h>` |
| Saving | `saves().save(name, data)`, `load(name, data)`. [Saves](../runtime/saves/index.md) | `<engine/runtime/facilities/saves.h>` |
| Debug lines and shapes | `debugDraw().line(...)`, `box`, `sphere`: shown in the editor and dev builds only. [Debug drawing](../runtime/rendering/debug-drawing/index.md) | `<engine/runtime/facilities/debugDraw.h>` |
| Angles and headings | `sfs::math::deltaAngle`, `moveTowardsAngle`, `headingOf(dir)`, `directionOf(heading)`, `yawRotation`, `yawOf`, `wrapAngle`. Never `atan2`/`cos`/`sin` by hand. [Game math](../core/math/index.md) | `<engine/core/math/angles.h>` |
| Easing a value over time | `sfs::math::moveTowards` (steady rate), `damp(current, target, rate, dt)` (smooth, frame-rate independent: drag, cameras), `inverseLerp`, `remap`. | `<engine/core/math/approach.h>` |
| A direction that may be zero | `sfs::math::normalizeOr(v, fallback)`; `leftOf(v)`. | `<engine/core/math/vectors.h>` |
| Random numbers and points | An `sfs::random::Stream` the system keeps, made in `create()` with `Stream::named("spawns")`, and `sfs::math::randomRange`, `randomChance`, `randomIndex`, `randomWeighted` (each item as likely as its weight; `weightedIndex` for a draw from a hash), `randomAngle`, `randomInCircle`, `randomInRing`, `randomOnSphere`. Never `std::uniform_real_distribution`, `g() % n` or a generator seeded from `sfs::random::next()`. | `<engine/core/math/randomDraws.h>`, `<engine/core/util/random.h>` |
| To report bad data | `LOG_ERROR` / `LOG_WARN`, then carry on with a safe fallback. Never throw or abort. | `<engine/core/logger/logger.h>` |

## Before you finish

Run `sfs-lsp --check` on what you wrote ([sfs-lsp](../editor/sfs-lsp/index.md)).
It knows the patterns above, and its fixes apply many of them for you
(`sfs-lsp --fix RULE PATH`).
