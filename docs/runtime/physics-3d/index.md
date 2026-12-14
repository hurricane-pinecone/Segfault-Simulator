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

- **Dynamic bodies** move by physics. Set how fast one moves by writing its
  `RigidBody3DComponent::velocity` (and `angularVelocity` for its spin), as
  Unity's `Rigidbody.velocity` or Godot's `linear_velocity`; push it with
  `physics().addImpulse(entity, impulse)` (a sudden push, e.g. a jump),
  `addImpulseAt` (a push at a point, which spins it), `addExplosionImpulse`
  (a blast's) or `addForce` (a steady push; call it every frame). Setting the transform
  teleports the body.
- **Kinematic and static bodies** move by their transform. A kinematic body
  moved this way sweeps through the world, pushing what's in its way.

### Velocity

`velocity` and `angularVelocity` are what code asks the body to move at. A
value written is given to the body at the next physics update, and physics
moves it from there: gravity, collisions and damping change its speed. They
aren't written back, so they keep what code last wrote; `physics().velocity(e)`
and `angularVelocity(e)` read what the body is doing now.

```cpp
// A character: what it's asked to do, every update.
body->velocity = glm::vec3(move * speed, physics().velocity(player).z);

// Something thrown: given its speed as it's spawned, it flies from the start.
sfs::Entity rock = prefabs().spawn(rockPrefab, at);
rock.getComponent<sfs::RigidBody3DComponent>()->velocity = throwVelocity;
```

A new body takes its component's velocities as it's made, so a body spawned
with a speed is already moving in its first update. After that, a value is
given to the body when it differs from what was last given: writing the same
value again doesn't set the body back to it after a collision has slowed it.
Velocities are ignored on kinematic bodies, and angular velocity on one with
`lockRotation`.

A dynamic body can be a child. Physics works in world space and writes the
result back relative to the parent.

### Pushes at a point, and blasts

`physics().addImpulseAt(entity, impulse, point)` pushes a body at a point in
the world, as Unity's `AddForceAtPosition` (with an impulse) and Godot's
`apply_impulse(impulse, offset)`: off its centre of mass it spins as well as
moves, so a shot to a crate's corner turns it.

`physics().addExplosionImpulse(entity, strength, centre, radius, upwards)` is
a blast's push, as Unity's `AddExplosionForce`: out from `centre` through the
body's centre of mass, `strength` (mass times velocity change) at the middle
falling evenly to none at `radius`. `upwards` moves the push's origin that far
below the centre, so the blast lifts what it throws. It pushes one body: find
the bodies in reach with an [overlap query](#overlap-queries).

```cpp
const sfs::CollisionShape3D ball{
    sfs::CollisionShape3D::Kind::Sphere, glm::vec3(radius), glm::vec3(0.0f)};
const std::size_t near = physics().overlap(
    ball, at, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), m_near,
    {.staticBodies = false, .kinematicBodies = false});

for (std::size_t i = 0; i < near; ++i)
{
  const sfs::Entity body = registry->getEntity(m_near[i]);
  physics().addExplosionImpulse(body, 40.0f, at, radius, 1.0f);
}
```

### Speed limit

`RigidBody3DComponent::maxSpeed` (m/s, default 500) is the fastest physics
lets a dynamic body go, as Unity's `maxLinearVelocity`: a limb thrown hard,
or something falling a long way, never goes faster. A speed written to
`velocity` past it is cut to it at the next step.

### Sleeping

A dynamic body that's been still for half a second falls asleep: physics
stops moving it until something touches or pushes it (a collision, an
impulse, a new velocity, a move of its transform). `physics().sleeping(e)`
tells, as Unity's `Rigidbody.IsSleeping()`: whether something has come fully
to rest (a crate that's landed, a body that's stopped tumbling). It's false
while the body moves, and for anything that isn't a dynamic body.

Bodies sleep together: a body falls asleep only once everything touching it
(and everything touching those) is still too, so a ragdoll's bones sleep
together, and a body in a pile that's still settling stays awake. For a
game's own "nearly still" (freezing a ragdoll once it's slow enough to look
settled), check its speed, `physics().velocity(e)`, against your own
threshold: that's a choice of feel, and it comes sooner than sleep.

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

A begun contact also has `relativeVelocity`: how fast `b` was moving against
`a` where they first touched, in metres a second (Unity's
`Collision.relativeVelocity`); zero for triggers and for ended or deepened
contacts. Its length is how hard they hit, for impact damage or a crash
sound. A game object's `Collision3D` carries it too, seen from its own side:

```cpp
for (const sfs::Contact3D& c : report.begun)
  if (glm::length(c.relativeVelocity) > 6.0f)
    LOG_INFO("a hard knock");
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

`raycastAll` returns every solid body along the ray instead, as Unity's
`Physics.RaycastAll` or Unreal's multi-line trace would: each body once, where
the ray first meets it, nearest first, into a buffer the caller owns (only the
nearest that fit are written):

```cpp
// A bullet that goes through two bodies and stops in the third.
std::array<sfs::RaycastHit3D, 3> hits;
const std::size_t count = physics().raycastAll(ray, hits, range);
for (std::size_t i = 0; i < count; ++i)
  damage(hits[i].entity, i == 0 ? 1.0f : 0.5f);
```

It allocates nothing once a thread's first casts have run.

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

## Layers

Each collider has a `layer` (0 to 31), and a body is on its colliders'
lowest. Queries filter by layer (`OverlapFilter3D::layers`). Which layers
collide is the scene's `PhysicsLayers3D`, Unity's layer collision matrix: by
default every layer meets every other; `ignoreLayerCollision` lets two pass
through each other, both ways, and `layersCollide` asks.

```cpp
// Ragdoll bones (layer 1) pass through living characters (layer 2), but
// still land on the ground (layer 0).
auto& layers = scene.addSceneData<sfs::PhysicsLayers3D>();
sfs::ignoreLayerCollision(layers, 1, 2);
```

The system reads it each update, so a change takes effect at the next step.

## Joints and ragdolls

A `CharacterJoint3DComponent` holds one body to another at a pivot and lets it
turn there only so far, as a shoulder, a hip or a neck does (Unity's
`CharacterJoint`). It's a [relationship](../../core/relationships/index.md):
the bone is its source, the body it hangs from its target.

```cpp
sfs::CharacterJoint3DComponent shoulder;
shoulder.twistAxis = {0.0f, 0.0f, -1.0f}; // the arm hangs down from its origin
shoulder.bendLimit = 80.0f;               // swings forward and back
shoulder.sideLimit = 40.0f;               // and out to the side
arm.addRelation<sfs::CharacterJoint3DComponent>(torso, shoulder);
```

| Field | Means |
| --- | --- |
| `anchor` | The pivot, in the bone's own space (0: its origin, a model node's joint) |
| `twistAxis` | The axis along the bone, in its own space: it turns about it between `twistMin` and `twistMax` degrees |
| `bendAxis` | An axis across the bone: it swings about it up to `bendLimit` degrees either way |
| `sideLimit` | How far it swings about the third axis, at right angles to both, either way |
| `friction` | Torque it turns against, in newton metres: a stiffer, slower limb |

Both entities need bodies; the target's may be static, to hang a body from the
world. While either has none the joint waits, and it goes with its target: a
bone whose parent is shot off falls free. The limits are measured from the
bone at rest under its parent (its `RestPoseComponent`, which an animated
model's nodes have) when the target is its parent, and from where it is when
the joint is made otherwise.

A `RagdollComponent` turns the bodies below its entity into a ragdoll: each
descendant with a collider and a dynamic `RigidBody3DComponent` is a bone.
Put it on a model's root, beside its `AnimatorComponent`, and give each node
that should flop a collider, a rigid body and a joint to the node it hangs
from (all authored in the prefab, like any collider).

| `simulating` | Its bones |
| --- | --- |
| off (the default: alive) | Have no physics bodies at all. The animator poses them, and they cost physics nothing. |
| on (killed, or knocked flat) | Get their bodies and joints at the next update, where the animation left them. The animator stops playing and posing them, and physics moves them from there. Turn it off again and they go back to the animator, which blends from where they lie into its clip over `blendTime` seconds (0.3 by default). |

```cpp
// The character dies: it goes limp, thrown back by the shot.
model.getComponent<sfs::RagdollComponent>()->simulating = true;
character.removeComponent<sfs::RigidBody3DComponent>();       // its capsule
character.removeComponent<sfs::CapsuleCollider3DComponent>();
hitBone.getComponent<sfs::RigidBody3DComponent>()->velocity = shot * 4.0f;
```

Each bone starts at the speed of the nearest moving body at or above the
ragdoll (the character's own, as it falls) plus its own rigid body's
`velocity`, so a running character tumbles on and a shot bone is thrown. The
bones of one ragdoll never collide with each other, nor with a body on the
ragdoll's own entity. A character's capsule above it is another body: take it
away as the character goes limp, as above.

A ragdoll needn't mean death. To knock a character down and have it get
back up, as Unreal's get-up from ragdoll does: turn it on (its capsule set
aside, a trigger and kinematic, so it neither blocks nor moves), and once it
has come to rest turn it off again, move the character's root to where the
body lies (under its hips, facing along it), and play a get-up clip. The
animator blends from where the limbs lay, in the world, so moving the root
first doesn't make the body jump:

```cpp
ragdoll->simulating = false;
character.getComponent<sfs::TransformComponent>()->position = hipsOnGround;
animator->clip = faceDown ? "getUpFront" : "getUpBack";
```

A body that has come to rest needn't stay in the simulation. Set `keepPose`
and turn `simulating` off: the bones lose their bodies but stay where they
lie, the animator leaving them be, so a field of corpses costs physics
nothing. Turn `simulating` on again (with `keepPose` off) to throw one:

```cpp
// The corpse has settled: frozen as it fell.
ragdoll->keepPose = true;
ragdoll->simulating = false;
```

Bones hang from each other, so the system writes a parent's pose back before
its children's. Sleeping ragdolls (lying still) cost nothing to step; a
ragdoll that isn't simulating costs one compare an update.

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
   Before that it gives the bones of ragdolls turned on their bodies (and
   takes them from those turned off), and after it makes the constraints of
   joints whose bodies have both come.
3. Writes dynamic bodies' new positions into their transforms, parents first.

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
