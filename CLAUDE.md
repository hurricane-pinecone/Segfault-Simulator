# Segfault Simulator (SFS): rules for AI agents

SFS is a general game engine. Nothing game-specific goes in it. Read README.md and docs/ before changing an area.
Before writing game or engine code, read docs/api-by-task/index.md: what SFS already ships for each job (links,
queries, events, facilities), and the header each lives in.
That includes its words: docs, docstrings, comments, log lines and test names use generic examples (`Player`,
`Enemy`, `Health`, `Door`, `Pickup`), never a game's terms or its types.
Engine bar: a feature belongs in SFS only if a production-ready general engine (Unity, Unreal, Godot) would ship it
(in the engine itself, or as a first-party library once SFS has them). Anything narrower is game code, even if more
than one game could use it.
These rules are the owner's; when a task seems to need breaking one, stop and ask.
Consult on structure, decide within it: the approved architecture is the design. Within it, split responsibilities
the best-practice way without asking, and split properly from the start. Ask the owner only when a change would alter
the architecture or these rules, or how a game behaves for the player.
**Blazingly fast, by design.** SFS is built for speed at the memory level from the start, not optimised later. Data
lives in one place and is read where it lives: no copies, no parallel or mirrored structures, no per-frame
allocation (reuse buffers, pools and arenas). Hot data is contiguous and cache-friendly (dense arrays of plain data,
struct-of-arrays where systems stream one field, no pointer chasing or node-based containers on hot paths). Work is
incremental (dirty flags, change versions: only what changed is recomputed) and parallel where it's independent.
Every new engine design states its memory layout, what it allocates and when, and its per-frame cost; reviews check
it. The standard engine approach is the baseline; do better where the data allows.

## Architecture

### Layers

- `engine-core` is the ECS (entities, components, systems, reflection, scripting, assets core) and has ZERO
  dependencies. Components (plain data) live in `engine/include/engine/core/components/`.
- Features go in `engine-runtime` (`engine/include/engine/runtime/...`, `engine/src/runtime/...`). A feature is an
  ECS **System** in `runtime/systems/` (pattern: `PhysicsSystem3D`) plus data-only components. Its internals go in a
  folder named for the feature (e.g. `runtime/navigation/`).
- "Modules" means RENDER modules only (`runtime/rendering/modules/`: MeshModule, GrassModule...). Never call a
  system or a library a module.
- `engine-webgpu` is the render backend. The editor (`editor/`) consumes the engine like any game does.

### Components

- Components hold ALL per-entity data, and NO logic: its state, including what changes in play (a transform's
  position, a machine's speed or fuel), and anything a system works out or keeps about that entity (a plan or
  search in progress for it, a cache derived from it, a handle to its engine-side job, a logged-once flag). Systems
  and services hold the logic and update it. A system or service never keeps per-entity data of its own: no map or
  struct keyed by entity.
- A system's own data is only what isn't about any one entity it iterates: shared caches and indexes, scratch
  buffers, handles to engine internals, settings, debug views. Iterate `getEntities()`; use `onEntityAdded()` /
  `onEntityRemoved()` to set up or release what an entity joining or leaving needs, never to keep a parallel copy.
- The data's types belong to the components (their headers, or plain data headers), never to a system: no
  system-defined struct held from a component by pointer.
- Systems and services are single-purpose and never read other systems or services: what one needs from another
  concern comes through components and events.
- How systems communicate: a component holds its entity's state; any system may read it. Everything a system or service
  tells another is an event (docs/core/events), never a flag, message or request field on a component, a `getSystem`
  call or a callback. News (`[[sfs::event_news]]`, named `...Event`) says something happened; entity news
  (`[[sfs::event_entity_news]]`) says it of one entity. A request (`[[sfs::event_request(...)]]`, `...Request`) is asked
  through an `EventRequester` and answered with responses (`...Response`) that only that requester gets. Consumers and
  requesters are made in `create()` and kept as members. What must outlast the moment is state, written by its owner.
  Work that can't be done now goes to a job (WorkerPool, PlanScheduler), never an event queue. Gameplay never depends on
  system order: a consumer earlier in the order hears an event a step later.
- The engine's facilities (`physics()`, `navigation()`, `graphics()`, ... on System, Service, GameObject and Scene:
  docs/runtime/facilities) are its API, called directly, as Unity's `Physics.Raycast` is; the event rule is for what
  game systems and services tell each other. Game code reaches engine features through the facilities, never a system
  lookup; engine systems use them too. The table in `docs/runtime/facilities/index.md` lists every facility's queries
  and commands: a step that adds, changes or removes one updates that table in the same step.
