# Runtime & safety

Running Lua against the live game, and the guarantees around it.

## In-app dev console (built in)

A developer console toggled with the **backtick** (`` ` ``) key runs commands
against the live VM without a rebuild. The engine's `Game` base owns it, and it
draws as [game UI](../../../runtime/ui/index.md): a `ui::Layer` shown over the
scene by its `UiModule` (`UiModule::setOverlay`). It needs no ImGui, so it works
on the web too, with nothing extra to wire up. It shows in any scene whose
`RenderSystem` has a `UiModule`, which `StandardScene` always does.

It runs any Lua against the live game, so it's a
[debug feature](../../../runtime/rendering/debug-drawing/index.md): it works only while
`debugFeatures::enabled()` (the editor's Play, a debug build, an export made as
a development build). A release game never has it.

It is also **opt-in**, since it needs a VM to run against: call
`setConsoleEnabled(true)` on your `LuaScripting` once after `init()`. The host
then exposes it automatically, with no per-frame code.

You type into a single input line at the bottom. Output appears above it, one
screen line per newline in the result. A table result prints one key per line.
If the output grows tall enough to fill most of the screen, it is capped and
`...` marks the overflow.

While open it owns the keyboard (the game ignores input as you type):

| Key            | Action                                               |
| -------------- | ---------------------------------------------------- |
| `` ` ``        | toggle the console                                   |
| Enter          | run the line (result / error shows above the prompt) |
| Up / Down      | recall previous commands                             |
| Left / Right   | move the caret within the input                      |
| Home / End     | jump to the start or end of the input                |
| Backspace      | delete the character to the left of the caret        |
| Delete         | delete the character to the right of the caret       |
| Escape         | close                                                |

Anything bound onto the VM is callable here — your bound globals, the engine
tables (`particles.spawn("embers", 10, 8)`), and any live config table
(`weather.set{ fogDensity = 0.5 }`).

> The flag is read every frame, so it can be flipped live, e.g. from a
> setting. The engine adds the debug-features gate itself: a shipped game
> never has the console, whatever the flag says.

## Driving eval yourself

You can call `LuaScripting::eval` / `evalRepl` from your own code (a custom
overlay, a hotkey, a test, your own editor UI) — that's all the in-app console
does under the hood.

```lua
-- an example session against a game's API
particles                          -- dump an API tree
particles.options                  -- what configure() understands
particles.configure("blood_spray", { burst = 60, color = sfs.colors.Lime })
particles.spawn("embers", 10, 8)
weather.set{ windSpeed = 4, fogDensity = 0.5 }  -- live-edit an ILuaConfigurable
```

## Safety & sandboxing

The VM is hardened for an interactive console: the common denial-of-service
vectors (infinite loops, memory exhaustion, output flooding) and filesystem escape
are all bounded — a stray or hostile script cannot hang, OOM, or read the disk.
It's still safest to treat the console as a dev/owner tool rather than an open
endpoint for anonymous code.

- **Execution guard.** Every `eval` / `evalRepl` runs under an instruction budget
  (a Lua count hook). A runaway chunk (`while true do end`) is aborted with an
  error instead of hanging the main thread (which would freeze the game). Tune
  with `setInstructionLimit(n)` (`<= 0` disables).
- **Memory cap.** A byte-accounting allocator fails an over-budget allocation as a
  (caught) out-of-memory error, so a script can't exhaust host RAM. Tune with
  `setMemoryLimit(bytes)` (default 64 MiB, `0` = unlimited); `memoryUsed()` reports
  live bytes.
- **Output cap.** `evalRepl`'s returned string (captured print/log + value) is
  truncated past `setOutputLimit(bytes)` (default 256 KiB) with a marker.
- **C++ exceptions** thrown by your bound functions / config hooks are caught at
  the C boundary and turned into Lua errors (a raw exception crossing Lua's C
  frames is UB). Your game code can throw without crashing the VM.
- **Sandbox.** Only safe stdlib is opened (no `io` / `os` / `package`), and `load`
  / `loadfile` / `dofile` are removed (they reach the filesystem or load raw
  bytecode). Add a text-only `load` wrapper yourself if a script needs it.
- **Single-threaded.** A `lua_State` is not thread-safe; only drive eval from the
  main thread (where the game loop runs).
- **Reproducible.** `math.random` is seeded from the engine's random source
  (`sfs::random`) as the VM starts, and string hashes use a fixed seed, so a
  [deterministic run](../../../runtime/headless/index.md#deterministic-runs)
  draws the same numbers and `pairs()` visits string and number keys in the same
  order every time. Keys that are tables, functions or userdata are ordered by
  address, which changes between runs: sort them first when the order matters.

## Lifetimes and ownership

- **`LuaScripting`** — app-lifetime. Owned by your `Game` subclass.
- **`ILuaApi` (your adapter)** — _transient_. `registerBindings` runs once; the
  closures it leaves are owned by the VM. Stack-allocate it in `setupLua`. Capture
  the **game** by reference in your lambdas, never the `ILuaApi` object — nothing
  should depend on its lifetime.
- **`ILuaConfigurable`** — outlive the VM, _or_ `unregisterConfig()` before
  destruction (the table's slot is then invalidated, so refs no-op).
- **Don't re-open `namespace sfs`** in game code to forward-declare engine types.
  Include the engine header that declares them. The game only ever _consumes_
  `sfs::`.
