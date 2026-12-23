# Render backends

A render backend owns the window, the GPU device and the per-frame lifecycle
(begin frame, end frame), and provides the renderer scenes draw through.
Scenes never touch the backend directly: they draw through the
`SceneBackends` it provides (`tryRenderer()`, `assetStore()`).

The engine has one backend, `WebGpuRenderBackend`, and it runs everywhere the
engine does. Backends are pluggable, so a program can add its own.

## Choosing a backend

Backends are offered by name through the `RenderBackends` registry
(`engine/runtime/rendering/backend/renderBackends.h`):

| Call | Does |
| --- | --- |
| `RenderBackends::add(name, factory)` | Offers a backend (replacing any of the same name) |
| `RenderBackends::make(name)` | A new backend of that name, or null |
| `RenderBackends::names()` | Every backend's name, in the order added |
| `RenderBackends::start(backend, title, w, h)` | Starts it, or the first other that shows a picture and can; null if none |

`registerWebGpuBackend()` (`engine/webgpu/webGpuRenderBackend.h`) offers the
engine's, as `"webgpu"`. The editor and the exported-game player call it at
startup. `registerNullRenderBackend()`
(`engine/runtime/rendering/backend/nullRenderBackend.h`) offers `"null"`,
which shows nothing: see [headless runs](../../headless/index.md).

`Game::makeRenderBackend()` creates the backend a game runs on. By default
it's the first one offered; a game can override it to return any backend,
its own included:

```cpp
#include "engine/webgpu/webGpuRenderBackend.h"

std::unique_ptr<sfs::IRenderBackend> MyGame::makeRenderBackend()
{
  return std::make_unique<sfs::WebGpuRenderBackend>();
}
```

If the backend can't start (no driver for it on this machine), `Game` tries
the others offered that show a picture, in order, and logs which one it
renders with. A headless backend is never tried in place of one that shows a
picture, and one asked for isn't replaced. An exported
game's `game.json` can name the backend it prefers (`GameManifest::backend`);
empty means the player's first.

`renderBackend()` returns the active backend, for code that needs its
concrete type.

## IRenderBackend

`IRenderBackend` (`engine/runtime/rendering/backend/iRenderBackend.h`) is the
interface every backend implements:

| Method | Purpose |
| --- | --- |
| `name()` | Its name among `RenderBackends`, for logs and settings |
| `init(title, w, h)` | Create the window and GPU device. Returns false (and logs) on failure. |
| `window()` | The SDL window, for event routing in `Game` |
| `onResize(w, h)` | Called when the window changes size |
| `sceneBackends()` | The renderer and asset store scenes are constructed with |
| `beginFrame(w, h)` / `endFrame()` | Acquire and clear the backbuffer; submit and present |
| `setVsync(on)` | Wait for the display when presenting, before `init()` or any time after. |
| `headless()` | True if it shows nothing: `Game` then starts no video or audio, reads no input and never begins or ends a frame on it |
| `deviceLost()` | Whether the GPU device was lost; `Game` ends the game (with a message) if so. |
| `shutdown()` | Destroy all GPU resources while the device is still valid |

ImGui integration is optional: `imguiProcessEvent`, `imguiNewFrame`,
`imguiRenderDrawData`, and `imguiAvailable()`, which gates the debug overlay
in `Game`.

### For tools

The editor talks to the GPU only through these, so it runs on any backend
that has them. A backend without them returns null, and a tool shows less (no
viewport panel, previews or thumbnails).

| Method | Purpose |
| --- | --- |
| `createRenderTarget()` | An offscreen picture (`IRenderTarget`, `renderTarget.h`) to draw into and show in an ImGui panel |
| `setSceneTarget(target)` | Draw the scene into that target instead of the window, which then only shows ImGui; null goes back to the window |
| `createRenderer(shadowMapResolution)` | Another `IRenderer` on the same device, for previews drawn apart from the scene |
| `drawInto(target, renderer, draw)` | Draw one frame of such a renderer into a target |
| `createImage(size, rgba)` | A fixed picture (`IImage`) from RGBA pixels, such as an asset's thumbnail |

