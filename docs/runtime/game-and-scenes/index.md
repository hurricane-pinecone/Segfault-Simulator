# Game lifecycle

A SFS game has three nested layers, each a class you subclass and whose hooks the
engine calls for you:

```
Game     your application — window, the main loop, which scenes exist
  └─ Scene     a level or screen — owns the entities, systems, and game objects
       └─ System / GameObject     your gameplay and rendering logic
```

You never write the loop yourself; you override hooks and the engine drives them.

## Game — the application

Subclass `Game` and override the hooks you need. The engine runs `init()` →
`setup()` → `run()` (the loop) → teardown; your overrides hang off those:

| Hook | When | Typical use |
| --- | --- | --- |
| `onSetup()` | once, at startup | create your scenes; stand up Lua |
| `onInit()` | once, after init | app-wide setup |
| `onProcessInput(input)` | each frame | app-level input |
| `onUpdate(dt)` | each frame | app-level update |
| `onRender()` | each frame | app-level draw (HUD, overlays) |
| `onDebugUI()` | each frame (debug builds) | an ImGui debug panel |
| `onDestroy()` | at shutdown | teardown (the one required override) |
| `makeRenderBackend()` | once | return the render backend; defaults to the first one offered |

```cpp
class MyGame : public sfs::Game
{
protected:
  void onSetup() override
  {
    // createScene<T>() builds the scene and runs its onInit; the first one
    // made becomes the current scene (load() switches to another).
    sceneManager().createScene<MyScene>("Game");
  }

  void onDestroy() override { /* teardown */ }
};
```

