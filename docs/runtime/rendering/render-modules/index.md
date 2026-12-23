# Render modules

A `RenderSystem` composes its features as **render modules** rather than
baking them in. Sprites, meshes, particles, decals, voxel terrain, grass and
UI are all modules, and they work in every [style](../styles/index.md). This
is how a game turns the built-in features on and how it adds its own.

## The model

A module is an `IRenderModule<RenderContext>` (usually a
`CommandModule<RenderContext, Command>`) that emits the frame's render
commands for one feature. `RenderSystem` is a
`RenderModuleHost<RenderContext>`: it constructs, owns and drives the modules
it's given.

```cpp
sfs::IRenderer* renderer = tryRenderer(); // null in a headless host

if (!renderer)
  return;

auto& render = addSystem<sfs::RenderSystem>(*renderer);
render.withModule<sfs::MeshModule>();
render.withModule<sfs::SpriteModule>(assetStore());
auto& particles = render.withModule<sfs::ParticleModule>(assetStore());
```

`withModule<T>(args...)` constructs the module with those arguments and
returns it for configuring. `module<T>()` finds a registered one (null if
there's none), `hasModule<T>()` asks, and `withModules<A, B, ...>()` registers
several default-constructed ones at once.

That's how a scene sets its renderer up. Game code (systems, services, game
objects) reaches the modules through the graphics
[facility](../../facilities/index.md): `graphics().module<T>()` finds one,
valid for this step only (use it now, never keep it), and
`graphics().addModule<T>(args...)` adds a game's own (null when the scene
doesn't render).

Each frame a module may be asked three things, in this order:

- `update(dt)`, from the render system's update: what it moves on its own
  (particles, puddle timers);