An `IRenderTarget` is shown with
`ImGui::Image(ImTextureID(target.imguiTexture()), ...)`. `resize(size)` only
remakes it when the size changes; a size of 0 frees it.

## WebGpuRenderBackend

`WebGpuRenderBackend` (`engine/webgpu/webGpuRenderBackend.h`, in the
`sfs::engine-webgpu` library) opens an SDL window with a WebGPU device and
surface (`WebGpuContext`), and provides `WebGpuRenderer` as the scenes'
renderer. It runs on:

- **Desktop:** wgpu-native (the prebuilt release, pinned in
  `engine/cmake/wgpuNative.cmake`), which picks Vulkan, Direct3D 12 or Metal,
  and OpenGL on machines without any of them. Vulkan drivers that don't claim
  conformance, such as Asahi Linux's, are used too. Set `SFS_WGPU_BACKEND` to `vulkan`,
  `dx12`, `metal` or `gl` to choose one, for example to try the OpenGL
  fallback. It works in every build, a release export's included, so a
  player whose driver fails on the default backend can fall back to another.
  To see why a backend fails, set `SFS_WGPU_LOG` to `error`, `warn`, `info`,
  `debug` or `trace`: wgpu's own messages then go to the engine's log, such as
  why it turned an adapter down. It's a debug setting, so a release export
  ignores it.
- **The web:** the browser's WebGPU, through emscripten's `emdawnwebgpu` port
  (the same `webgpu.h`). It needs a recent Chrome, Edge or Safari, or Firefox
  141+ on Windows.

It hosts Dear ImGui with docking and multi-viewport, so a debug or tool panel
can dock into the main window or be dragged out into its own OS window. The
window opens hidden and shows once the first frame is drawn, so it never sits
black while the GPU is set up.