The default `makeRenderBackend()` returns the first backend registered in
`RenderBackends` (call `registerWebGpuBackend()` before `init()` to offer the
engine's), or override it to return one directly, such as a
`WebGpuRenderBackend`. The same backend and renderer draw every style of game;
see [Render backends](../rendering/backends/index.md).

`renderBackend()` returns a non-owning pointer to the active backend; cast it to
the concrete type when a scene needs the device directly.

### Controlling the game from game code

Scenes know their game (`scene.tryGame()`: null for a scene no game runs, a
test's say), so scripts can control it:

| Call | Does |
| --- | --- |
| `quit(exitCode = 0)` | Ends the game after this frame's updates, through the `onQuit()` hook (by default, the loop stops); `run()` returns the code, and the player exits with it (see [exit codes](../headless/index.md#exit-codes)) |
| `loadScene(path)` | Switches to a scene file after this frame's updates, through `onLoadScene(path)`, which by default calls `playScene(path)` |
| `setWindowTitle`, `setFullscreen`, `isFullscreen`, `setWindowSize`, `windowSize` | The window. Ignored when `ownsWindow()` is false (the editor), and logged once. |
| `arguments()` | The game's own command-line arguments, what followed `--` (see [the command line](../headless/index.md#the-command-line)) |

Both requests run after every script has updated, so a script can call them
without being destroyed partway through its own update.

`playScene(path)` is the one way a scene file gets played: `replaceScene()`
destroys the current scene and creates a fresh `StandardScene`, then
`StandardScene::play(file)` loads the file and starts its scripts and game systems
(the first scene a run plays takes its [overrides](../headless/index.md#overrides) in between).
Paths are relative to `gameFolder()`. The exported-game player starts its
first scene this way, and the editor does the same during Play. Hosts change
only the pieces that differ:

| Hook | Default | Player | Editor |
| --- | --- | --- | --- |
| `gameFolder()` | The working directory | The export folder | The project folder |
| `replaceScene()` | A plain `StandardScene` | (default) | Its own scene type, seen through the scene's camera |
| `onLoadScene(path)` | `playScene`, logging a failure | Shows an error and exits on failure | Stops Play on failure, and only switches while playing |

A host that draws the scene into part of its window overrides `sceneView()` to
say where: the window (by SDL window id) and a rectangle in it. Mouse positions
reach the scene relative to that rectangle, and only from that window. By
default the view is the whole window. Such a host also overrides
`sceneReceivesMouse()` to say whether mouse presses and the wheel should reach
the scene right now (always, by default): the editor passes them on only while
the pointer is over the game's view, so scrolling another panel doesn't zoom
the game's camera. Mouse releases always get through, so a drag that ends
outside the view doesn't leave a button stuck down.

## Scene — a level or screen

A `Scene` owns one world: its entities, systems, and game objects. Subclass it and
build the level in `onInit()`:

| Hook | When |
| --- | --- |
| `onInit()` | once, when the scene is created |
| `onEnter()` / `onExit()` | when it becomes / stops being the current scene |
| `onProcessInput(input)` | each frame |
| `onUpdate(dt)` | each frame |
| `onRender()` | each frame |
| `onDebugUI()` | each frame (debug builds) |

```cpp
class MyScene : public sfs::Scene
{
  using sfs::Scene::Scene; // inherit the (id, backends[, name]) constructors

protected:
  void onInit() override
  {
    addSystem<DriftSystem>();                          // register systems
    if (sfs::IRenderer* renderer = tryRenderer())       // none in a bare test
    {
      auto& render = addSystem<sfs::RenderSystem>(*renderer);
      render.withModule<sfs::SpriteModule>(assetStore()); // what it draws
    }

    sfs::Entity e = createEntity();                    // spawn entities
    e.addComponent<sfs::TransformComponent>();

    createObject<Player>();                             // or a GameObject actor
  }

  void onUpdate(double dt) override { /* scene-wide per-frame logic */ }
};
```

Inside a scene you have `createEntity()`, `createObject<T>()`, `addSystem<T>()`,
the engine's [facilities](../facilities/index.md) (`physics()`,
`navigation()`, `graphics()`, `meshes()`, `cameras()`, `debugDraw()`,
`prefabs()`, `animation()`, `assets()`, `jobs()`, `time()`; a game object
has the same, as its scene's), `getSystem<T>()` / `tryGetSystem<T>()` / `hasSystem<T>()` (for hosts
and tools: game code never looks a system up),
`addService<T>()` / `forEachService(fn)` ([services](../../core/services/index.md)),
`events()` (the
scene's [events](../../core/events/index.md): `events().send(E{...})`,
handlers an object registers in its `onCreate` with `events().on<E>(this,
...)`, which run before its `onUpdate`, and the consumers and requesters it
makes there and keeps; not SDL's `Game::onEvent`),
`query<Ts...>()` (see
[ECS](../../core/ecs/index.md#queries-lists-of-entities-by-component)),
`sceneData<T>()`, `addSceneData<T>()` and `removeSceneData<T>()` (the
scene's [scene data](../../core/ecs/index.md#scene-data)),
`holdersOf(type)` (a reflected component type's entities, for tools that work
from [reflection](../../core/reflection/index.md)),
plus the scene backends: `assetStore()` and `tryRenderer()`, the backend's
renderer (a headless game's too: its null renderer takes the draws and shows
nothing), null only where the scene was made with none (a tool or a test), so
a scene that draws checks for it. See [Rendering](../rendering/index.md#scene-backends).
Without a `Space2D` the render system draws a 3D world; see
[Styles](../rendering/styles/index.md) for a flat or isometric game.

Manage scenes through the scene manager: `sceneManager().createScene<T>(name)` builds
one (the first becomes current), `sceneManager().load(name)` switches to an existing one,
and `sceneManager().current()` returns the active scene.

## The frame loop

Each tick the engine runs three phases and fans each out through the current scene
to its systems and game objects:

```
processInput → update(dt) → render
```

- **processInput** — the scene's `filterInput` (what its UI takes first,
  the objects don't see), each GameObject's `onProcessInput` (without the
  keys other objects' input contexts claim; see
  [Input contexts](#input-contexts)), the scene's `onProcessInput`, then
  `Game::onProcessInput`.
- **update** — the scene's flush (entities made or destroyed last frame join
  or leave), the frame boundary of its
  [events](../../core/events/index.md), then for each step (one, or several
  when the game runs fast) the enabled [services](../../core/services/index.md)
  with something new and every enabled `System`'s `update(dt)`, then each
  GameObject's `onUpdate`, the scene's `onUpdate`, every enabled `System`'s
  `lateUpdate(dt)` (see [ECS](../../core/ecs/index.md#late-update)), and
  last `Game::onUpdate`.
- **render** — every `System`'s `render()`, in the order they were added:
  first the `TransformSystem`'s transform pass, which every scene has (it
  caches each entity's world matrix; see
  [World matrices](../../core/hierarchy/index.md#world-matrices)), then the
  rest (this is where `RenderSystem` draws), then `onRender`. Nothing in the
  render phase should write a `TransformComponent`.

## Input contexts

When several objects listen to the same keys (the player's character wants
the arrows, and so does a menu), an **`InputContextComponent`** on an object's
entity says which keys are its own while it's active, as Unreal's input
mapping contexts do:

| Field | Meaning |
| --- | --- |
| `keys` | The keys it claims, by name as the `sfs::Key` enumerators are spelled: `"Space"`, `"Up"`, `"F8"`, `"W"`, `"Num1"` (case doesn't matter). An unknown name is logged once and skipped. |
| `priority` | Higher wins a key. Contexts of equal priority share it. |
| `active` | Whether it claims its keys now (turn it on as the mode starts) |

```cpp
// A menu: these keys are its own while it's open.
entity().addComponent<sfs::InputContextComponent>();
auto& context = *entity().getComponent<sfs::InputContextComponent>();
context.keys = {"Up", "Down", "Space", "Escape"};
context.priority = 2;
context.active = false; // set while it's open
```

Before input reaches the objects, the scene reads the active contexts once.
Each object gets its own copy of the keyboard, without the keys claimed by an
active context on another entity whose priority is higher than its own
active context's. An object with no active context ranks below every context,
so it loses every claimed key. An object always keeps its own context's keys.
A withheld key reads as untouched: not held, pressed or released
(`KeyboardInput::withhold()`). The scene's own `onProcessInput` sees every
key, and the mouse is unaffected (the UI takes it first, as before).

The contexts are read as they stand after the last frame, so a mode switch
(opening the menu) withholds keys from the next frame on.
`sfs::keyFromName("Space")` turns a key's name into its `Key`.

## Putting it together

```cpp
// main.cpp
int main()
{
  MyGame game;
  if (!game.init("My game", 1280, 720)) // window, GPU device, scene backends
    return sfs::exitCodes::COULD_NOT_START;
  game.setup();                         // runs your onSetup -> create scenes
  return game.run();                    // the loop until quit; its exit code
}
```

That's the whole shape: `Game` owns the loop and your scenes; a `Scene` owns the
entities, systems, and objects; systems and game objects carry the behaviour.
