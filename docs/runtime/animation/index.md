# Skeletal animation

Characters and other rigged models move with skeletal animation: a model's
joints are posed by animation clips, and its skinned meshes deform with them
on the GPU. Make the animations in Blender (or take Mixamo animations through
Blender) and export glTF 2.0 (`.glb`): the armature, the skin weights, and each
action as a named animation (Blender: *Animation > Actions* or *NLA strips*
exported as separate animations).

## What comes in

Importing a `.glb` (see [Meshes, materials & lighting](../rendering/meshes-and-lighting/index.md))
brings, besides its meshes and materials:

- **Skins.** A skinned mesh keeps its skin: its joints (by node name), each
  joint's inverse bind matrix, and each vertex's first four joints and weights
  (`JOINTS_0`/`WEIGHTS_0`, normalised to sum to 1).
- **Clips.** Each glTF animation becomes a clip with its name and length:
  translation, rotation and scale channels on the model's nodes, with linear
  (rotations slerped), step or cubic spline keys. Everything is moved into the
  engine's Z-up axes and the model's import scale, as the meshes are.
- **The joints as entities.** A model is a prefab: its node tree, each node an
  entity. A model with a skin always comes in as that tree (even with one
  mesh), so its joints are entities named as in Blender (`hips`, `arm-left`...).
  Anything parented to a joint follows it as it moves: a tool in a hand, a hat
  on a head.

The model's clips are listed in the Inspector when the model is selected in
the Assets panel. Not supported: morph targets (shape keys) and their weight
channels, more than four influences a vertex (`JOINTS_1`), and skins whose
joints have the same name as other nodes of the model.

## Playing clips: AnimatorComponent

Put an `AnimatorComponent` on the model's root entity (any entity above both
its joints and its skinned meshes). Its fields are what it starts with when
the scene plays:

| Field | |
| --- | --- |
| `clip` | The clip it plays, by name (empty: none, the model as bound); with a controller, the state it's in |
| `speed` | How fast (1 as made, 0 held, negative backwards) |
| `loop` | Whether the clip starts again at its end, or stops there holding its last pose |
| `playing` | Whether its time runs |
| `time` | Where it is, 0 at the clip's start to 1 at its end; kept up to date as it plays, and setting it seeks (start two characters at different times so they don't walk in step) |
| `fade` | How long switching `clip` cross-fades, in seconds |
| `source` | The model asset (`asset:<id>`) whose clips it plays; empty: its skinned meshes' own model. Another model's clips play on this one's joints by name (a shared animation library for characters with the same skeleton) |
| `controller` | An [animator controller](#animator-controllers) asset: the state machine that picks what plays (none: it plays `clip`) |

Game code drives it through the [animation facility](../facilities/index.md),
`animation()`, for one-off orders, taken up at once (`play(entity, clip, fade)`
starts a clip with a cross-fade of its own, `restart(entity)` starts the one
playing again)
and what it knows of the clips (`length(entity, clip)`, `clipNames(entity)`),
and through the component's fields for the steady state (`speed`, `playing`,
`time`). The component's hidden fields (`playback`, `finished`...) are the
system's to keep.

```cpp
sfs::AnimatorComponent* animator = entity.getComponent<sfs::AnimatorComponent>();
if (!sfs::expect(animator, entity))
  return;
animation().play(entity, "walk", 0.25f); // cross-fade to walk over a quarter second
animator->speed = walkSpeed / 1.4f;
if (animator->clip == "pick-up" && animator->finished)
  animation().play(entity, "idle", 0.2f);
float seconds = animation().length(entity, "sprint");
animator->playing = false;               // hold the pose; true carries on
animator->time = 0.5f;                   // seek
animation().restart(entity);             // the clip playing, from its start
```

`play()` with a fade blends the clip in while the others fade out; playing
again before a fade ends keeps the clips fading out (up to four at once), so
quick changes stay smooth. Writing `clip` switches too, cross-fading over the
component's own `fade`. A clip's length and the clip names are known once
its model has loaded (the first update after the scene starts, in a game).
A name its model hasn't fades to the rest pose.

## Animator controllers

An `AnimatorController` (`.asset`, `<engine/core/animation/animatorController.h>`)
is a state machine shared by every animator that names it, as Unity's
Animator Controller, Unreal's animation state machines and Godot's
AnimationTree are. Game code says *what the character is doing* by setting
its parameters, and the controller picks, blends and times the clips:

| Part | |
| --- | --- |
| `parameters` | The values game code sets: `Float` (a speed), `Bool` (attacking) or `Trigger` (on until a transition uses it: a jump) |
| `states` | What can play, the first where it starts. Each plays a `clip`, or is a 1D blend space (`blend` points on `blendParameter`), with `loop`, `speed` and a `speedParameter` its speed is multiplied by |
| `transitions` | Ways between states: `from` (empty: any state), `to`, `conditions` (all must hold: `Greater`/`Less` than a value, `IsTrue`/`IsFalse`, `Triggered`), `fade` seconds, `exitTime` (how much of the state must have played: 1 its end; below 1, in each pass of a looping state; with no conditions, it's taken then) and `canInterrupt` (a from-any transition may start its state again) |

Each update, before its time moves on, an animator tries the from-any
transitions, then its state's own, each in the order written; the first that
holds is taken, cross-fading from the pose as it is (a transition taken
during another's fade fades from both). Without a controller an animator
plays `clip` as above: each clip of its model is a state with no
transitions.

Game code sets the parameters through the facility, naming them by a hash
made at compile time (`sfs::animationName`, `<engine/core/animation/animationName.h>`,
as Unity's `Animator.StringToHash`), so a frame's calls compare numbers:

```cpp
constexpr sfs::AnimationName SPEED = sfs::animationName("speed");
constexpr sfs::AnimationName ATTACKING = sfs::animationName("attacking");
constexpr sfs::AnimationName ATTACK = sfs::animationName("Attack");

animation().setFloat(rig, SPEED, velocity);
animation().setBool(rig, ATTACKING, inReach);
animation().trigger(rig, sfs::animationName("jump"));
if (animation().inState(rig, ATTACK)) { ... }
float pace = animation().getFloat(rig, SPEED);
animation().play(rig, "Die", 0.3f);  // jump to a state, as Animator.CrossFade
```

A parameter set before the model has loaded is kept. A name the controller
hasn't is ignored, with one warning. A controller with two states or two
parameters of the same name is refused (logged), and the animator plays its
clips alone. `length(rig, state)` gives a state's length as it plays now.

**Blend spaces.** A state with `blend` points plays the two clips either side
of its parameter's value, weighted by where the value lies between their
`at`s (past either end, the end one alone). Its clips run in step, each
through the same share of itself, so feet land together: idle at 0, walk at
1.4 and run at 4 on `speed` blends a shuffle into a jog. Its length is its
clips', weighted.

**Speed.** A state's pace is the animator's `speed` × the state's `speed` ×
its `speedParameter`'s value. Markers (below) come at that pace: an attack
played twice as fast lands its "hit" twice as often.

**Layers.** A controller's own states and transitions are its *base layer*,
which moves the whole body. Its `layers` (`AnimatorLayer`, as Unity's
animator layers with an avatar mask, or Unreal's layered blend per bone) each
run a state machine of their own on the same parameters, over part of the
body: an upper body that attacks while the legs walk.

| Layer field | |
| --- | --- |
| `name` | What the editor shows |
| `joints` | The joints (their entities' names) whose branches it moves: each and everything below it. Empty: the whole body |
| `weight` | How much its pose counts over the layers below (1: it replaces them) |
| `states`, `transitions` | As the base layer's; the first state is where it starts |

Layers are applied in order, each over what the ones below give the joints
it moves. A state with no clip lets the layers below show through, so a
layer that's idle sits in an empty state, and a transition from it into a
clip fades the layer in (and back out again):

```text
Base Layer:   Stand <-> Walk (on `moving`)
Upper Body:   joints [Torso], states None (no clip) <-> Attack (on `attacking`)
```

Markers come from every layer's state, so the "hit" on an upper-body
attack is sent as it plays. `inState()` answers for any layer; `clip`,
`time`, `finished` and `play()` are about the base layer. A layer whose
state names collide is left out (logged), the rest kept; a joint the model
hasn't is warned about once.

**Memory and cost.** A controller compiles once per model into one graph
shared by every animator using it: its layers' states and transitions in the
same flat lists, by index range. Each animator keeps a small playback per
layer (its fades) and a byte per joint per layer saying what the layer moves,
made when it binds. Each update a layer costs its transition test and its
clips' samples, blended over the joints it moves; a layer in an empty state
costs nothing to pose.

## Clip markers

A marker is a named point in a clip: a foot landing, a swing connecting, a
body back on its feet (Unity's animation events, Unreal's notifies). A
model's markers are written in its import settings (its `.meta`), per clip,
in seconds; Blender's glTF export doesn't write timeline markers:

```json
"settings": {
  "markers": {
    "attack": [{ "time": 0.42, "name": "hit" }],
    "walk":   [{ "time": 0.10, "name": "footL" }, { "time": 0.60, "name": "footR" }]
  }
}
```

As an animator's time passes a marker, AnimationSystem sends an
`AnimationMarkerEvent` (`<engine/runtime/animation/animationMarkerEvent.h>`)
about the animator's entity, its `marker` the name's hash:

```cpp
constexpr sfs::AnimationName HIT = sfs::animationName("hit");

void create() override { m_markers = consumer<sfs::AnimationMarkerEvent>(); }

void update(double) override
{
  for (auto [rig, news] : m_markers.read())
    if (news.marker == HIT)
      if (sfs::Entity enemy = sfs::hierarchy::findAncestor<Enemy>(rig); enemy.isValid())
        land(enemy);
}
```

When markers fire decides whether gameplay can rely on them:

- On game time, never on drawing: an animator off screen, posed only every
  few updates, sends them all the same.
- Once each time it's passed. A looping clip passes them again each pass, a
  long frame passes each in order, and a clip played backwards passes them
  going backwards.
- Not on a seek (writing `time`), while held (`playing` off, speed 0, a
  paused game) or while a ragdoll is limp. A marker at 0 comes as the clip
  starts there (played, or a transition into it).
- From what plays now: during a cross-fade only the state fading in sends
  them, and in a blend space only the clip counting most, so a walk fading
  into a run doesn't land each footstep twice.

## AnimationSystem

Every scene has an `AnimationSystem` (StandardScene adds it). Each update it:

1. moves each animator's time on by the update's seconds (game time: the
   scene's time scale is in them already) times its `speed`, or not at all
   while the game is paused (`time().paused()`); `speed` 0 holds one;
2. samples its clips and blends them by their cross-fade weights. The nodes its
   clips move start from their rest pose, so a channel one clip has and the
   next doesn't goes back to rest. The rest pose is each node's
   `RestPoseComponent`, recorded as its model was placed (see
   [Prefabs](../serialization/index.md#prefabs)); a node made in code gets one
   from its transform when the animator first finds it while playing. While
   editing, nothing moves the joints, so they rest as they are;
3. sets the joints' `TransformComponent`s (while the game plays);
4. works out each skinned mesh's joint palette (`inverse(mesh) * joint *
   inverseBind`, all relative to the animator) and posed bounds, and hands
   them to the scene's `MeshLibrary` (`setSkinPose`), keyed by the mesh's
   entity.

An animator whose entity has a simulating `RagdollComponent` (see
[Joints and ragdolls](../physics-3d/index.md#joints-and-ragdolls)) leaves its
joints to physics while the game plays: its time stops, nothing is sampled or
set, and its skinned meshes follow the joints where physics has them. Once the
ragdoll stops simulating it plays and poses them again, blending over the
ragdoll's `blendTime` from where physics left each joint to its clip's pose.
It keeps where the joints lay in the world (a few matrices an animator,
reused), so the game may move the character's root as the ragdoll lets go and
the body still starts where it lay. A ragdoll with `keepPose` set leaves its
joints where physics left them instead (a body frozen where it fell).

An animator none of whose meshes was drawn since its last pose (off screen and
out of every shadow, or in a [headless run](../headless/index.md), where
nothing is drawn) is posed only every 8th update; its time runs anyway. Which
of the 8 comes from its own and its ancestors' names, never its entity's id,
so a scene plays the same whatever ids its entities get. Its nodes'
transforms are then up to 7 updates old, so play by its time and clip, never
by where a node of it is.

## GPU skinning

Each skinned mesh entity gets its own copy of the mesh on the GPU
(`IRenderer::createSkinnedMesh`): its own vertex buffer, sharing the original's
indices and materials. In a frame it's drawn in after a new pose, a compute
pass (`skinning.wgsl`, before every other pass) deforms the original's
vertices into it: positions and normals by the weighted sum of their joints'
palette matrices, the palettes of every character drawn that frame in one
storage buffer. From then on the copy is an ordinary mesh, so every pass draws
it deformed with no shader variants: lit, the sun's shadow cascades, point
light shadows (where a skinned copy always counts as moving, never baked into
a light's still cube), the depth and normals pass (ambient occlusion, contact
shadows, grass occlusion), and rain's overhead map. Meshes that aren't skinned
cost exactly what they did.

A character costs about 1 µs of GPU time a frame it moves (two meshes of a
Kenney mini character on an RTX 3070), plus its own vertex buffer (44 bytes a
vertex). A character holding still isn't deformed again.

Culling uses the pose's bounds: each joint's box around the vertices it moves
(found at import), moved by its palette matrix, so a stretched arm is never
culled. Picking, grass bending and deformers read the pose too: a ray hits
the posed triangles (skinned on the CPU when asked), and a deformer presses
the ground under the posed mesh (a footprint where a foot is down).

The compute pass runs on every backend: Vulkan, D3D12, Metal, wgpu's OpenGL
fallback and the browser's WebGPU. If it doesn't build, skinned meshes draw as
bound (logged).

## In the editor

A model with animation clips placed in a scene or a prefab (dragged in from
the Assets panel) gets an Animator on its root, playing its `idle` clip (any
case), or its first if it has no `idle`. It's an ordinary component: change
its clip, or remove it. Models without clips don't get one.

The Inspector shows an Animator with a **Clip** dropdown of its model's clips,
and a **Source** dropdown of the project's models. While editing, the
viewport shows the pose at `time` without moving the joints' transforms (so
nothing is saved as changed): drag **Time** to scrub, or press **Play** next
to *Preview* to play the clip without entering Play mode (**Stop** puts its
time back). Only skinned meshes show a preview; things parented to joints
follow them once the game plays.

An Animator with a **Controller** previews it the same way, starting in its
starting state. A controller's states and transitions are edited on its
[state graph](../../editor/animator-graphs/index.md), which has a preview of
its own. While editing, the viewport only poses skinned meshes (a model of
rigid parts shows its pose once the game plays); the state graph's preview
animates both.

A model's clip markers are edited in the model's Inspector: each clip in its
**Animations** table opens to list its markers, each with a name and a time
(seconds), **Remove**, and **Add Marker**. They're saved in the model's
`.meta`, and the scene's animators use them once it's reloaded.