- `prepare(context)`, in the render phase: what game code reads of it, kept
  current (a grass field's maps around the camera). Most modules have none;
- `emit(context)`, then: the frame's commands.

Where nothing is presented (a [headless run](../../headless/index.md)), only
`prepare()` runs: modules neither update nor emit, and nothing is sorted or
submitted. So keep anything game code reads in `prepare()`, and anything only
drawn in `update()` and `emit()`. Each module's `prepare()` is timed as
`render/prepare <Module>` under `--profile`.

## Registration is the enable

A feature is on **iff** its module type is registered. Adding the module turns
it on; removing it (`removeModule<T>()`) turns it off and drops its state.
There is no separate "enabled" flag to track. A module type registers once;
registering it again logs an error and returns the existing one.

## Modules are independent

A module depends only on:

1. **The render context**: the frame's `RenderContext`, with the camera and
   its frustum, the sun's shadow volume, the lighting and point lights, the
   mesh library, and the game's `Space2D` (null in a 3D world).
2. **What it was given**: the registry and asset store (`ModuleInit`, at
   registration), the host (`setHost`), and its constructor's arguments.

A module never references a sibling. Where two work together, the game
connects them: `particles.enableStains(decals)` hands the particle module the
decal module as its `IDecalSink`. So features compose in any combination, and a
game can add its own module without touching the others.

## Built-in modules

All in `engine/runtime/rendering/modules/`. `StandardScene` (the scene a scene
file describes) registers mesh, grass, puddle, deformation, sprite, decal,
particle and UI modules.

| Module | Draws | Construct with |
| --- | --- | --- |
| `MeshModule` | `MeshRendererComponent` entities, instanced per mesh and culled for the lit and shadow passes (see [Meshes, materials & lighting](../meshes-and-lighting/index.md)). Places them from the transform pass's `WorldTransformComponent`, so it needs the scene's `TransformSystem` (every `Scene` has one; on a bare `Registry` it draws nothing) | nothing |
| `SpriteModule` | `SpriteComponent` entities (see [Sprites & sprite sheets](../sprites/index.md)) | the asset store, optionally a `Facing` |
| `ParticleModule` | Particle effects, simulated in the game's own space (see [Particles in your game](../../particles/index.md)) | the asset store |
| `DecalModule` | Marks left where particles land: splashes, scorches, paint | the asset store |
| `VoxelModule` | A `VoxelWorld`'s block faces and water (see [Voxel world](../../voxel/index.md)) | the asset store, the world, its block registry |
| `GrassModule` | `GrassComponent` grass on mesh entities (see [Grass](../meshes-and-lighting/index.md#grass)); its maps around the camera are kept in `prepare()` | the renderer |
| `PuddleModule` | Water standing in a terrain's hollows (see [Puddles](../meshes-and-lighting/index.md#puddles)) | the renderer |
| `DeformationModule` | Marks in deformable terrains: made on a worker from their deformers and what `ground()` is asked, and drawn (see [Deformation](../meshes-and-lighting/index.md#deformation)) | the renderer |
| `UiModule` | The scene's `ui::Layer`s, over the finished frame (see [Game UI](../../ui/index.md)) | the scene |

### DecalModule

Marks lie flat on the game's plane where they landed, placed by its `Space2D`
(in a 3D world, on the ground, a hair above what they landed on), each a
tinted image drawn see-through. A mark can fade away, run down (a
drip), and be cut to the surface it landed on. Particles that stain stamp them
(`ParticleModule::enableStains`), and anything can call `addDecal()`. Marks
spawned to merge are stamped on the GPU into one stain layer on the ground
instead, where overlapping marks become one shape with one edge.

| Call | Does |
| --- | --- |
| `setLayer(layer)` | The `RenderLayerComponent` layer marks lie on (1 by default: in front of layer 0) |
| `setMaxDecals(count)` | The most marks kept; the oldest go first (20000 by default; changing it clears the marks) |
| `setCoverage(cellSize, perCell)` | At most `perCell` lasting marks in each `cellSize` square (4 by default; `cellSize` 0, the default: twice each mark's size), so a spot hit again and again doesn't pile up marks to draw over each other |
| `count()` | How many marks there are |
| `setStainLayer(settings)` | How the stain layer that marks spawned with `merge` are stamped into looks, and the most tiles it keeps (see [Merging marks](../../../core/particles/decals/index.md#merging-marks)) |
| `stainTiles()` | How many of the stain layer's tiles hold stains |

### VoxelModule

Draws a `VoxelWorld`: each chunk's visible block faces, cut from its block
types' sprites, meshed when a chunk streams in or changes and kept until then.
In a 2D game they're placed by its `Space2D`; in 3D the grid is the world's, a
block a unit, its levels up +Z. Water draws as see-through
surfaces at each column's level (`setWaterColor` sets its colour and
opacity).

### UiModule

Lays out and draws every `ui::Layer` in the scene, and takes the scene's input
first, so clicks on UI don't reach the game. `setOverlay(layer)` adds one more
layer drawn over the rest; the engine's dev console shows this way.

## Writing your own module

Extend `CommandModule<RenderContext, Command>`, where `Command` is one of the
commands in `commands.h` (`MeshDrawCommand`, `GrassDrawCommand` or
`UiDrawCommand`), and build the frame's commands in `computeCommands()`:

```cpp
class MarkerModule : public sfs::CommandModule<sfs::RenderContext, sfs::MeshDrawCommand>
{
public:
  void init(const sfs::ModuleInit& init) override { m_registry = init.registry; }

  void computeCommands(const sfs::RenderContext& context) override
  {
    flush(); // forget last frame's
    if (!context.meshes)
      return;
    sfs::MeshDrawCommand command;
    command.mesh = m_marker; // a mesh added to context.meshes
    // ... one MeshInstance per thing to draw, placed through
    // context.space2D when the game has one
    m_commands.push_back(std::move(command));
  }

private:
  sfs::Registry* m_registry = nullptr;
  sfs::MeshHandle m_marker;
};

render.withModule<MarkerModule>();
```

`emit()` copies a module's commands into the frame's list, so a module can
keep them from frame to frame and build them again only when something
changes. A module that builds every command afresh each frame, starting with
`flush()` as above, should say so: overriding `rebuildsEveryFrame()` to return
true has `emit()` move them instead of copying their instances. Its
`commands()` then hold the frame's only until they're emitted: a test reads
what was drawn, or calls `computeCommands()` itself. The engine's mesh, sprite,
decal, particle, voxel and deformation modules all do this.

`computeCommands()` and `emit()` run in the render phase, after the
transform pass, so a module places an entity with
`hierarchy::cachedWorldMatrix(entity)` (or `cachedWorldTransform`), a read of
its `WorldTransformComponent`, instead of walking up its parents; `MeshModule`
goes through `query<WorldTransformComponent, MeshRendererComponent>()` and
reads the cache it holds. `update(dt)` runs in the update phase, before the
pass: read `hierarchy::worldMatrix(entity)` there, and in anything game code
calls, as the cache would be a frame behind. See
[World matrices](../../../core/hierarchy/index.md#world-matrices).

Or implement `IRenderModule<RenderContext>` directly and append to the
frame's `AnyRenderCommand`s in `emit()`. Either way the render system sorts
your commands with everyone else's by `RenderPass` and submits them; a module
never talks to the renderer. Override `update(dt)` for per-frame simulation
and `settings(context)` to show knobs in a debug panel.