By default it presents without waiting for the display (Mailbox, else
Immediate), so frame timings show what the GPU can do. `setVsync(true)` caps
the frame rate at the display's refresh rate, as the editor and an exported
game (unless its `game.json` says `"vsync": false`) do; `Game::setVsync`
changes it while the game runs, and `Game::setMaxFrameRate` (`"maxFrameRate"`
in `game.json`) caps it further. A window's Mailbox may still present no
faster than the display (Windows does: 144 Hz on a 144 Hz monitor), so for
measuring, `SFS_PRESENT_MODE=immediate` (or `mailbox`, `fifo`) forces that
present mode over both, where the window has it (it tears). It's a
[debug feature](../debug-drawing/index.md#debug-features), so it works in
development builds only (the editor, Debug builds and development exports).

### Render scale

The 3D scene can be drawn at a share of the window's resolution, each way,
and stretched to fill it (Unreal's screen percentage, Unity's render scale):
at 0.7 it shades about half the pixels, for a softer picture, which is what
holds the frame rate on a high-resolution screen or in a browser, where
the GPU's time goes mostly into shading every pixel. Every scene pass (the
lit pass, shadows' lookups, ambient occlusion, TAA, depth of field, bloom)
works at the smaller size; the composite samples it, bilinearly, into the
window, and the UI is drawn after at the window's own resolution, so text
stays sharp. Above 1 it's drawn larger and shrunk (supersampling), up to 2;
the least is 0.25.

A game sets its default in `game.json` (`"renderScale": 0.75`); a settings
menu changes it with `graphics().setRenderScale(scale)`, for every scene,
from the next frame (`Game::setRenderScale` too). `SFS_RENDER_SCALE=0.5`
forces it while developing (a [debug
feature](../debug-drawing/index.md#debug-features)). `IRenderer::setRenderScale`
is where it lands; a backend without it keeps 1.

Each frame waits for the window's next picture (`wgpuSurfaceGetCurrentTexture`)
at its start. `SFS_LATE_ACQUIRE=1` waits as late as it can instead: the
renderer records its offscreen passes (skinning, occlusion, grass, shadows,
the lit pass into the HDR picture, TAA, depth of field, bloom, exposure) into
the frame's first command buffer, which is submitted before the wait
(`WebGpuRenderer::setLateTarget`); only the composite, the game's UI and ImGui
go into a second, after it (CPU timing: `backend/acquire (late)`). Everything
the CPU hands the GPU goes through queue writes (`wgpuQueueWriteBuffer`,
`wgpuQueueWriteTexture`), which are ordered with submits, so nothing needs
double-buffering for it. It's off by default because on Windows (RTX 3070,
DX12) it measured no faster: the GPU's idle time each frame in a window comes
from Mailbox's presenting, not from the order the CPU records in. With
`SFS_PRESENT_MODE=immediate` the GPU is busy ~98% of the frame either way. In
a browser it's always late: the canvas's picture lasts only until the page's
event loop next runs, and the renderer yields to it while it checks a pipeline
it builds during the scene's passes (see below).

The surface is sized in pixels, which on a high-DPI screen is more than the
window's size in points; mouse positions are given in the same pixels.

`SFS_SCREENSHOT=<file.png>` draws the scene offscreen and saves frame
`SFS_SCREENSHOT_FRAME` (60 by default) there, for checking how a game looks
without seeing its window.
`SFS_SCREENSHOT_COUNT=<n>` and `SFS_SCREENSHOT_EVERY=<frames>` save a
sequence of n, that many frames apart (`<file>_00.png`...). For checking how
a view changes as the camera moves, `SFS_CAMERA_STEP="forward,right,up,pan,orbit"`
steps a 3D view that far again for each shot (metres along the ground, and
degrees turning in place or round what it looks at), half way between shots;
a sixth value of 1 moves only the camera grass is grown and thinned from,
the view held still. `SFS_CAMERA_TOUR="ex,ey,ez,tx,ty,tz|..."` (`;` or `|` between) sets the
view for each shot instead, from each eye looking at its target (the last
held), likewise half way between shots: one run's shots of several places.
`SFS_HOLD_TIME=<seconds>` holds the scene's time for
the renderer (the wind stays still), so shots compare.

### When a shader or pipeline doesn't build

The renderer builds each pipeline inside a validation error scope
(`WebGpuContext::beginValidation()` and `endValidation()`), so it knows at once
whether it built, on every backend: a browser answers through the page's event
loop, which `endValidation()` yields to until it has (the build uses
ASYNCIFY). One that doesn't build is logged with its name and WebGPU's reason,
then left out: what it draws falls back (a material to magenta or the
standard surface, an optional pass such as temporal anti-aliasing or depth of
field is skipped), so one bad pipeline never blanks the frame. Without the
ones everything needs (the standard surface, the composite, the UI) the
renderer doesn't start, and says why.

Every shader module and pipeline is labelled ("standard surface: lit",
"post: fs_composite", ...), so WebGPU's own messages name it too. In a
browser each shader module's compiler messages
(`wgpuShaderModuleGetCompilationInfo`) are logged as well, with their line
and column in the composed WGSL; wgpu-native doesn't offer them, and its
validation error carries the same.

Browsers check WGSL more strictly than wgpu-native does: Dawn (Chrome, Edge)
applies the full uniformity analysis and the template-list rule, under which
`select(a > b, a < c, c > 0.0)` reads `a < c, c >` as a template list (bracket
the comparison). So check a shader change in a browser too.

### What each graphics API can do

`IRenderer::capabilities()` says what a renderer can draw
(`RendererCapabilities`). Render modules and the editor skip what it lacks.
On Vulkan, Direct3D 12, Metal and the browser's WebGPU, everything is on. On
wgpu's OpenGL fallback, these are off:

- multisampled anti-aliasing (`antiAliasing`)
- depth of field (`depthOfField`)
- point-light shadows (`pointLightShadows`)

## The renderer contract

`IRenderer` (`engine/runtime/rendering/iRenderer.h`) is what `RenderSystem`
draws through, for flat, isometric and 3D games alike:

| Call | Does |
| --- | --- |
| `createMesh` / `destroyMesh` | Upload or free a mesh (`MeshHandle`) |
| `setMeshName` | Name a mesh for tools (the `MeshLibrary` names each it uploads): what a GPU timing row or capture shows it as, and what debug switches pick meshes by; optional, a backend may ignore it |
| `createSkinnedMesh` / `setSkinPose` | A skinned mesh's copy that deforms by its own pose, one per character; optional, a backend without skinning draws the original undeformed |
| `createMaterial` / `updateMaterial` / `destroyMaterial` | Upload, change or free a material and its textures (`MaterialHandle`) |
| `updateTexture` | Show a texture's changed pixels (a splat map being painted) on every material using it; optional |
| `setTerrainDeformation` / `writeTerrainDeformation` | A terrain material's deformation windows and a block of one's texels (`DeformationModule`); optional |
| `setTerrainPuddles` | Where water stands on a terrain material's ground (`PuddleModule`); optional |
| `createGrass`, `updateGrassGround`, `updateGrassMaps`, `updateGrassTrample`, `updateGrassVigour`, `destroyGrass` | A grass field's ground and maps (a backend may keep the blades it grows from them, and grow them again only where `GrassMapsImage::regrow` says they changed); `updateGrassVigour` is optional, a backend without it grows grass as its maps say |
| `beginFrame(FrameParams)` | Start a frame: camera, lighting, shadows, wind, time |
| `beginFeed(view, into)` | Film a camera feed this frame into a render texture; optional, a backend without feeds leaves the picture as it was |
| `drawMesh(MeshBatch)` | Queue one mesh's instances (lit, shadow-casting) |
| `drawGrass(GrassBatch)` | Queue a grass field |
| `drawLines(vertices)` | Queue debug lines, drawn unlit with what's opaque; optional |
| `drawUi(UiDrawList)` | Queue UI to draw over the finished frame |
| `endFrame()` | Render everything queued: the feeds, shadow maps (the sun's and each shadowed point light's), the lit scene with its sky, see-through surfaces and debug lines, then grading, bloom, depth of field and anti-aliasing, then the UI |
| `textureShown(id)` | Whether a UI drew from a GPU-drawn texture lately (a feed's filmed only while it's shown) |
| `capabilities()`, `viewportSize()`, `shadowMapResolution()` | What it can do, and how big its target is |
| `headless()` | True if nothing it draws is ever seen (`NullRenderer`) |

`NullRenderer` (`engine/runtime/rendering/nullRenderer.h`) is the smallest
complete renderer: it hands out handles and draws nothing. A
[headless run](../../headless/index.md) and tools that load scenes without
showing them use it.

## Writing a backend

A backend for another graphics API implements two interfaces: an
`IRenderBackend` for the window and frame, and an `IRenderer` for drawing.

1. **The renderer.** Implement `IRenderer`. Most of the work is backend
   neutral and already done: a `FramePlan` (`framePlan.h`) takes the frame's
   draws (`begin`, `addMesh`, `addGrass`, `addUi`, then `finish`) and works out
   which instances draw in which pass (lit, see-through back to front, the
   sun's shadow, each shadowed point light's), the point lights and the
   clusters they light, and every pass's uniforms. Your renderer uploads what
   it worked out and records the passes. Report what you can't do through
   `capabilities()`, and the engine leaves it out.
2. **The shaders.** The engine's shaders are WGSL (`engine/src/shaders/`), and
   material graphs compile to WGSL. A backend on an API that doesn't take WGSL
   translates them.
3. **The backend.** Implement `IRenderBackend`: create the window in `init()`,
   build a `SceneBackends` (the asset store and your renderer) that
   `sceneBackends()` returns, and point your renderer at each frame's target in
   `beginFrame()`. `Game::setup()` calls `sceneBackends()` straight after the
   backend initialises, and makes its scenes with those plus its worker pool.
4. **Offer it.** `RenderBackends::add("mine", [] { return
   std::make_unique<MyBackend>(); })`, before the game starts, or return it
   from `makeRenderBackend()`.

`WebGpuRenderBackend` and `WebGpuRenderer` are the reference implementation.