- A **Service** (`sfs::Service`) is logic that runs only when its events bring it something, at the start of each step
  before the systems: it has no update, never queries or iterates the registry, and works on the entities its events
  hand it (and what those lead to through entity fields, relationships, parent and children) and the scene's data, its
  own included; it may create and destroy entities, and use the engine's facilities in its handlers (a raycast, a path
  order, a spawn). It reads what it reaches but changes only what its events hand it and what it makes, enforced where
  the engine hands it what it reached: a relationship's other side and a facility's answers about entities (a hit, a
  pick, the active camera, a snapshot's filter, an agent event's other) are `sfs::EntityView`s, read-only handles only
  the registry or scene converts back; entity fields and the hierarchy from a handed entity are the rule's, not the
  compiler's. It makes its consumers (each with a handler) and requesters in `create()` and keeps them as members;
  slow work goes to a job it owns, which answers through the Responder it copied. Work over lists of entities, or that needs time to pass, is a System.
- The registry is the engine's, its systems' and render modules': an `sfs::Entity`, a GameObject or a Service doesn't
  lead to it. Code that searches takes the list it searches (a query view) from its system or scene. Game code never
  uses `sfs::detail`.
- Lists of entities by component: a system's own are `getEntities()` (its `registerComponent`s); any other kind is
  `registry->query<Ts...>()` (scripts: `scene().query<Ts...>()`: cached, kept current, shared). A system that must
  react as another kind joins or leaves uses `observe<Ts...>(added, removed)`. No system keeps its own entity list.
- A system's set-up goes in `create()` (called once, when it's added, with its registry set): registering components,
  observers, time step, and anything it builds once. The constructor only initialises members.
- Data that belongs to the scene rather than to any entity (a world clock, the weather) is scene data: a plain struct
  marked `[[sfs::scene_data]]`, one of each type per scene, never a component. It's read with `registry->sceneData<T>()`
  (scripts: `scene().sceneData<T>()`, services: `sceneData<T>()`) and added with `addSceneData<T>()`; data an entity
  carries is a component, read through queries. Scene data has one writer, the system or service that owns it;
  everything else reads it with `sceneData<const T>()`, live each update.
- Component fields the editor can't edit (or that shouldn't be saved or shown) are `[[sfs::hide]]`.
- A component describes its own concern only. It never holds references to another feature's data or assets: e.g.
  `NavAgentComponent` does not reference a `VehicleSpec`. A system that needs several concerns views the entities
  that have all of those components. A component may reference an asset that IS its own concern (MeshRenderer ->
  mesh, VehicleComponent -> VehicleSpec).
- One thing per component: a component holds one thing's data. What the thing always has is held inside it as nested
  `[[sfs::reflect]]` structs, data only; what can exist apart from it, or that an entity gains or loses on its own, is
  its own component. Nest only where the container always holds it. Shared per-model data goes in a ScriptableObject
  asset, not a component.
- A component derives from another only when it is a kind of it (a game's wheel from the engine's): plain data, one
  public base, one component of a family per entity (docs/core/ecs, Component inheritance). Another concern's data is
  its own component.
- A link between two entities that code reads from either side, or that must end with its target, is a relationship
  (`[[sfs::relationship]]`, docs/core/relationships): the engine keeps both sides and cleans up when the target goes.
  Don't store it as an entity field and scan for the reverse. A plain entity field stays for a model's own parts, a
  task's orders, records, caches and per-update picks.

### Data and assets

