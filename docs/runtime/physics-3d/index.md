# 3D physics

3D games get rigid-body physics from `PhysicsSystem3D`, built on
[Jolt Physics](https://github.com/jrouwe/JoltPhysics). As in Unity, it keeps
its 3D suffix (`RigidBody3DComponent`, `BoxCollider3DComponent`...) to tell it
from a 2D game's physics (`PhysicsSystem2D`, `RigidBody2DComponent`,
`BoxCollider2D`; see [Runtime systems](../systems/index.md#2d-physics)).

## Turning it on

Physics is optional, per scene, so a scene that doesn't need it pays nothing for
it. A scene that wants it lists `PhysicsSystem3D` among its systems, the same
list its game systems go in:

- **In the editor:** Scene Settings → Systems → **Add System** → *Engine:*
  PhysicsSystem3D.
- **In the scene file:** `"systems": ["PhysicsSystem3D", ...]`.

Like a game system, it's created when the scene plays, and only then: in the
editor it doesn't exist while you edit.

Game code uses it through its [facility](../facilities/index.md), `physics()`,
on every system, service, game object and scene: raycasts, overlaps,
snapshots, a body's motion and pushes. In a scene without physics the facility's commands do
nothing and its queries give empty answers, with one warning a run; code that
does something else then asks `physics().available()`.

The collider and rigid body components are plain data, so a game can also leave
`PhysicsSystem3D` out and write its own System that reads them.

## Bodies from components

An entity with a `TransformComponent` and at least one collider is a physics
body:

| Components | Body |
| --- | --- |
| A collider | **Static**: other bodies hit it, but it never moves (ground, walls, buildings) |
| A collider + `RigidBody3DComponent` | **Dynamic**: falls, collides and tumbles. Physics writes its position and rotation into its transform. |
| A collider + `RigidBody3DComponent` with `kinematic` on | **Kinematic**: your code moves its transform, and it pushes dynamic bodies without being pushed back (doors, lifts, a character driven by script) |

Colliders:

| Component | Shape |
| --- | --- |
| `BoxCollider3DComponent` | A box, `size` along the entity's axes |
| `SphereCollider3DComponent` | A sphere of `radius` |
| `CapsuleCollider3DComponent` | An upright capsule (`radius`, total `height` along Z), the usual shape for characters |

Each has an `offset` from the entity's origin, a `trigger` flag (see below)
and a `layer` (0 to 31, 0 by default): which layer a mask-based query such as
[`CollisionWorld3D`](#querying-without-stepping) counts it in. It plays no
part in the simulation itself. Colliders turn and scale with the entity. A
sphere scales by the entity's largest scale axis, so it stays round. An
entity may have one of each kind; they combine into one shape.

`RigidBody3DComponent` fields: `mass` (kg), `kinematic`, `friction`,
`bounciness`, `linearDamping`, `angularDamping`, `gravityScale` (0 floats),
`lockRotation` (never tips over, e.g. a character) and `touchStatic` (a
kinematic body's contacts with static and other kinematic bodies are reported
too; see [Collisions and triggers](#collisions-and-triggers)). A body flattens
[grass](../../editor/index.md#grass) only with a `GrassBenderComponent`
(`fitColliders` sizes it by its colliders).

The world is Z-up, in metres. Gravity defaults to (0, 0, −9.81);
`physics().setGravity()` changes it.

### Fitting colliders to meshes

In the editor, a collider added to an entity starts out fitted to its mesh's
bounds, in the entity's own space (so it turns and scales with it). An entity
with no mesh of its own, such as a group, fits its children's meshes, so one on
a group covers the group. With no meshes at all, it keeps the defaults. Adding
it is one undo step.

**Fit to Mesh** in the collider's inspector refits it, after the model or its
size changes. Tick **Include Children** (shown when the entity has a mesh and
children) to fit around the children's meshes too. A box fits the bounds. A
sphere is centred on them, with a radius of their largest half-size. A capsule
stands upright with the bounds' height. A flat mesh, such as the built-in
plane, gets a 0.1 m thick slab under its surface. A 2D `BoxCollider2D` fits
its sprite the same way (**Fit to Sprite**).

Code can do the same with `sfs::fitColliderToMesh<sfs::BoxCollider3DComponent>(entity, meshes)`
or size a collider to any box with `sfs::fitCollider(collider, bounds)` (in
`engine/runtime/systems/colliderFit.h`).

### Colliders from a model

Name a node (in Blender, an object) in a model with the suffix
**`-collider`**, for example `Boom-collider`. When the model is placed, that
node becomes an entity with a `BoxCollider3DComponent` fitted to its mesh's
bounds, in the node's own space, so it is turned and scaled like the node.
Its mesh isn't drawn. The suffix may be in any case, and Blender's `.001`
numbering on a copy is fine (`Boom-collider.001`).

Because the collider is its own entity in the model's tree, a collider under a
moving part follows that part, for example the folding sections of a crane's
boom. Model one rough box per moving part and parent it to that part.

The colliders come from the file each time the model is placed or the scene
loads, in the editor, in prefabs that contain the model and in exported games.
Re-export the model and its colliders follow. A collider you resize on a placed
copy keeps your size, like any other prefab change. To check them, turn on
[Draw Colliders](../rendering/debug-drawing/index.md#drawing-colliders).

!!! note "Coming from another engine"
    Unreal marks collision meshes with a `UBX_`/`UCX_` prefix, and Godot with
    a `-col` or `-colonly` suffix. SFS uses the suffix `-collider`. It always
    makes a box (not a convex hull) and never draws the mesh, like Godot's
    `-colonly`.

## Moving bodies from code

- **Dynamic bodies** move by physics. Push them with
  `physics().addImpulse(entity, impulse)` (a sudden push, e.g. a jump),
  `addForce` (a steady push; call it every frame) or `setVelocity`.
  Setting the transform teleports the body.
- **Kinematic and static bodies** move by their transform. A kinematic body
  moved this way sweeps through the world, pushing what's in its way.

A dynamic body can be a child. Physics works in world space and writes the
result back relative to the parent.

## Collisions and triggers

A game object hears about its entity's contacts:

```cpp
class Pickup : public sfs::GameObject
{
protected:
  void onTriggerEnter(const sfs::Collision3D& collision) override
  {
    if (collision.other == player)
      scene().destroyBranch(entity());
  }
};
```

| Callback | When |
| --- | --- |
| `onCollisionEnter(collision)` / `onCollisionExit` | It starts or stops touching a solid body |
| `onTriggerEnter(collision)` / `onTriggerExit` | It starts or stops overlapping, where one of the two is a trigger |

`collision.other` is the entity it touched. Each pair reports one enter and one
exit, however many points touch. A collision begins only when the shapes
really touch: two passing within Jolt's speculative contact distance (2 cm),
however long, haven't touched (the navigation planners keep exactly that gap).
`PhysicsSystem3D` tells the game objects
itself, as it updates (before the objects' own `onUpdate`s), when it knows its
scene: a scene that lists it gets one that does. One made in code is told with
`addSystem<sfs::PhysicsSystem3D>(&scene)`.

A **trigger** collider detects bodies passing through instead of blocking them,
like a pickup, a checkpoint or a zone that opens a door. An entity whose
colliders are all triggers is a trigger. A static trigger notices moving
bodies; a kinematic one notices static bodies too.

A solid kinematic body normally hears about dynamic bodies only, not static or
other kinematic ones. Tick **Touch Static** on its `RigidBody3DComponent` for
one that must know what it touches regardless, such as a machine driven by
script.

### Contact reports

A system reads contacts through a **`ContactReportComponent`** (Unity sends a
rigidbody the collisions of its child colliders the same way). Put one on an
entity and it hears the contacts of the colliders on itself and on its
descendants, except those under a nearer `ContactReportComponent`, which
reports its own part of the tree. On a machine's root it hears every part of
the machine touch something:

```cpp
// The system registered Machine and ContactReportComponent.
for (const sfs::ContactReportComponent& report :
     getEntities<sfs::ContactReportComponent>())
{
  for (const sfs::Contact3D& c : report.begun)
    LOG_INFO("%s touched %s", name(c.a).c_str(), name(c.b).c_str());
}
```

`PhysicsSystem3D` clears every report at the start of its update and fills it
with that update's contacts: `begun`, `ended` and `deepened`. In each
`Contact3D`, `a` is the report's own collider (the entity it is on, or a
descendant) and `b` the other body. A contact between two of its own colliders
is reported once; when both sides have reports, each hears it from its own
side. A system that runs before the physics in the scene's list reads the
previous update's contacts.

Each `Contact3D` has a `depth`: how far the shapes overlap, in metres. A begun
contact gives the depth when it began, and an ended one gives the deepest it
reached. `deepened` lists the contacts that went deeper during the last update,
once each, with their deepest depth so far. Use it to tell a graze from a real
hit while the contact lasts:

```cpp
for (const sfs::Contact3D& c : report.deepened)
  if (c.depth > 0.05f)
    LOG_WARN("hit hard");
```

`PhysicsSystem3D::contactsBegun()`, `contactsEnded()` and `contactsDeepened()`
list every contact in the scene, for tools and tests. A game system reads its
own through a report.

## Raycasts

```cpp
const sfs::Ray ray = cameras().screenRay(input.mouse().getPosition());
if (const auto hit = physics().raycast(ray, 200.0f))
  placeBuilding(hit->point, hit->normal);
```

`raycast` returns the nearest solid body the ray hits: its `entity`, the
`point`, the surface `normal` and the `distance`. Triggers are skipped. Raycasts
see the bodies as of the last physics update, so only while the scene plays.

## Overlap queries

What's in the shape's way at a pose, asked of the live bodies, as Unity's
`Physics.OverlapBox` or Godot's `intersect_shape` would:

```cpp
// Is the spot clear for a 4 x 3 m building? Moving things don't block it.
const sfs::CollisionShape3D footprint{sfs::CollisionShape3D::Kind::Box,
                                      {4.0f, 3.0f, 2.5f},
                                      {0.0f, 0.0f, 1.25f}}; // standing on its origin
const sfs::OverlapFilter3D solids{.kinematicBodies = false, .dynamicBodies = false};

if (!physics().overlaps(footprint, spot, sfs::yawRotation(heading), solids))
  placeBuilding(spot, heading);

// Or which entities are there: the caller's buffer, filled up to its size.
std::array<sfs::EntityView, 16> found;
const std::size_t count = physics().overlap(footprint, spot, sfs::yawRotation(heading), found);
for (const sfs::EntityView& entity : std::span(found).first(count))
  highlight(entity);
```

- The shape is one `CollisionShape3D`: a box (full `size`), a sphere (`size.x`
  its radius) or an upright capsule (`size.x` radius, `size.y` total height),
  at its own `offset` and `rotation` within the pose. Shapes are exact (no
  rounded corners), and touching counts.
- `overlap` writes each entity whose body overlaps the shape into `out` once
  (a body with several colliders is one entity), and returns how many it
  wrote. It stops when `out` is full, so a buffer of one answers "anything
  there?" as fast as `overlaps` does. The entities are read-only views, as a
  raycast's hit is.
- `OverlapFilter3D` picks which bodies count. By default every solid one:
    - `staticBodies`, `kinematicBodies`, `dynamicBodies`: which kinds count.
      Leaving out a whole kind skips its half of the search.
    - `triggers`: whether trigger bodies count (off by default). A body that
      mixes triggers with solid colliders is solid.
    - `layers`: a mask, bit *n* for layer *n* (the colliders' `layer`); a body
      counts when any of its colliders is on a layer in it.
    - `ignore`: entities whose bodies never count (the asker's own), a span
      the caller owns.
- It allocates nothing, so it's fine to ask many times a frame, on the
  scene's thread.
- It sees the bodies where the simulation last put them, dynamic ones
  included: a body added this frame counts from the next physics update, and
  a kinematic body may trail its transform by up to one step. Many poses
  tried from worker threads want a snapshot instead (below).

## Querying without stepping

A raycast asks the live simulation, on the main thread. Something that tries
many poses instead, such as a vehicle planner checking thousands of spots for
where a shape would fit, wants its own frozen copy it can query from worker
threads while the game goes on. `physics().snapshot()` makes one, a
`CollisionWorld3D`, from every static body and every kinematic one where it is
right now:

```cpp
const auto world = physics().snapshot(); // every solid body that doesn't move by force

const sfs::CollisionShape3D box{sfs::CollisionShape3D::Kind::Box, size};
const sfs::CollisionWorld3D::Probe probe(std::span(&box, 1)); // built once, tried at many poses

if (!world->overlaps(probe, position, sfs::yawRotation(heading)))
  place(position, heading); // clear
```

- A `CollisionWorld3D` never changes once built, so any number of threads may
  query it at once. It's shared and outlives the physics: hand it to workers,
  never the facility.
- `snapshot(include)` copies only the bodies whose entity `include` accepts (a
  vehicle leaving out its own parts), or every one with no filter given. Each
  body's id is its entity's `Entity::getId()`, and its layer the lowest of its
  (non-trigger) colliders' `layer`.
- `physics().revision()` goes up whenever a body is added, removed or rebuilt,
  or a static one moves. A snapshot stays correct for querying while it
  hasn't changed; take a new one once it has.
- A `Probe` holds the shapes to try, built once (the costly part) and reused
  at however many poses are asked. A shape is a box (full size), a sphere
  (`size.x` its radius) or an upright capsule (`size.x` radius, `size.y` total
  height), each with its own `offset` and `rotation` within the probe.
- `overlaps` asks whether the probe at a pose touches anything; `overlap`
  returns the deepest hit (its `id`, `layer`, `part`, contact `point` and
  `depth`); `overlapAll` lists every body's shape the probe overlaps, each
  once at its deepest, into a list the caller keeps, so a query allocates
  nothing once the list has room; `cast` sweeps it from one pose to another
  in a straight line and returns how far along (0 to 1) it first touches
  something, if it does.
- A hit's `part` is which of the body's shapes it is, its index in
  `Body::shapes`, so a body of many shapes, such as a fence of posts and
  rails, is told apart shape by shape: a check can see which rail it touches
  and how deep.
- They all take a `layers` mask (bit *n* is layer *n*, matching the
  colliders' `layer` field) and a list of entity ids to leave out. Every query
  but `overlapAll` defaults them to every layer and no ids; `overlapAll` takes
  both, before its list.

## How it runs

Each update, before the game objects update, the system:

1. Picks up bodies that were added, removed, or changed (a collider or rigid
   body field, or the entity's scale, which rebuilds the body) and transforms
   moved by code. Each body is checked against what it was made from, which
   costs a compare when nothing changed. The scene is searched for new bodies
   only when an entity gained or lost a collider (see
   `Registry::componentChanges`).
2. Steps the simulation:
    - **With dynamic bodies**, at a fixed 60 steps a second of game time, at
      most 4 per update. After a long hitch it drops the rest rather than
      trying to catch up.
    - **With none** (only static and kinematic bodies: a game that uses
      physics for colliders, queries and contacts), there's nothing to
      simulate, only contacts to find. It steps only when a body moved,
      appeared or went, about 60 times a second of real time, sooner when a
      moving body has gone far. One step covers all the game time since,
      split so that no moving body goes further in one than three quarters of
      its own width along the way, nor 1 m. So it can't pass anything
      unnoticed, however thin, and the cost doesn't grow with the game's
      speed.
3. Writes dynamic bodies' new positions into their transforms.

The system runs each of the scene's game-time steps (see
[Game time](../../core/ecs/index.md#game-time)), so a kinematic body moved by
a system that steps too is tracked along its way. `lastUpdateStats()` tells
how many steps the last update took and whether it searched the scene. With
the [profiler](../profiling/index.md) on, it shows `physics3D/sync`,
`physics3D/step` and `physics3D/contacts` separately.

The engine's prebuilt Jolt package targets AVX2 CPUs, so a desktop game needs
an x86-64 CPU from about 2013 or later. The web build compiles Jolt itself
instead of using that package, so it has no such requirement; it runs
wherever the browser's WebAssembly does.

## In the editor

- Physics is on only in scenes that list it (see
  [Turning it on](#turning-it-on)).
- Nothing simulates while you edit. Press **Play** to see bodies fall, and
  **Stop** to put everything back.
- Add colliders and rigid bodies with **Add Component**. A new collider fits
  its mesh (see [Fitting colliders to meshes](#fitting-colliders-to-meshes)).
- The selection's colliders are drawn in the viewport, green for solid and
  orange for triggers (with **Gizmos** on).