- Data shared by many entities (a vehicle model's specs, a crop type) is a ScriptableObject (`.asset`), referenced
  with `sfs::AssetRef<T>`. Games may extend engine ScriptableObject types (`TractorSpec : sfs::VehicleSpec`).
- Store PROPERTIES, never physics OUTCOMES. Power, mass, brake force, wheelbase and tyre sizes are properties.
  Acceleration, deceleration, grip, flotation and cornering limits are outcomes: derive them from the properties
  plus load and surface. A deliberate behaviour cap is a clearly named behaviour setting, not a physics field.
- ONE source for physics. Base values come from one defined place (spec assets, tyres, model nodes and colliders).
  Each derived value (accel, braking, grip, turning radius, cusp time, driven speed, stopping distance, collision
  shapes and poses) has one function that computes it (separate functions are fine). The planner and the driver
  (speed profile, follower, look-ahead, traffic, game systems) call the SAME functions: there is no separate
  planner physics. No local copies, constants or fudge factors (e.g. "brake * 2") anywhere else.

### Extensibility

- Pluggable implementations are registered by name through a factory/registry (pattern: `RenderBackends::add`).
  Examples: navigation agent kinds ("vehicle", later "walker") and path searches ("hybridAStar").
- Build one implementation and one interface. No speculative abstraction beyond that.
- Reuse first. Before writing code, search the engine and game for code that already does it and reuse or extend it.
  Never add a second implementation, copy or parallel path for the same concern (e.g. planner vs driver, game vs
  engine). Fix a mismatch by deleting the duplicate, not by syncing numbers.
- Standard problems get the textbook solution (e.g. vehicle travel: coarse graph -> hybrid A* -> curvature-
  continuous path -> speed profile -> path follower). Bespoke logic belongs in the game.

### Event names

- Event types are named by their kind: news ends in `Event` (`EnemyDiedEvent`), requests in `Request`
  (`PathRequest`), responses in `Response` (`PathFoundResponse`). This is SFS's and its games' house style, not an
  engine rule: games built on SFS may name theirs as they like, so nothing enforces it.

### Debug features

- Everything debug (debug drawing, debug env vars, runtime toggles) goes through `debugFeatures.h`. It works in the
  editor, Debug builds and development exports only, and is compiled out or forced off in release exports.
- Draw with `debugDraw()`. Colliders: Scene Settings > Debug > Draw Colliders / `SFS_DRAW_COLLIDERS`.

### Collision

- Collision uses engine colliders (BoxCollider3D etc., Jolt). There are no hand-rolled footprints.
- Colliders are authored data in scenes and prefabs (auto-fit on add, Fit to Mesh, `*-collider` model nodes). Code
  never generates them at runtime.
- Simple shapes are fine: tiny clipping is acceptable. Mesh colliders are a possible later feature.

### Errors

- Never throw fatal exceptions, and never abort or crash on bad input or state. Log it with `LOG_ERROR` /
  `LOG_WARN` (`engine/core/logger/logger.h`; logs will also be written to a file), then carry on in a safe fallback:
  skip the item, use a default, or return an empty/failed result the caller can check.
- Don't let exceptions from libraries escape into the game loop: catch them at the boundary and log them.
- No error popups in test runs (`SFS_NO_ERROR_DIALOG=1`).

## Reflection and the editor

- Codegen (`engine/tools/codegen`, tree-sitter) finds types by base class. There are no registration macros.
  Attributes: `[[sfs::hide]]`, `[[sfs::show]]`, `[[sfs::showIf]]`, `[[sfs::range(a,b)]]`, `[[sfs::color]]`, etc.
  See `parser.cpp parseAttributes()`. Never use comment annotations (`sfs-ignore` directives aside).
- Inspector rows put the label on the left and the widget on the right (`widgets::propertyLabel`, `propertyCheckbox`).
  Hide settings that don't apply.

## Workflow

- The OWNER commits. Never commit, stash, reset, revert or push.
- **Code first, test at the end.** Write all of a task's code, then review it against the design and these rules
  until you expect it to pass. Only then build and test. No build-test-fix loop while coding: compile once the code is
  complete, to catch errors. Run the full checks once, fix what they find, and rerun at most once.
- **Measure performance work.** When the work is about speed or memory, benchmark before changing anything and again
  after, with the same build type, inputs and machine, and report both numbers.
- **A move deletes what it replaces.** When work moves code or a feature somewhere else (game code onto the engine,
  one system into another), the same step deletes the old code, data and settings it makes redundant, and their
  callers' plumbing. Nothing is left running beside its replacement. Anything that should move but can't yet is
  marked where it stands with `// TODO: Move to sfs <feature>`.
- **Stay in scope.** Build what the brief or design says. If it can't meet its bar, stop and report why; don't add
  follow-up fixes, special cases or extra steps of your own.
- Every engine feature gets engine unit tests (`engine/tests/...`) and a docs page (`docs/`, `mkdocs.yml`). Run only
  the tests your change touches.
- Builds happen in WSL. Windows is cross-built with MinGW into `build-win/`. Every build, configure and install goes
  through `~/claude-scratch/build.sh` (one build at a time under its lock, low priority, at most `-j3`: wider builds
  freeze WSL).
- Format the C++ files you change with `sfs-lsp --format` (clang-format 17.0.6, then the house passes), and only
  those; never md, yml, wgsl or CMake. The pre-commit hook fixes and formats what's committed.
- Member order: headers go public, then protected, then private; within each, methods (constructors, the destructor
  and `operator=` first) then member variables, each alphabetical. Sources follow the header: constructors first,
  then the overrides, then the other methods grouped public, then protected, then private, each alphabetical (never
  one mixed run). The formatter keeps this; write code in that order.
- WebGPU's headers are `<webgpu/webgpu.h>` and `<webgpu/wgpu.h>`. The native build's include path also offers
  `<webgpu.h>` (clangd may suggest it), which the web build doesn't have.
- Screenshots: only the game's or editor's own windows, never the desktop.
- Code navigation: use the LSP tool (clangd) for definitions, references and call hierarchies where grep would guess.
- Comments: plain, human-readable sentences, and only where the logic is complicated or not obvious. Don't narrate
  what the code does, keep history, or add parenthetical asides. Every public and util function gets a proper
  docstring (`/** ... */`: what it does, its parameters, its result). Fields other code reads (a component's fields
  read by systems, a shared struct's) each get a docstring. Applies to all code written or changed.
- Optimise as you go when it's simple and doesn't change behaviour: take by const reference instead of copying
  (maps, vectors, strings, components), move instead of copy, reserve when the size is known, hoist repeated lookups
  out of loops. Leave larger optimisations for a measured change.
