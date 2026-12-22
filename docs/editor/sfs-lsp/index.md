# Code checks: sfs-lsp

`sfs-lsp` is the engine's language server. Your editor runs it next to clangd,
and merges what both say:

- **Completion and hover for `[[sfs::...]]` attributes.** After `[[sfs::` in a
  class body it lists the field attributes that fit the field's type and
  access (`color` only on `glm::vec3` and `glm::vec4`, `show` only on a private
  field), with argument snippets; in `[[sfs::showIf(` it lists the class's
  `bool` fields. Hovering an attribute shows its docs.
- **sfs-codegen's diagnostics as you type.** For a header sfs-codegen reads (a
  project's `scripts/` headers, and any header with an `[[sfs::...]]`
  attribute), you see the build's warnings and errors before you build, with the
  same text: they come from the same code. A field's
  [enum or struct](../../core/reflection/index.md#value-types-enums-sets-structs-and-lists)
  is looked up among the project's headers (as indexed) and the open one as
  you type it, and `unmarked-value-type`'s fix marks the type in its own
  header. A component call or query term naming a plain struct of the
  project's (`addComponent<Scratch>()` where `Scratch` has no marker) is
  `unmarked-component-use`, whose fix marks the struct `[[sfs::component]]`
  (or `[[sfs::tag]]`, when it has no data) in its header. A struct holding itself or nesting too deep is reported within the
  open header; across headers, the build reports it.
- **Lints of the SFS API and architecture rules**, such as a query term that can
  never match, a system reading another system, a component given its own
  entity, or an old form of the entity API. Several come with a fix, and
  `sfs-lsp --fix` applies fixes across a tree.
- **[House rules](#house-rules)**: SFS's own code style, where a `.sfs-lint`
  file turns them on.
- **[Architecture export](#architecture-export)**: `sfs-lsp --graph` writes
  your game's systems, components and events, and what each one does with the
  others, as JSON.
- **[Formatting](#formatting)**: clang-format, then, where a `.sfs-format`
  file turns them on, SFS's own layout rules (class and definition order,
  blank lines round control blocks), on save and from the command line.
- **Ignoring a warning.** Every warning can be hidden where it's reported with
  an `sfs-ignore` comment, and the code actions insert one for you.

clangd still does everything C++: types, go to definition, rename, compile
errors. sfs-lsp only adds what clangd can't know.

## Rules

Every diagnostic belongs to a rule. The rule's id is the diagnostic's code in
your editor, is printed at the end of sfs-codegen's build lines
(`... [no-script-type]`), and is what `sfs-ignore` names. Errors mean
sfs-codegen can't generate correct code, so they fail the build and can't be
ignored; everything else is a warning.

<!-- sfs-rules:begin -->
| Rule | Tool | Severity | What it says |
| --- | --- | --- | --- |
| `no-script-type` | sfs-codegen | warning | A header codegen reads should declare something it registers: a system, service, game object, mesh source or scriptable object named after the file, or a type marked `[[sfs::component]]`, `[[sfs::tag]]`, `[[sfs::scene_data]]`, `[[sfs::reflect]]` or as an event. Mark the type, or mark a helper header with `sfs-ignore-file(no-script-type)`. |
| `duplicate-type` | sfs-codegen | error | Two types should not have one registered name. Give each type a name of its own. |
| `script-base` | sfs-codegen | error | A script type has at most one base, and it must be one codegen knows. Derive from one engine base or one reflected type. |
| `component-base` | sfs-codegen | error | An `[[sfs::component]]` type should not have a base. Give it the fields itself, or put shared data in a component of its own. |
| `component-not-registered` | sfs-codegen | warning | An unnamed, nested or template type can't be registered as a component. Declare the component as a plain named type at namespace scope. |
| `field-type` | sfs-codegen | warning | The editor can't edit pointer, reference, array or unknown-type fields, so they're skipped. Store a value the editor can edit instead. |
| `entity-field` | sfs-codegen | warning | Entity reference fields belong on components, so they're skipped on other types. Move the field to a component. |
| `unknown-sfs-attribute` | sfs-codegen | warning | An `[[sfs::...]]` attribute should be one the attribute table knows. Fix the name, or remove the attribute. |
| `attribute-target` | sfs-codegen | warning | A field attribute should not be on a type, nor a type attribute on a field. Move the attribute to where it belongs. |
| `attribute-arguments` | sfs-codegen | warning | An attribute's arguments should have the shape it takes. Write them as the attribute table shows. |
| `attribute-field-type` | sfs-codegen | warning | An attribute should only be on the field types it applies to. Remove it, or change the field's type. |
| `show-if-target` | sfs-codegen | warning | `[[sfs::showIf]]` should name a reflected `bool` field of its type. Name one of the type's bool fields. |
| `event-and-component` | sfs-codegen | warning | A type should not be marked both as an event (`[[sfs::event_news]]` and the like) and `[[sfs::component]]` or `[[sfs::tag]]`, since an event is what one system tells another and a component is state; it's taken as an event. Remove one of the two marks. |
| `event-declaration` | sfs-codegen | error | An event type must be declared so the compiler can check it: one event attribute, on a named struct at namespace scope outside inline namespaces; a request naming its success response first, then any `progress =` and `failure =` ones, each an `[[sfs::event_response]]` type in one role; news deriving only from news of its own kind, each base once, and requests and responses deriving from nothing; and no name declared twice differently. An event attribute on an enum or a union is an error too. |
| `scene-data-declaration` | sfs-codegen | error | `[[sfs::scene_data]]` marks data the scene holds one of, so it goes on a named plain struct or class at namespace scope with no base, never on a component, an event, a system, a service, a game object or a scriptable object. |
| `relationship-declaration` | sfs-codegen | error | `[[sfs::relationship]]` marks a component as a relationship, so it goes on a named plain struct at namespace scope with no base, never on scene data or an event, and takes only its options, each once: `on_delete_target = remove` or `delete`, `one_to_one` and `hidden`. |
| `unmarked-value-type` | sfs-codegen | error | A reflected field's struct or enum must be marked `[[sfs::reflect]]` (`struct [[sfs::reflect]] Wave`, `enum class [[sfs::reflect]] Swing`), so nothing reaches the editor and its files unasked. Mark the type, or hide the field with `[[sfs::hide]]`. |
| `ambiguous-type` | sfs-codegen | error | A reflected field's type must name one type: two declared alike where it's looked up (in two headers, say) are an error. Qualify the type, or rename one of them. |
| `value-type-declaration` | sfs-codegen | error | `[[sfs::reflect]]` marks a named plain struct or an enum outside functions and templates: never a type with a base, a template, or one that's also a component, scene data, a relationship or an event. |
| `value-struct-cycle` | sfs-codegen | error | A reflected struct can't hold itself, directly or through other structs and lists, as it would never end. Hold an entity or asset reference instead, or break the cycle. |
| `value-struct-depth` | sfs-codegen | error | Reflected structs nest at most 8 deep, counting the structs a field holds through others and lists. Flatten the data. |
| `component-as-value` | sfs-codegen | error | A component, scene data, event, system, service, game object or scriptable object isn't held by value in a reflected field. Hold an entity reference (or an asset reference for a scriptable object), or move the data into a `[[sfs::reflect]]` struct. |
| `entity-in-struct` | sfs-codegen | warning | A reflected struct can't hold entity references yet, so the field is skipped. Keep the reference on the component, or put a component on each entity it would name. |
| `list-of-list` | sfs-codegen | error | A reflected list can't hold lists. Put the inner list in a `[[sfs::reflect]]` struct and list those. |
| `unmarked-component` | sfs-codegen | warning | A header in a `components` folder should register a component: a type with no base and no marker there is plain data, never registered. Mark it `[[sfs::component]]` (`[[sfs::tag]]` when it has no data), or mark a plain-data header with `sfs-ignore-file(unmarked-component)`. |
| `tag-declaration` | sfs-codegen | error | `[[sfs::tag]]` marks a component with no data, so it goes on a named struct at namespace scope with no base and no data members (hidden ones included), and never with another marker: `[[sfs::component]]`, `[[sfs::relationship]]`, `[[sfs::scene_data]]` or `[[sfs::reflect]]`. |
| `empty-component` | sfs-codegen | warning | A `[[sfs::component]]` with no data members is a tag. Mark it `[[sfs::tag]]` instead. |
| `single-any` | sfs-lsp | warning | An `sfs::Any` group of one component is just that component. Write the component instead. |
| `any-always-met` | sfs-lsp | warning | An `sfs::Any` group that shares a component with the required ones is always met. Remove the group. |
| `duplicate-term` | sfs-lsp | warning | A term list should not name a component twice in one role. Remove the repeat. |
| `excluded-any-member` | sfs-lsp | warning | A member of an `sfs::Any` group should not also be excluded, since it then never matches. Remove it from the group. |
| `matches-nothing` | sfs-lsp | warning | A term list should not require and exclude one component, or exclude every member of its `sfs::Any` group, since it then matches nothing. Keep each component in one role. |
| `second-any` | sfs-lsp | warning | A system takes one `sfs::Any` group, and a second one is ignored at run time. List every alternative in one group. |
| `with-in-register` | sfs-lsp | warning | An `sfs::With` group written in `registerComponent<...>()` or `observe<...>()` is just its components, since neither binds a row. Register or observe the components themselves. |
| `late-register` | sfs-lsp | warning | `registerComponent()` should not run once the system is in a registry, where it's ignored. Register components in `create()`. |
| `hook-mutates` | sfs-lsp | warning | `onEntityAdded()`, `onEntityRemoved()` and `observe` callbacks should change only their own entity's components. Change other entities, and create or destroy entities and systems, in `update()`. |
| `per-entity-map` | sfs-lsp | warning | A system or service should not keep per-entity data in a map or set keyed by entity. Put the data on a component, in a hidden field. |
| `own-entity` | sfs-lsp | warning | A component should not store the entity it's on. Drop the field, and use the entity the system already has. |
| `unknown-attribute` | sfs-lsp | warning | An attribute should be standard C++, an `sfs::` one, or in a vendor's namespace. Fix the name or the namespace. |
| `has-then-get` | sfs-lsp | warning | A component should not be looked up twice, with `hasComponent<T>()` and then `getComponent<T>()`. Use `getComponent<T>()` alone, which gives null when T is missing. |
| `is-alive` | sfs-lsp | warning | `Entity::isAlive()` is gone, because a handle is now valid only while its entity lives. Use `isValid()`, or test the handle with `if (entity)`. |
| `row-lookup` | sfs-lsp | warning | A query loop should not look up a component its row already has. Unpack the row with `for (auto [e, ...] : ...)`. |
| `setup-in-constructor` | sfs-lsp | warning | A system should not set itself up in its constructor. Register components and observers, and set the time step, in `create()`. |
| `component-pointer` | sfs-lsp | warning | `getComponent<T>()` gives a pointer, which is null when T is missing, so it should not be used as a reference. Use `->`, check it for null, and pass what it points to where `T&` is wanted. |
| `filter-in-loop` | sfs-lsp | warning | A loop should not go through a query, or every entity, only to skip the entities that lack a component. Go through a query that lists the component, so the loop only visits those that have it. |
| `unused-row-entity` | sfs-lsp | warning | A query loop should not unpack an entity it never uses. Loop over the components alone, with `T& t` for one or `.components()` for several. |
| `unused-row-component` | sfs-lsp | warning | A query loop should not bind a component it never uses. Require it with `sfs::With<T>`, which lists the same entities, and drop the binding. |
| `row-component-copy` | sfs-lsp | warning | A query loop should not copy a row's component only to read it. Read it in place with `const T&`, or, for a copy it changes, keep it as scratch or use `T&`. |
| `mutable-read` | sfs-lsp | warning | Code that only reads a component or scene data should take it as const: `getComponent<const T>()`, `requireSceneData<const T>()`, a query's `const T` term. Then taking it mutably says the code changes it. |
| `event-handle-outside-create` | sfs-lsp | warning | An event consumer or requester should be made in `create()` (an object's in `onCreate`) and kept as a member, and a handler registered with `on<E>()`, `onRange<E>()`, `onLatest<E>()` or `onLatestRange<E>()` there too. Made anywhere else a handle receives nothing or has no owner, and a handler is refused. |
| `reader-on-component` | sfs-lsp | warning | A component should not hold an `sfs::EventConsumer`, `sfs::EventRequester`, `sfs::EventBroadcast` or `sfs::Responder`, which belong to whoever reads, asks, sends or responds. Keep it in that system, object or job. |
| `response-sent-twice` | sfs-lsp | warning | A response type should be sent by one system or service, the one that consumes its request. Give each one's responses a type of their own. |
| `service-reaches-registry` | sfs-lsp | warning | A Service works on the entities its events hand it and never reaches the registry, the scene or a list of entities. Do work over lists of entities in a System. |
| `service-update-method` | sfs-lsp | warning | A Service has no update or hooks, so this is never called. Do the work in an event handler, or make it a System. |
| `engine-internal` | sfs-lsp | warning | `sfs::detail` is the engine's internals: it changes without notice, and some of it opens what the API keeps closed. Use the public API. |
| `system-lookup` | sfs-lsp | warning | Game code should not look systems up. Use the engine's facilities (`physics()`, `navigation()`, `graphics()`, ...) for engine features; read game state from components and scene data, and send what one part tells another as an event. |
| `keeps-facility` | sfs-lsp | warning | A facility is valid for the step that got it: get it where you use it, and hand workers its snapshots. |
| `reverse-scan` | sfs-lsp | warning | This loop finds who points at an entity. Make the link a relationship (`[[sfs::relationship]]`) and walk `target.relations<R>()`. |
| `ancestor-search` | sfs-lsp | warning | This loop walks up the parents looking for a component. Call `sfs::hierarchy::findAncestor<T>(entity)` instead. |
| `descendant-search` | sfs-lsp | warning | This loop tests what's below an entity for a component or a name. Pass the component to the walk (`descendants<T>()`, `findDescendant<T>()`, `childrenOf<T>()`, `findChild<T>()`), or hold a part found by name in an `[[sfs::part]]` field. |
| `unmarked-component-use` | sfs-lsp | warning | A component call (`addComponent<T>()`, `getComponent<T>()`, a query term...) should name a component, but this names a plain struct of the project's, which isn't registered. Mark the struct `[[sfs::component]]`, or `[[sfs::tag]]` when it has no data. |
| `wall-clock` | sfs-lsp | warning | Game code should not read the wall clock: a run on a fixed frame time would play differently each time. Time gameplay by the `time()` facility's `gameTime()` or `frame()`; `realTime()` only for what follows the player's own time, such as a display's refresh, and diagnostics with `sfs::Stopwatch`. |
| `bad-ignore` | sfs-codegen, sfs-lsp | warning | An `sfs-ignore` comment should name known warning rules in the right form. Fix the comment. |
<!-- sfs-rules:end -->

The sfs-codegen rules are described with [reflection](../../core/reflection/index.md#attributes).
The lints follow.

### Query terms

These read the terms of one `query<...>()` or `observe<...>()` call, or a
system's `registerComponent<T>()` calls in its constructor and `create()`
(together they are its one term list). They follow the rules of
[queries](../../core/ecs/index.md#any-with-and-excluding), so each flags terms that
don't change what's listed, or a list that's always empty. A query alias
(`using Served = sfs::Query<...>;`, in the file or a project header) counts as
the terms it stands for; what's wrong inside it is reported where the list
names it, without a fix, since its terms are written elsewhere.

- `single-any`: `query<A, sfs::Any<B>>()` is `query<A, B>()`. The fix writes `B`.
- `any-always-met`: in `query<A, sfs::Any<A, B>>()` the group is always met.
  The fix removes it.
- `duplicate-term`: `query<A, B, A>()`, or `query<A, sfs::With<A>>()` (a
  `With` member is a required component). The fix removes the repeat; of a
  plain term and a `With` member, the `With` member goes, so the rows keep
  their bindings.
- `excluded-any-member`: in `query<sfs::Any<A, B>, sfs::Excluding<A>>()`, `A`
  never counts. The fix removes it from the group.
- `matches-nothing`: `query<A, sfs::Excluding<A>>()` (or
  `query<sfs::With<A>, sfs::Excluding<A>>()`) is always empty. There's no fix:
  which term was meant is up to you.

A `With` group's members count as required components throughout: in
`query<sfs::Any<A, B>, sfs::With<A>>()` the `Any` group is always met.
Faded text marks the terms the first four rules call redundant. `sfs::Any`,
`sfs::With` and `sfs::Excluding` count when written with `sfs::`, after
`using namespace sfs;` or `using sfs::Any;`, or inside `namespace sfs`; a
game's own `Any` is never taken for SFS's.

### Systems

- `second-any`: a system's second `registerComponent<sfs::Any<...>>()` is
  ignored at run time (it logs an error). List every alternative in one group.
- `with-in-register`: an `sfs::With` group written in a
  `registerComponent<...>()` or `observe<...>()` call's own terms, or in a
  `sfs::Query<...>` written there. Neither binds a row, so the group is just
  its components. A `With` inside a named list the system registers and also
  goes through (`using Entities = sfs::Query<Health, sfs::With<Enemy>>;`,
  `registerComponent<Entities>()`, `getEntities<Entities>()`) is what it's
  for, and isn't flagged. The fix unwraps the group in place
  (`registerComponent<A>()`, `observe<A, B>(...)`, `sfs::Query<A, B>`); a
  `registerComponent<sfs::With<A, B>>()` statement becomes one statement per
  component, each on its own line, as the codebase registers several. The
  group is faded.
- `late-register`: `registerComponent()` in `update()`, `lateUpdate()`,
  `render()`, `onEntityAdded()`, `onEntityRemoved()` or an `observe` callback
  does nothing: the system's entities are already set. Register in
  `create()`.
- `hook-mutates`: `onEntityAdded()`, `onEntityRemoved()` and `observe`
  callbacks run while the registry's lists are being updated. They may add
  components to their own entity or remove them (as
  [the ECS docs](../../core/ecs/index.md) describe, and `TransformSystem`
  does), but changes to other entities, and creating or destroying entities and
  systems, belong in `update()`. Relating, unrelating and clearing a
  [relationship](../../core/relationships/index.md)'s sources
  (`addRelation`, `removeRelation` on an entity, `clearRelations` on the
  registry) change the other end's lists too, so they're flagged
  even on the hook's own entity.
- `per-entity-map`: a system's or [service](../../core/services/index.md)'s
  member that's a map or set keyed by `sfs::Entity` or its id. Per-entity
  data goes on a component, in a hidden field.
- `own-entity`: `state.entity = entity`, where `state` is a component of
  `entity`. A component doesn't store the entity it's on: systems are given it.

### Entity API

These flag the entity API's old forms and the lookups it makes unnecessary:
`getComponent<T>()` gives a pointer (null when T is missing), a handle is valid
only while its entity lives, a query's rows unpack its components (so a loop
lists the components it needs rather than skipping entities without them),
code that only reads a component takes it const, and a system sets itself up
in `create()` (see [the ECS docs](../../core/ecs/index.md)). Each
fix is exact on the code it rewrites; where one can't be written safely, the
warning stands without it.

| Rule | Reported for | Fix |
| --- | --- | --- |
| `has-then-get` | `E.hasComponent<T>()` (or `R->hasComponent<T>(E)`) as an `if` or `while` condition, a `&&` operand or a ternary's condition, then `E.getComponent<T>()` in the code that runs only when it's true; or `if (!E.hasComponent<T>()) return;` (or `continue`, `break`) then a lookup later in the block. `E` is a name or a chain of fields, not assigned in between. Not where a component being removed can still be looked up but `hasComponent` says no: inside `onEntityRemoved()`, an `observe` removed callback, or what runs as an excluded component goes (an `observe` added callback of terms with an `Excluding<...>`, or `onEntityAdded()` of a system registering one) | `has ? &get : nullptr` becomes the lookup alone; `if (E.has<T>()) S` becomes `if (T* t = E.getComponent<T>()) S`; `if (E.has<T>() && REST)` (the test first, or after `E.isValid()`) becomes `if (T* t = E.getComponent<T>(); t && REST)`; the early-out becomes `T* t = E.getComponent<T>(); if (!t) return;` (dropping `!E.isValid()`), only when the test comes first or after `!E.isValid()`, so the lookup never runs ahead of a term that cut the condition short. The lookups read `t` (`t->`, `t`, `*t`); a guarded `T& x = E.getComponent<T>()` lends its name. The name is T's in lower camel case without `Component` (`sfs::TransformComponent` gives `transform`); no fix when it's taken |
| `is-alive` | `X.isAlive()` where `X` is declared `sfs::Entity` in the file (a parameter, local or field of a class in the file) or paired with `X.isValid()`; `R->isAlive(E)`. A game type's own `isAlive()` isn't touched | `X.isValid() && X.isAlive()` and `!X.isValid() \|\| !X.isAlive()` lose the second test; `X.isAlive()` becomes `X.isValid()`; `R->isAlive(E)` becomes `R->isValid(E)`. `X.isValid() && !X.isAlive()` (a handle that was an entity, now dead) becomes `X != sfs::Entity{} && !X.isValid()`; under an earlier validity test (an `if`, or an early-out) it's reported for a hand fix, since the renamed test would never hold |
| `row-lookup` | in `for (DECL v : RANGE)` over `query<Terms>()`, `getEntities<Terms>()`, a system's `getEntities()` (its `registerComponent` terms read from the file) or a typed hierarchy walk (`hierarchy::childrenOf<Terms>(e)`, `hierarchy::descendants<Terms>(e)`, whose rows are a query's), a lookup on `v` of a component its row has (aliases expanded). A typed system list's rows also have every term the system registers, and a row has its `sfs::With` members without binding them. A loop over a list variable, or over a helper's list (a function of the file without parameters returning `const std::vector<sfs::Entity>&` whose body is only `return` of such a call: a member of the loop's class, or a free function the class doesn't hide), is reported without a fix. The variable must be the list itself: one declared in the same function as a const reference or a view (`auto`, `sfs::QueryView<...>`), not assigned, address-taken or passed on before the loop; a copy isn't a row loop | the header becomes `for (auto [v, a, b] : RANGE)`, binding the row in term order, or, when the body reads `v` only in the lookups that go, the components alone as `unused-row-entity` writes them (`for (A& a : RANGE)`, `for (auto [a, b] : RANGE.components())`) (`getEntities()` asks for the terms used: `getEntities<A, B>()`; a typed system list gains the registered terms used: `getEntities<A>()` becomes `getEntities<A, B>()`; a `With` member used leaves its group, a group left empty going, and joins the end of the list: `query<A, sfs::With<B>>()` becomes `query<A, B>()`, with no fix for one written in an alias or a `Query` list); a C++20 init-statement stays; a `T& name = v.getComponent<T>()` lends its name and goes; other lookups read the binding (an `Any` member's is a pointer). Not when `v` is assigned or its address taken, a lookup is in a lambda, or a name is taken; nor for a by-value `v` passed to a call or given a component (a row's entity is a const reference) |
| `setup-in-constructor` | `registerComponent<...>()`, `observe<...>(...)` or `setTimeStep(...)`, unqualified or through `this`, in a system's constructor | the calls (with the comments above and beside them) move, in order, to the start of `create()`; with none, one is made: `void create() override;` in the class's `protected:` section and its definition where the constructor is. A constructor left empty, with no parameters, initialisers or other constructor, goes with its declaration (and the comments above it). It edits the header and the `.cpp` together. No fix for a call in a nested block, lambda or condition, a call naming a constructor parameter or a local declared before it, a class template, or a `create()` in a third file |
| `component-pointer` | the reference forms: `.member` after the lookup, `&` before it, a reference bound to it, a `T x =` copy of it, the whole component assigned (`E.getComponent<T>() = v`); and a lookup passed to a call that sfs-lsp can see takes `T&` at that place (found by name and argument count in the file and its `"..."` includes), which also catches an overload taking a pointer beside the `T&` one that a pointer would quietly pick. A callee taking `T*`, a generic one, or one it can't find gets no warning | `.f` becomes `->f`; the `&` goes; `T& x = ...` becomes `T* x = ...` with `x`'s uses rewritten (`x.` to `x->`, `&x` to `x`, others `*x`), not when a lambda copies `x`; `T x = ...` becomes `T x = *...`; `= v` becomes `*E.getComponent<T>() = v`. A lookup passed to a call has no fix: check the pointer and pass what it points to. Returns are left to the compiler |
| `filter-in-loop` | a loop over what `row-lookup` reads as a row, or over every entity (`entities()` of a registry or scene: a name ending in `registry` or `scene`, or `scene()`), that skips the entities without a component `T` its rows don't have (a typed system list's include the system's registration; one whose registration can't be read isn't reported). It's reported on the loop's `for`, so an `sfs-ignore` beside or above the loop hides it. Either the whole body is one `if`, with no `else`, that runs only when the loop's own entity has it: `if (T* t = v.getComponent<T>())`, `if (T* t = v.getComponent<T>(); t && REST)`, or `v.getComponent<T>()` or `v.hasComponent<T>()` (or `!= nullptr`) as `&&` operands; or the body is a block that opens with lookups of `v` (`const T* t = v.getComponent<T>();`) and then `if (...) continue;` with `!t`, `t == nullptr`, or a negated lookup or `hasComponent` among its `\|\|` operands. Every such component is named. The operands evaluated before the last such test must be free of side effects (no assignment, `++`, `--`, `new` or call but an entity's lookups and tests), since they run for the entities a query naming it leaves out. `v` may be a structured binding's first name. Not for a list that isn't a query (a parameter, a braced list, a query view's own `entities()`, another type's), a body doing anything else before the test, a lookup on another entity, an `sfs::expect`ed lookup, a test that skips the entities that have a component, nor when the body adds or removes one of them (written there: a call that does it out of sight isn't seen; a relationship R's `addRelation<R>`, `removeRelation<R>` and `clearRelations<R>` change R, at both ends), nor, for a lookup (not `hasComponent`), where a component being removed can still be found, as for `has-then-get`. A list written in the loop is told to take `T`; a shared one (a helper's or a variable's) or a system's own, to go through a query that also lists it. Over every entity the message says to check the loop doesn't need entities not yet added to queries | only for one component, tested alone by the one-`if` form, over a `query<Terms>()` or typed hierarchy walk written in the loop: `T` joins the terms (`query<Terms, T>()`, or `query<T>()` for an empty list), the `if` goes and its body becomes the loop's. A pointer `t` the condition declared becomes the row's binding (`for (auto [v, a, t] : ...)`, or `, t` added to a structured binding; without `v` when the body left doesn't read it, as `unused-row-entity` writes it): `t->` becomes `t.`, `*t` becomes `t`, other uses `&t`. Not when `t` is assigned, its address taken, used in a lambda or redeclared, a `const T*` is passed on, a comment would go, the body has a raw string or a continued line (re-indenting would change them), or a name is taken. A C++20 init-statement stays. No fix over a helper's or a variable's list, a system's own list (its terms can only narrow what it registered), or every entity |
| `unused-row-entity` | a loop over what `row-lookup` reads as a typed row (not a system's own `getEntities()`, whose rows bind nothing) that unpacks it as `[v, components...]` (any `auto` qualifier, the row's number of names) and never reads `v` in its body: no token spelled `v` anywhere in it, lambdas, macro arguments, `sizeof` and `decltype` included (a member named alike, `x.v`, doesn't count). `_` is a name like any other. Reported on `v`, which fades; the message shows the loop's own form (`T& t`, or `.components()`). Not seen: a parenthesised range, or a `.components()` one | one required component: `for (T& t : RANGE)` (`const T&` for a `const T` term), which the row converts to; several, or an `Any` member: `v` leaves the binding and `.components()` follows the range, `for (auto [a, b] : RANGE.components())`, when the range is the list's call or a variable holding its view (`auto`, `sfs::QueryView<...>`); no fix over a helper's list or a vector |
| `unused-row-component` | a range-for over a `query<Terms>()` or `getEntities<Terms>()` written in the loop (`.components()` or not), unpacked as `[e, a, b]` or `[a, b]`, whose row binds a required component, written in the loop's own terms, that the body never uses: no token spelled as its name (lambdas, macro arguments and definitions, `sizeof` and `decltype` included, as for `unused-row-entity`), nor a lookup of it on the loop's entity (`row-lookup`'s). Reported on the name, which fades. Not for an `Any` member (bound as a pointer, and a different filter), a lone `T& t`, terms named through a `Query` alias or a list held in a variable, a system's untyped `getEntities()` or a hierarchy walk; nor when the row would be left binding nothing the body uses (`for (auto [e, a] : ...)` using neither is `unused-row-entity`'s). A term in a `Query` list written in the loop's terms is reported without a fix | the term moves into the list's `With` group (`query<A, sfs::With<C>, B>()` becomes `query<A, sfs::With<C, B>>()`), or is wrapped in one in place (`query<A, sfs::With<B>>()`), `const` dropped, `With` spelled as the list's other groups are, else as the file writes them (`sfs::With` unless SFS's is visible unqualified and the file never qualifies a group); its name leaves the binding: `[e, a]` keeps the rest, a `.components()` row left with one required component binds it alone (`for (A& a : registry->query<A, sfs::With<B>>())`), and a row left with its entity alone goes through entities (`for (const sfs::Entity& e : ...)`). One term a fix, so a row with several fixes them a pass at a time, each joining the same group |
| `row-component-copy` | a loop over a query's view or a typed walk (written in the loop, or a variable holding the view; not a `const std::vector<sfs::Entity>&`) of exactly one required component (`With` and `Excluding` groups aside; no `Any` member) whose loop variable copies it, `T t` or `const T t` (the row converts to `T`). Not for `auto` (that's the row), a reference, the entity or another type. A copy the body may write (an assignment, `++`/`--`, a member call, `std::move`, a call argument, `>>`, a subscript, `&`, a reference bound to it) may be scratch on purpose: it's reported without a fix, saying to keep it as scratch or use `T&`, and not at all for a `const T` term, whose rows can't be written. Reported on `t` | for a copy that was const or that the body only reads (each use reads it as `mutable-read` does): `const T& t`. It then sees later changes to the component made another way in the body, where the copy kept the old value |
| `mutable-read` | a component or scene data taken mutably that the code only reads. A `getComponent<T>()` (on an entity or a registry) or `requireSceneData<T>()` used where it's made (`E.getComponent<T>()->x`, `requireSceneData<T>().x`, a test), or held in one variable declared by it (a pointer: `T* p`, `auto* p`, `auto p`, a condition's or init-statement's; for scene data a reference: `T& d`, `auto& d`), whose every use in its scope reads; one held as `const T*` already is always reported (unless a `const_cast` is in its scope). A range-for over a `query<Terms>()` or `getEntities<Terms>()` written in the loop (`.components()` or not) whose row binds a required component or an `Any` member by name (`[e, a, b]`, `[a, b]`) or alone (`T& t`, `const T& t`) that the body only reads (an `Any` member it never uses included; a required component it never uses is `unused-row-component`'s); terms named through a `Query` alias, a list held in a variable, a helper's list, a system's untyped `getEntities()` and the hierarchy walks aren't seen, nor, in a project, a term that isn't a component its scripts declare, a class of the file or an SFS type (it may be an alias sfs-lsp can't see). A use reads when, through parentheses, a branch of `?:`, `->` or `*` on the pointer and `.` on the component and its members, it's tested (the pointer: a condition, `!`, `==`, `!=`, `&&`, `\|\|`, the first argument of `sfs::expect`), an operand (not `>>`, nor the left of `<<`), a condition or index, returned by copy or const reference, a copy's or a const reference's initialiser (not a span), the right of an assignment, a range read by copy or const reference, an argument of a std or glm maths function that only reads (`std::min`, `std::max`, `std::clamp`, `std::abs`, `glm::length`, `glm::dot`, ...), a `static_cast` to a value, or a member's `size()`, `empty()`, `contains()`, `count()` or `length()`; or an `auto&` bound to it whose own uses read. Anything else counts as a write: an assignment, `++`/`--`, a call or argument it can't see into (macros too), `&`, a subscript, `->` on a member, a capture by name, the pointer copied or returned, a redeclared name | `getComponent<const T>()` or `requireSceneData<const T>()`, and the variable's type `const T*` or `const T&` (`const auto*`, `const auto&`; a plain `auto` pointer deduces it); the term becomes `const T` (an `Any` member inside its group, `Any<const A, B>`), and a lone `T& t` becomes `const T& t`. A const term still matches what a system registered (`registerComponent<T>()`), and lists the same entities as a mutable one |

`has-then-get`, `row-lookup`, `unused-row-entity` and `unused-row-component`
fade the code they call redundant; `is-alive` and `component-pointer` strike out the old form.

### Events

These check how you declare and use [events](../../core/events/index.md).
None has a fix. Mistakes the compiler already catches aren't linted: sending,
reading or asking for a type that has no event attribute is a compile error,
and so is responding with a type the request doesn't name in that role.

- `event-declaration` (an error): an event type the engine can't be told the
  kind of. Give each event one attribute, on a named struct at namespace
  scope:

  ```cpp
  // Wrong: two kinds at once. Keep the one that says what it is.
  struct [[sfs::event_news, sfs::event_response]] EnemyDiedEvent {};

  // Wrong: PathRequest names a type that isn't a response.
  struct PathPoint { glm::vec3 position; };
  struct [[sfs::event_request(PathPoint)]] PathRequest { glm::vec3 goal; };

  // Wrong: the success response comes first, then the named roles.
  struct [[sfs::event_request(failure = PathFailedResponse,
                              PathFoundResponse)]] RouteRequest {};
  ```

  A request names its success response first, then, if it has them, its
  `progress =` and `failure =` responses, in either order, each a different
  type. It also catches a role misspelt or given twice, an event nested in a
  class or a function, a template or unnamed event, an event in an inline
  namespace, news deriving from news of another kind, from one base twice or
  from itself, a request or response that derives from an event (or that an
  event derives from), and one name declared twice in two different ways. An
  event attribute on a field is caught on components and script types (the
  types the editor reads fields of). An attribute on an enum isn't checked,
  so make sure every event is a struct. Your editor shows the problems within
  one header as you type; the build checks all of a module's headers
  together.
- `event-handle-outside-create`: a consumer or requester made, or a handler
  registered, where it can't work. A system or a service registers its
  handlers and makes its handles once, in `create()` (or a helper that
  `create()` calls): handlers with `events().on<E>()` and its siblings, and
  its own `consumer<E>()` and `requester<R>()`, kept as members:

  ```cpp
  void DamageSystem::update(double dt)
  {
    // Wrong: made every frame, and refused outside create().
    for (const HitEvent& hit : consumer<HitEvent>().read())
      applyDamage(hit);
  }

  // Right: made once, kept as a member, read every frame.
  void DamageSystem::create() { m_hits = consumer<HitEvent>(); }
  void DamageSystem::update(double dt)
  {
    for (const HitEvent& hit : m_hits.read())
      applyDamage(hit);
  }
  ```

  It's reported when a system makes a handle or registers a handler in
  `update()`, `lateUpdate()`, `render()`, `onEntityAdded()`,
  `onEntityRemoved()`, an `observe` callback, an event handler (a lambda
  given to `on<E>()`, `onResponse()` and the like), its constructor, its
  destructor or a member's initialiser: there the engine refuses it. It's
  reported too when a system makes a consumer or requester through
  `registry->events()`, which gives it no owner (a handler registered through
  `events()` is right: it names its owner). A game object makes its handles
  and registers its handlers with `scene().events()` in `onCreate()`; made in
  `onUpdate()`, `onDestroy()` or another callback, a handle has no owner and
  a handler is refused. A service's handles are checked as a system's:
  one made in an event handler, its constructor, its destructor or a member's
  initialiser is reported. And a handle made in the right place but not
  kept (held by a local, or never stored) is dropped when the function
  returns, so it receives nothing. A handler registration returns nothing:
  its owner keeps it, so there's nothing to store.
- `reader-on-component`: a component that holds an `sfs::EventConsumer`,
  `sfs::EventRequester`, `sfs::EventBroadcast` or `sfs::Responder`, even
  inside a container. A component is an entity's state; the handle belongs to
  the system or object that reads, asks, sends or responds:

  ```cpp
  // Wrong: the consumer is the AI system's, not each enemy's.
  struct [[sfs::component]] EnemyBrain
  {
    sfs::EventConsumer<NoiseEvent> heard;
  };
  ```

  Keep the consumer as a member of the system, and put what each enemy
  remembers (the last noise it heard) on the component.
- `response-sent-twice`: one response type sent by two systems (or
  services). A response type belongs to the system or service that consumes
  its request, so a requester knows who answered:

  ```cpp
  // In NavigationSystem and in FlightSystem: two senders of one type.
  responder.respond(PathFoundResponse{path});
  ```

  Every way of responding counts: a responder's `respond()`, `progress()`
  and `fail()`, and a request consumer's by entity
  (`m_paths.fail(entity, PathFailedResponse{})`), with the type named
  (`respond<PathFoundResponse>(entity, {})`) too. A failure type shared by
  two requests is fine when one system serves both; two servers each give
  theirs a type of its own, so a watcher of the type knows who answered.

  Give each system's responses a type of its own (`PathFoundResponse` and
  `FlightPathFoundResponse`). A service's responses count as that service's.
  Responses a job or a free function sends count as sent by its file's
  system or service, when the file has just one. It looks at every script of
  the project, so the second sender may be in another file.

### Services

A [service](../../core/services/index.md) works on the entities its events
hand it. The compiler already stops most of what it can't do (a query, a
`registry->`, a consumer without a handler, `override` of `update()`); these
catch the rest.

- `service-reaches-registry`: a service's member, constructor or method
  parameter, or local (in its methods and their lambdas) whose written type
  holds an `sfs::Registry` or `sfs::Scene` (by pointer, reference or value, or
  wrapped, as `std::unique_ptr<sfs::Scene>`), or an `sfs::QueryView<...>`
  handed in. Handing a service the registry, the scene or a list gives it
  what only a System goes through: do work over lists of entities in a
  System. An `auto` local's type isn't written, so it isn't seen.

  ```cpp
  class SquadService : public sfs::Service
  {
  public:
    // Wrong: a service never reaches the scene.
    explicit SquadService(sfs::Scene& scene);
  };
  ```

- `service-update-method`: a service declaring `update()`, `lateUpdate()`,
  `render()`, `onEntityAdded()` or `onEntityRemoved()`. A service has none of
  them (with `override` it doesn't compile; without, nothing calls it). Do
  the work in an event handler, or make it a System.

### Engine internals

- `engine-internal`: a name in `sfs::detail` in a project's code, written
  `sfs::detail::...` or `::sfs::detail::...` (or `using namespace
  sfs::detail;`, or a namespace alias of it), or `detail::...`
  where SFS's names are visible (after `using namespace sfs;`, or inside
  `namespace sfs`). `sfs::detail` is the engine's internals: it changes
  without notice, and some of it (`sfs::detail::EntityAccess`) opens what the
  API keeps closed. Use the public API. The SFS tree itself (a root with
  `.sfs-engine`) isn't a project, so it isn't checked.

### Facilities

The engine's features come from its
[facilities](../../runtime/facilities/index.md) (`physics()`,
`navigation()`, `graphics()`, ...), never a system lookup:

- `system-lookup`: a call named `getSystem`, `tryGetSystem`, `hasSystem`,
  `forEachSystem` or `renderSystem` (StandardScene's, for its host), with or
  without template arguments, made on a registry or a scene (`registry->`,
  `m_scene->`, `scene.`, `scene()`) or on nothing (the class's own), anywhere
  in a project's code: systems, services, game objects, scenes, utils and UI
  alike. A game's own `inventory.hasSystem()` isn't one. Engine features
  come from the facilities; game state from components and scene data; and
  what one part tells another goes by [event](../../core/events/index.md).
  Lookups are for hosts and tools: the SFS tree (the engine, the editor and
  their tests) isn't a project, so it isn't checked.
- `keeps-facility`: a data member, static ones included, whose type (or a
  template argument of it) is one of SFS's facilities (`sfs::facility::X`,
  `facility::X` where SFS's names are visible, or a name brought in by
  `using namespace sfs::facility;`, `using sfs::facility::X;` or an alias),
  in a class deriving from `System`, `Service`, `GameObject` (a
  `ui::Layer` included) or `Scene`, or in a component. A facility is valid for the step
  that got it: get it where it's used (a local, a parameter), and hand
  workers what it gives out to share (a physics snapshot, the planning
  scheduler). A plain struct a util takes (a world of facilities for one
  check) isn't flagged.
- `wall-clock`: a read of the wall clock anywhere in a project's code:
  `now()` on a `std::chrono` clock (`steady_clock`, `system_clock`,
  `high_resolution_clock`, any clock whose name ends in `_clock`, however
  it's qualified), on the engine's name for the steady clock
  (`PlanScheduler::Clock`, `StepClock::Clock`) or on the file's own alias of
  either (`using Ticks = std::chrono::steady_clock;`, or a typedef); SDL's
  `SDL_GetTicks()`, `SDL_GetTicksNS()` and `SDL_GetPerformanceCounter()`; and
  the C library's `clock_gettime()`, `gettimeofday()`, `timespec_get()`,
  `std::time()` and `std::clock()` (a bare `time()` only when it's given an
  argument, and a bare `clock()` never, as a game may name its own so: the
  facility's `time()` takes none). An alias in another file isn't seen.
  Game code times itself by the
  [`time()` facility](../../runtime/facilities/index.md#time):
  game time for gameplay, real time (`realTime()`) only for what follows the
  player's own time, such as a UI's blink or a display's refresh; a planning
  job's deadline is in game seconds (`nav::PlanScheduler::Deadline::in()`). A
  [fixed-frame run](../../runtime/headless/index.md) makes all of them the
  same in every run; a wall-clock read isn't. How long something took, for a
  log line or a profile, is `sfs::Stopwatch`'s (or `SFS_PROFILE_SCOPE`). A game's
  own `Clock::now()` or `schedule.now()` isn't flagged. Where the wall clock
  is really meant (a report's date), say so with
  `// sfs-ignore(wall-clock): <why>` (or `sfs-ignore-next-line`). The SFS tree
  isn't a project, so the engine's own clocks aren't checked.
- `system-reads-system` is retired: `system-lookup` covers it. Its name stays
  reserved (names are never reused), so an `sfs-ignore` naming it is a
  `bad-ignore`.

### Relationships

A link between two entities that code reads from either side, or that must end
when its target goes, is a [relationship](../../core/relationships/index.md):
the engine keeps both sides, so nothing has to search for the reverse.

- `reverse-scan`: a range-for over a query's rows (`query<...>()`,
  `getEntities<...>()`, or a variable or parameter holding one, `auto` or
  `sfs::QueryView<...>`) or a list of entities (a `std::vector<sfs::Entity>`
  or `std::span` of them, the registry's or a query's `entities()`, a
  system's own `getEntities()`) that only finds the entities whose entity
  field points at one from outside the loop, and returns, keeps, collects or
  counts them. Lists of `sfs::EntityView` count too, and a scene's
  `scene().query<...>()` is a query. The loop's entity is an unpacked row's
  first name, or a variable declared `sfs::Entity` or `sfs::EntityView` (or
  `auto` over a list of entities). Its body is lookups of that entity
  (`const Ride* ride = e.getComponent<const Ride>();`) and `if (...)
  continue;` filters free of side effects, then either an `if`, with no
  `else`, whose condition (or one of its `&&` operands) is the test, or
  `if (...) continue;` on the test's `!=` (alone or among `||` operands)
  followed by more lookups and filters, then the steps. The test compares
  (directly, or both sides' `getId()`) a field of the row's component (a
  binding, a pointer set from a lookup of the loop's entity, or the lookup
  itself: `ride.mount`, `ride->mount`, `e.getComponent<Ride>()->mount`), or a
  helper of the file given the loop's entity that returns a field of a
  component it looked up (`mountOf(e)`), with an entity from outside the
  loop: a variable, parameter or field declared `sfs::Entity` or
  `sfs::EntityView`, or a field of one (`this->m_mount`, `event.mount`)
  declared so in a class of the file or in the header of the variable's
  type. The steps are only `return e;` or `return true;`, `found = e;` or
  `found.push_back(e);` (also `emplace_back`, `insert`, `push`, `emplace`)
  into something from outside the loop, a count (`++count`, `count += 1`),
  an assignment to the link the test read (`lock->holder = {};`), and
  `break;`. An `if` that only filters may hold that shape in turn. It's
  reported on the comparison:

  ```cpp
  sfs::Entity riderOf(sfs::QueryView<Riders> riders, const sfs::Entity& mount)
  {
    for (auto [rider, ride] : riders)
      if (ride.mount == mount) // reverse-scan
        return rider;

    return {};
  }
  ```

  Declare `Ride` as `struct [[sfs::relationship(one_to_one)]] Ride {};`, add
  it with `rider.addRelation<Ride>(mount)`, and the loop becomes
  `mount.relation<Ride>()`. A loop that reads a relationship's other end
  already, through `e.target<R>()` or `e.relation<R>()`, is told to walk
  `target.relations<R>()` (or read `target.relation<R>()` for a
  `one_to_one`) instead. Not reported: a comparison with
  the loop's own entity, with a non-entity value or with another field of the
  row; a loop that does anything else per row or on the match, has an
  `else`, or returns something other than the row's entity; a lookup on
  another entity; a hierarchy walk (`hierarchy::childrenOf(e)`), a braced
  list or a map. A plain entity field that's a task's orders, a record or a
  transient pick has no reverse to look for, so it isn't one.

### Hierarchy searches

The [hierarchy](../../core/hierarchy/index.md)'s finders take a query's terms,
so a walk never needs to test each entity itself.

- `ancestor-search`: a `for` or `while` loop that steps an entity up to its
  parent (`at = sfs::hierarchy::parentOf(at)`) and tests it on the way
  (`at.hasComponent<T>()`, `at.getComponent<T>()` or `at.matches<...>()`, in
  the loop's condition or body). It's reported on the loop:

  ```cpp
  for (sfs::Entity at = hit; at.isValid(); at = sfs::hierarchy::parentOf(at))
    if (at.hasComponent<Enemy>()) // ancestor-search, on the loop
      return at;
  ```

  `sfs::hierarchy::findAncestor<Enemy>(hit)` gives the entity itself or its
  nearest ancestor with an `Enemy`. Not reported: a walk that tests nothing
  (counting the depth) or tests another entity, or a `parentOf` that isn't
  SFS's.
- `descendant-search`: a range-for over `sfs::hierarchy::descendants(e)` or
  `childrenOf(e)`, given no terms, whose first step tests the loop's entity
  for a component: an `if` with no `else` whose condition does, or a lookup
  (`Rotor* rotor = node.getComponent<Rotor>();`) followed by an `if` with no
  `else` (`if (!rotor) continue;`, `if (rotor && ...)`). It's reported on the test, and told to pass the component to the
  walk: `descendants<T>(root)` or `childrenOf<T>(e)` for each match,
  `findDescendant<T>(root)` or `findChild<T>(e)` for the first. A test of the
  entity's `NameComponent` (a part found by its name) is told to hold the part
  in an entity field set in the prefab, `[[sfs::part("Name")]] sfs::Entity
  part;`, instead. Not reported: a walk given terms, one whose first test has
  an `else` (it handles two kinds), one that tests another entity, or one that
  does anything else first.

### Attributes outside codegen

- `unknown-attribute`: an unscoped attribute that isn't standard C++, with a
  did-you-mean fix (`[[nodiscrad]]`), and an sfs attribute written without its
  namespace or under a misspelt one (`[[hide]]`, `[[sf::hide]]`). Vendor
  attributes (`gnu::`, `clang::`) aren't checked.

## sfs-ignore

A comment hides the warnings of the rules it names:

```cpp
#pragma once
// sfs-ignore-file(no-script-type)

auto& spawns = registry->getSystem<SpawnSystem>(); // sfs-ignore(system-lookup): until spawning moves to events

// sfs-ignore-next-line(own-entity)
state.entity = entity;
```

| Form | Hides |
| --- | --- |
| `// sfs-ignore(rule, ...)` | the rules' warnings on the comment's own line (a trailing comment) |
| `// sfs-ignore-next-line(rule, ...)` | the rules' warnings on the line after the comment |
| `// sfs-ignore-file(rule, ...)` | the rules' warnings anywhere in the file; by convention below `#pragma once` |

- The directive is the first thing in the comment (`//` or `/* */`). An
  optional `: reason` after the list is for readers; the tools ignore it.
- A warning belongs to the line its underline starts on.
- Every directive names at least one rule: there is no blanket form.
- Errors can't be ignored, and neither can `bad-ignore`.
- A malformed comment is a `bad-ignore` warning: an unknown rule (with a fix
  when it's a typo), a misspelt directive (`sfs-ignore-nextline(...)`, with a
  fix), an empty list, an error rule, an unclosed list, or `sfs-ignore(...)`
  alone on its line (it covers only its own line: the fix makes it
  `sfs-ignore-next-line`).
- sfs-codegen honours the same comments in the headers it reads, so the build
  stays quiet too.

In your editor, the code actions on a warning offer **Ignore <rule> on this
line**, which adds an `sfs-ignore-next-line` comment above the line (or adds the
rule to one that's there), and **Ignore <rule> in this file**, which adds an
`sfs-ignore-file` comment below `#pragma once` (or adds the rule to it).
Inside the comment's parentheses, completion lists the rules, those reported
where the comment applies first, and hovering a rule shows what it's for.

## House rules

The house rules check SFS's own code style, which games built on SFS may share.
They're off unless a tree turns them on with a `.sfs-lint` file; the SFS source
tree has one at its root. They're warnings like any other, so `sfs-ignore`,
`disabledRules` and `--disable` work on them, and their fixes are offered in
your editor and applied by `sfs-lsp --fix`.

<!-- sfs-house-rules:begin -->
| Rule | What it says |
| --- | --- |
| `constexpr-name` | A `constexpr` variable should be named in UPPER_SNAKE_CASE. Rename it (`kMaxItems` becomes `MAX_ITEMS`), and make a value someone may want to tune authored data instead. |
| `nested-ternary` | A ternary should not be nested inside another, though two kept apart are fine. Work the inner one out into its own named variable first, and use that in the outer ternary. |
| `else-after-return` | An `else` should not follow a branch that ends in `return`, `continue`, `break` or `throw`. Drop the `else` and write its code after the `if`, so the main path isn't nested. |
<!-- sfs-house-rules:end -->

### .sfs-lint

```
# The house style, for everything under this folder.
include: house
disable: nested-ternary
```

- sfs-lsp looks for `.sfs-lint` the way clangd looks for `.clangd`: in the
  file's folder, then in each folder above it. The nearest one wins, alone:
  files are never merged. A folder of code that isn't yours (a vendored
  library) can turn the house rules off with a `.sfs-lint` of its own that
  doesn't include them.
- Each line is `key: value`, and `#` starts a comment. `include: house` turns
  the house rules on. `disable: rule, ...` turns warning rules off for the files
  under it, house rules or any other; errors and `bad-ignore` can't be turned
  off.
- A key, rule set or rule it doesn't know is skipped with a warning
  (`sfs-lsp: <file>:<line>: unknown key 'size'`) in the server's log, or on
  stderr for `--check` and `--fix`.
- A change to the file counts at the next check: there's nothing to restart.

### constexpr-name

```cpp
// Wrong
constexpr int kMaxEnemies = 8;
constexpr float spawnDelay = 2.0f;

// Right
constexpr int MAX_ENEMIES = 8;
constexpr float SPAWN_DELAY = 2.0f;
```

Keep `constexpr` to a minimum: a value someone may want to tune is authored
data (a component's field, or a
[ScriptableObject](../../core/assets/index.md)), not a constant. One that must
stay is named in UPPER_SNAKE_CASE. The new name drops a `k` prefix, splits
words where the case changes, keeps an acronym whole (`kHTTPPort` becomes
`HTTP_PORT`) and keeps digits with the word before them (`kVec3Size` becomes
`VEC3_SIZE`).

The fix renames the constant and its uses, for a constant only its own file
can see: one in a function, or one at namespace scope in a source file (not
`extern`). A constant declared once in each branch of an `#if` is one constant:
every branch's declaration is renamed with it, even in branches this build
doesn't compile. A header's constant, or a class's, may be used in other files, so the
warning names the new name and leaves the renaming to clangd's rename. There's
no fix either when the new name is already used in the file, or when a use
can't safely be renamed with it: one its own namespace qualifies
(`spawning::kMaxEnemies`), one in a macro, or the name declared again where the
constant is seen. Members of that name (`wave.kMaxEnemies`) and names another
scope qualifies (`Wave::kMaxEnemies`) aren't the constant, and stay as they
are, as do comments that mention the old name.

### nested-ternary

```cpp
// Wrong
const float speed = running ? (tired ? 4.0f : 8.0f) : 1.0f;

// Right
const float runSpeed = tired ? 4.0f : 8.0f;
const float speed = running ? runSpeed : 1.0f;
```

A ternary inside another one's condition or branches, in parentheses or not,
and however deep (`a ? heal(b ? 1 : 2) : 3`). Two side by side
(`(a ? 1 : 2) + (b ? 3 : 4)`) are fine, and so is one in the body of a lambda
inside another. There's no fix: the inner value needs a name only you can give
it.

### else-after-return

```cpp
// Wrong
if (!target)
{
  return;
}
else
{
  attack(target);
}

// Right
if (!target)
{
  return;
}

attack(target);
```

An `else` after an `if` branch that always ends in `return`, `continue`,
`break` or `throw`: as its last statement, or in every branch of an
`if`/`else` it ends with. Handle the case and leave, so the main path isn't
nested. Not for `if constexpr`, whose `else` decides what's compiled, nor for
an `if` that isn't directly in a block.

The fix removes the `else` and its braces, and moves its code after the `if`,
one level less indented, with a blank line above it. An `else if` becomes an
`if` of its own, whose `else` is reported in turn. There's no fix when moving
the code could change what it means, or leave a comment stranded:

- a declaration in the `else` clashes with a name of the block around the `if`
  (one declared before it, a parameter, a loop's variable) or with a name the
  code after the `if` uses;
- the `else` uses a variable the `if` declares
  (`if (auto* hit = find(); !hit)`);
- a comment is on the `else`'s line, between the branch and the `else`, or
  after the `else` block's closing brace;
- the `else` holds a string literal of several lines, which unindenting would
  change;
- the `if` is in a `case`, and the `else` declares something.

## Where it is

`sfs-lsp` is built and installed with the engine, beside `sfs-codegen`:

| Build | sfs-lsp |
| --- | --- |
| Linux | `bin/sfs-lsp` in the build folder, and in the editor's SDK (`<build>/sdk/bin`) and an installed engine's `bin/` |
| Windows (cross-built from WSL) | `bin\sfs-lsp.exe` and the SDK's `bin\sfs-lsp.exe`, one file with no DLLs, for Windows-native IDEs |
| Windows editor's Code panel | Neovim runs in WSL, so it uses the WSL build's Linux `sfs-lsp` |

`sfs-lsp --version` prints the engine version it belongs to. Use the one that
matches your engine: its attribute table is the engine's.

The editor sets `SFS_LSP` to the path of the matching `sfs-lsp` for the Neovim
it starts, whatever config that uses. Outside the editor, set `SFS_LSP` in your
shell, or put the engine's `bin/` on your `PATH`.

The server attaches in an SFS project (the folder with `project.sfsproj`) or,
failing that, the SFS source tree, whose root has a `.sfs-engine` marker file.
The engine's samples have their own `project.sfsproj`, so they are projects of
their own. Outside a project (the SFS source tree included) the lints that
need a project (`system-lookup`, `engine-internal`, `wall-clock`) are off.

## Neovim

The engine's own config (the Code panel's **Engine config**) runs sfs-lsp
already. For your own config, plain Neovim 0.11 or later (and nvim-lspconfig
users, who need nothing more):

```lua
-- sfs-lsp: [[sfs::...]] completion and checks, and SFS API lints, beside clangd.
-- Inside SfsEditor, SFS_LSP names the sfs-lsp matching the engine; elsewhere it's found on PATH.
local sfs_lsp = vim.env.SFS_LSP or "sfs-lsp"
if vim.fn.executable(sfs_lsp) == 1 then
  vim.lsp.config("sfs_lsp", {
    cmd = { sfs_lsp },
    filetypes = { "c", "cpp" },
    root_dir = function(bufnr, on_dir)
      -- An SFS project, or else the SFS source tree.
      local root = vim.fs.root(bufnr, { "project.sfsproj", ".sfs-engine" })
      if root then
        on_dir(root)
      end
    end,
  })
  vim.lsp.enable("sfs_lsp")
end
```

LazyVim, as `lua/plugins/sfs-lsp.lua`:

```lua
-- sfs-lsp: [[sfs::...]] completion and checks, and SFS API lints, beside clangd.
-- Inside SfsEditor, SFS_LSP names the sfs-lsp matching the engine; elsewhere it's found on PATH.
local sfs_lsp = vim.env.SFS_LSP or "sfs-lsp"

return {
  {
    "neovim/nvim-lspconfig",
    opts = {
      servers = {
        sfs_lsp = {
          enabled = vim.fn.executable(sfs_lsp) == 1,
          cmd = { sfs_lsp },
          filetypes = { "c", "cpp" },
          root_dir = function(bufnr, on_dir)
            -- An SFS project, or else the SFS source tree.
            local root = vim.fs.root(bufnr, { "project.sfsproj", ".sfs-engine" })
            if root then
              on_dir(root)
            end
          end,
        },
      },
    },
  },
}
```

- `vim.fs.root` tries `project.sfsproj` in every folder above the file before
  `.sfs-engine`, so a sample inside the SFS tree is its own project.
- The `root_dir` function attaches only there. `root_markers` alone would start
  the server in any C or C++ file.
- LazyVim gives a server Mason doesn't know straight to `vim.lsp.config`; no
  `mason` key is needed. blink.cmp merges sfs-lsp's completion with clangd's.
- When no `sfs-lsp` is found, `executable()` keeps the config quiet.

## Other editors

Any LSP client can run `sfs-lsp` (no arguments) over stdio for C and C++ files,
with the folder holding `project.sfsproj` (or `.sfs-engine`) as the root.

- **VS Code**, with the clangd extension (on Windows, in a Remote-WSL window,
  where the toolchain and the compile database live): install **Generic LSP
  Client** (`llllvvuu.glspc`), then in the workspace's `settings.json`:

  ```json
  {
    "glspc.serverCommand": "/path/to/sdk/bin/sfs-lsp",
    "glspc.languageId": "cpp"
  }
  ```

  VS Code treats `.h` as `cpp` with the C/C++ extensions; otherwise add
  `"files.associations": {"*.h": "cpp"}`.
- **CLion**: install **LSP4IJ** (Red Hat). Then **Settings > Languages &
  Frameworks > Language Servers > +**: name `sfs-lsp`, the command as the full
  path (`<sdk>\bin\sfs-lsp.exe` on Windows; it reads `\\wsl.localhost\...`
  project paths itself), and under Mappings the C/C++ file type (or the
  patterns `*.h;*.cpp`). CLion's own C++ engine may still mark
  `[[sfs::...]]` attributes as unknown.

### Turning rules off

`initializationOptions: { "disabledRules": ["per-entity-map"] }` turns
rules off for you, in every file; it's the per-user counterpart of
`sfs-ignore`. Errors and `bad-ignore` can't be turned off. In Neovim, add
`init_options = { disabledRules = { "per-entity-map" } }` beside `cmd`.

## Checking from the command line

```bash
sfs-lsp --check [--root DIR] [--disable RULE]... PATH...
```

checks files and folders (the C++ sources and headers under them: `.cpp`,
`.cc`, `.cxx`, `.h`, `.hh`, `.hpp`, `.hxx`) as the server would and prints each
finding as `file:line:col: severity: message [rule]`. The root defaults to the
project (or SFS tree) the first path is in; relative paths are the root's when
`--root` is given (`--root ~/MyGame scripts` checks `~/MyGame/scripts` from
anywhere), else the working folder's. It exits with 1 when it finds an error,
so CI can run it, with 2 for bad arguments or paths with no C++ files under
them, and with 0 otherwise.
`--disable` takes rule ids, like `disabledRules`.

## Fixing from the command line

```bash
sfs-lsp --fix RULE[,RULE...] [--root DIR] PATH...
```

applies the named rules' fixes to the files under the paths: each rule in the
order given, file by file, its fixes that don't overlap taken and the file
checked again, until none is left (at most 8 passes). A fix may edit another
file too (`setup-in-constructor` edits a class's header). It prints each fix as
`file:line:col: fixed [rule] title`, then the named rules' findings it couldn't
fix (and any error) as `--check` does: that listing is what's left to do by
hand. Files are written whole and atomically, and never formatted: wrap a line a
fix made too long yourself. Run it again and nothing changes. For the entity
API's migration the order is
`setup-in-constructor,is-alive,has-then-get,row-lookup,component-pointer`: each
rule leaves the new forms, which the later ones skip.

## Architecture export

```bash
sfs-lsp --graph [--progress] [--root DIR] PATH...
```

writes your game's architecture as JSON on stdout: its systems, services, game
objects, components, scene data and events as nodes, and what each one's code
does with the others as edges (which system writes `Health`, who sends
`EnemyDiedEvent`, which system reads another). It's the picture as the code
has it, tangles included, so it shows what to clean up; the editor draws it
on its [Architecture board](../architecture/index.md), and docs, scripts and
CI checks can read it. The types come from the project's
`scripts/` (as sfs-codegen reads them) and the files given; the edges from the
files given. Paths and the root work as they do for `--check`. On a game of a
few hundred script files it takes well under a second (Release build) and
about a second in a Debug one: each file is parsed once, on several threads.

### The JSON

```json
{
  "version": 2,
  "root": "/home/me/MyGame",
  "nodes": [
    {"id": "component:Health", "kind": "component", "name": "Health",
     "qualifiedName": "Health", "file": "scripts/components/Health.h",
     "line": 3, "declared": true, "engine": false},
    {"id": "event:EnemyDiedEvent", "kind": "event", "name": "EnemyDiedEvent",
     "qualifiedName": "EnemyDiedEvent", "file": "scripts/events/EnemyEvents.h",
     "line": 4, "declared": true, "engine": false, "role": "news"},
    {"id": "system:CombatSystem", "kind": "system", "name": "CombatSystem",
     "qualifiedName": "CombatSystem", "file": "scripts/systems/CombatSystem.h",
     "line": 6, "declared": true, "engine": false}
  ],
  "edges": [
    {"from": "system:CombatSystem", "to": "component:Health", "kind": "writes",
     "sites": [
       {"file": "scripts/systems/CombatSystem.cpp", "line": 31,
        "via": "query", "term": "required"},
       {"file": "scripts/systems/CombatSystem.cpp", "line": 58,
        "via": "getComponent"}]},
    {"from": "system:CombatSystem", "to": "event:EnemyDiedEvent",
     "kind": "sends",
     "sites": [{"file": "scripts/systems/CombatSystem.cpp", "line": 40,
                "via": "send"}]}
  ]
}
```

`version` is the schema's version: it goes up when a field changes meaning or
goes away (adding a field or a kind doesn't). The same tree always gives the
same JSON: nodes are sorted by `id`, edges by `from`, `to` and `kind`, sites by
file and line.

Every node has:

| Field | What it holds |
| --- | --- |
| `id` | `kind:qualifiedName` (`system:CombatSystem`, `component:sfs::TransformComponent`), or `utils:` and the file's path without its extension (`utils:scripts/utils/Damage`). It stays the same from run to run while the type keeps its name and kind. |
| `kind` | `system`, `service`, `gameObject`, `component`, `sceneData`, `event`, `scriptableObject`, `meshSource` or `utils`. |
| `name`, `qualifiedName` | Its name, and with its namespaces. |
| `file`, `line` | Where it's declared (a utils node: its first file, line 1). Left out when `declared` is false. |
| `declared` | Whether the files read declare it. An engine type your game uses (`sfs::TransformComponent`) is a node too, with `declared: false`, so no edge to it is lost. |
| `engine` | Whether it's SFS's: its qualified name starts with `sfs::`. A type the files don't declare counts as SFS's when it's written as `sfs::...`, or where SFS's names are visible (`using namespace sfs;`). |
| `role` | Events only: `news`, `entityNews`, `request` or `response`, from its attribute; `null` when it isn't known (an engine event). |
| `responses` | Requests only: the ids of its `success` response and, if it has them, its `progress` and `failure` ones. |
| `files` | Utils nodes only: its files (a header and its source). |

Every edge has `from`, `to`, `kind` and `sites`: one edge per pair and kind,
with every place it's written. Each site has the `file` (relative to the root)
and `line`, `via` (the call: `getComponent`, `query`, `getEntities`,
`registerComponent`, `observe`, `matches`, `childrenOf`, `descendants`,
`finder`, `find`, `sceneData`, `hasComponent`, `addComponent`, `addTag`,
`removeComponent`, `addSceneData`, `removeSceneData`, `send`, `broadcast`,
`consumer`, `requester`, `request`, `respond`, `progress`, `fail`,
`getSystem`, `tryGetSystem`, `hasSystem` or `include`) and, for a term of a
query, a registration or an observer, `term`: `required`, `any`, `with` or
`excluding`.

| Edge kind | From the code |
| --- | --- |
| `registers` | `registerComponent<T>()`, each component of the term, with its `term`. |
| `observes` | `observe<Terms...>()`, each component, with its `term`. |
| `reads` | Const access: `getComponent<const T>()`, a `const T` (or `sfs::Any<const T>`) term of `query<...>()`, `getEntities<...>()` or a typed hierarchy walk, `requireSceneData<const T>()`, `finder<const T>()`. A relationship R's reads: `target<R>()`, `relation<R>()`, `relations<R>()` and `source<R>()`. |
| `writes` | The same forms, mutable. The `mutable-read` rule keeps mutable access for code that changes the data, so `writes` means it does. |
| `adds`, `removes` | `addComponent<T>()`, `addTag<T>()`; `removeComponent<T>()`. A relationship R's `addRelation<R>()` adds, and `removeRelation<R>()` and `clearRelations<R>()` remove, R. |
| `filters` | Terms that bind nothing: `sfs::With<...>` and `sfs::Excluding<...>` in a query, a relationship R's term (in any group: it binds nothing), `matches<...>()`, `hasComponent<T>()` and `hasRelation<R>()`. |
| `sends` | `send(E{...})`, `send(entity, E{...})` (the object's own, an `Events`', or a broadcast's), and `broadcast<E>()`. |
| `consumes` | `consumer<E>()`. |
| `requests` | `requester<R>()`, and a requester's `request(entity, R{...})`. |
| `responds` | A responder's `respond`, `progress` and `fail`, to the response type sent. |
| `reads-system` | `getSystem<T>()`, `tryGetSystem<T>()`, `hasSystem<T>()` of another system: lookups the `system-lookup` rule flags. |
| `uses-util` | An `#include` of a utils file's header. |

### Who an edge is from

Each site belongs to the code it's written in:

- In a system's, service's or game object's member function, in or out of its
  class (`void CombatSystem::update(double)`), and in a lambda inside one (an
  event handler, an `observe()` callback): that class.
- In a helper class, job or free function of a file whose code is for one
  system, service or game object (it defines that class, or its members): that
  one. A job class in `CombatSystem.cpp` works for `CombatSystem`.
- Anywhere else (a utils file, a header of free helpers, a file for several
  systems): the file's `utils` node, which a header and its source of one name
  share. A utils node is only made for a file whose code touches components,
  scene data, events or systems.

There's no call graph: a system that calls a utils function doesn't take on
what the function does. That shows as a `uses-util` edge from the system to the
utils node, which holds the access itself. `uses-util` comes from `#include`
lines, so it's approximate: an include that isn't used still counts, and a
utils header reached through another header doesn't.

What it can't see:

- Types are told apart by the names written: a template's own parameter
  (`getComponent<T>()` in generic code) is left out, and two types of one name
  in different namespaces are taken for one.
- A response sent with a type it can't read (`responder.respond(make())`) is
  left out, as are sends through a variable whose type isn't written where
  it's declared.
- A query on something it can't tell is the registry (a template's `store`)
  only keeps the terms the files declare and SFS's.

### Progress

With `--progress`, it writes one line to stderr for each step, flushed as it
goes, so a caller can show a progress bar; stdout stays the JSON alone:

```text
progress 0 623 scan
progress 1 623 parse
...
progress 312 623 index
...
progress 623 623 write
```

Each line is `progress <done> <total> <phase>`. `total` is the same on every
line, known once the files are listed; `done` never goes down, and the last
line has `done` equal to `total`. The phases come in order: `scan` (the files
listed), `parse` (one step for each file given), `index` (each file indexed:
the files given, then the project's others), `edges` (each file given) and
`write` (the JSON made, just before it's written). Without `--progress`
nothing but the JSON is printed.

## Formatting

sfs-lsp formats C and C++ files for your editor (format on save, or a format
command) and from the command line. It runs clang-format with the file's
`.clang-format`, and then, in a tree whose root has a `.sfs-format` file, the
house passes: SFS's own layout rules, which clang-format can't express.

### clang-format

Formatting needs clang-format, and different versions lay code out a little
differently, so a tree pins the one it's formatted with in its `.sfs-format`
(`clang-format: 17.0.6`, as SFS's own does; its CI and pre-commit hook read
the same line). sfs-lsp then runs only that version: the first of these that
reports it, checked with `--version`:

1. the copy the pre-commit hook installs, in the repo's
   `.git/clang-format-<version>` (installed by the first commit that formats
   C++);
2. `clang-format`, then `clang-format-<major>` (`clang-format-17`), on your
   `PATH`.

A newer clang-format on your `PATH` (such as a distribution's) is passed over.
When none reports the pinned version, nothing is formatted: the command line
says so and fails, and your editor gets a warning once. Install it without
committing with:

```bash
python3 -m venv .git/clang-format-17.0.6
.git/clang-format-17.0.6/bin/pip install clang-format==17.0.6
```

A clang-format named outright, by the `clangFormat` init option, the
`SFS_CLANG_FORMAT` environment variable or `--clang-format`, is used whatever
its version. A tree that pins none gets the first `clang-format` (or
`clang-format-17`) on your `PATH`.

Without a `.clang-format` above the file, clang-format leaves it as it is.

Includes are sorted and grouped by clang-format too, from the `.clang-format`'s
`IncludeBlocks: Regroup` and `IncludeCategories`. SFS's (copy it into your
game's) gives the file's own header, then first-party includes (the engine's
first, then the game's), then third-party packages, then the standard library
and the OS, each group alphabetical, with a blank line between groups. A
package's prelude leads its group (`Jolt/Jolt.h`, `windows.h`). Includes after
an `#if` block are a run of their own, so keep platform `#if` blocks of
includes last.
In a tree that pins no version, without clang-format at all your editor gets a
warning once and only the house passes run; the command line refuses.

### The house passes

A `.sfs-format` file at a tree's root (found from the file upwards, like
`.clang-format`; the nearest wins) turns them on:

```yaml
# Format this tree in the house style: see docs/editor/sfs-lsp.
sort-fields: false
exclude: engine/lib, build
```

| Key | Means |
| --- | --- |
| `sort-fields` | `true` sorts member variables alphabetically too. Off by default: a struct's field order is its aggregate initialisation order (`Color{r, g, b, a}`), its memory layout, the order its members are made and destroyed in, and the order the inspector shows them. |
| `break-ternaries` | `true` turns on the ternary pass below. Off by default (SFS's own code leaves long ternaries to clang-format). |
| `clang-format` | The clang-format version that formats the tree, such as `17.0.6`: sfs-lsp runs only that version (see [clang-format](#clang-format)). Unset: any clang-format it finds. |
| `exclude` | Folders, relative to the `.sfs-format`, whose files aren't formatted at all (vendored code). |

The passes, after clang-format:

- **Headers: class order.** In every class and struct: the sections public,
  protected, private (sections of one access merged); in each, the nested
  types, aliases, `using` and `friend` declarations and `static_assert`s first,
  in their order (later declarations may need them); then the methods
  (constructors, the destructor and `operator=` first, then alphabetically,
  overloads keeping their order); then the member variables, in their order. A
  declaration moves with the comments above it and the one beside it, and its
  attributes.
- **Sources: definition order.** In each scope (the file, each namespace):
  constants, variables, types and declarations first, in their order (static
  data member definitions among them); then each class's member definitions
  (the constructors, the destructor, `operator=`, the overrides with `create()`
  and `update()` first, then the other methods grouped as the header declares
  them, public, then protected, then private, each alphabetically), classes in
  the order their headers declare them; then the free functions. Overrides and
  each method's access are read from the class's header (`override`, `final`,
  the access labels). When a class's other methods include one whose access
  can't be told (no header declares the class, the header declares it only
  inside an `#if` region or a macro, or overloads of it sit under different
  accesses), those methods keep their order, and the log says why. Includes, preprocessor lines, namespaces, `using` directives,
  explicit specialisations and divider comments (`// --- Name ---`) stay where
  they are, and nothing moves across them: a file divided into parts is
  ordered part by part.
  A helper that something moving above it calls stays with the constants
  unless it's declared earlier (a forward declaration, or its header), since
  C++ needs a function declared before it's called.
- **Every file: blank lines round control blocks.** An `if`, `for`, `while`,
  `do` or `switch` gets a blank line above it (above its comments) unless it's
  the first thing in its block or case, and one below it when code follows.
- **Every file, with `break-ternaries: true`: long ternaries.** Runs last,
  after clang-format's final pass. A ternary clang-format spread over several
  lines, and that is the whole value of an assignment (`=`, `+=`, ...), of a
  variable's or member's initialisation, or of a `return`, is laid out as the
  statement and its condition on the first line, then `?` and `:` leading a
  line each, two spaces in from the statement:

  ```cpp
  const char* label = playerIsReady
    ? "the player is ready to go"
    : "still waiting for the player";
  ```

  A ternary that fits on one line stays as it is. A branch too long for its
  line keeps clang-format's wrapping of it, laid out where the branch now
  starts. Left to clang-format: a ternary in a call's arguments (inside an
  argument list the `?` and `:` lines would sit left of the call's own
  continuation lines, so name the value first instead), one inside a larger
  expression (`count + (a ? b : c)`), one nested in another or holding one
  (the [nested-ternary](#nested-ternary) lint's), one whose statement has a
  comment in or after it or a lambda, and one whose statement and condition
  don't fit on one line (name the condition first). The pass reads the
  column limit from clang-format (`--dump-config`) and asks clang-format how
  it spaces each token, so it uses the `.clang-format`'s own spacing.

Where a change can't be made safely, that part keeps its order, and the editor's
log (or the command line) says why: a class or file that doesn't parse, an
`#if` region among a source's definitions, a macro or a divider comment in a
class body, a section
order that would change the fields' order, or a declaration that would move
above a name it uses. The passes only move whole lines and add blank lines and
access labels: when their result doesn't have the same lines as their input,
it's dropped and only clang-format's changes are kept. The ternary pass only
changes the whitespace between tokens: when its result differs in anything
else, it's dropped. Formatting twice changes nothing.

Without `break-ternaries`, long ternaries break as clang-format's
`BreakBeforeTernaryOperators` (on in the LLVM style) breaks them. Renaming
constants is a lint's fix, not formatting: see
[constexpr-name](#constexpr-name).

### In your editor

sfs-lsp offers document and range formatting; a range gets clang-format, the
blank lines and the ternary pass, and no reordering. clangd formats too (with its own built-in
clang-format), so let sfs-lsp do it. In Neovim:

```lua
-- Format C and C++ with sfs-lsp on save; clangd doesn't format.
vim.api.nvim_create_autocmd("LspAttach", {
  callback = function(args)
    local client = vim.lsp.get_client_by_id(args.data.client_id)
    if client and client.name == "clangd" then
      client.server_capabilities.documentFormattingProvider = false
      client.server_capabilities.documentRangeFormattingProvider = false
    end
  end,
})
vim.api.nvim_create_autocmd("BufWritePre", {
  pattern = { "*.h", "*.hpp", "*.cpp" },
  callback = function(args)
    vim.lsp.buf.format({ bufnr = args.buf, name = "sfs_lsp" })
  end,
})
```

`:lua vim.lsp.buf.format({ name = "sfs_lsp" })` formats once. LazyVim already
formats on save through the servers that can: keep the `LspAttach` part, and
leave out the `BufWritePre` one. To name clang-format in the config instead of
the environment, add `init_options = { clangFormat = "/path/to/clang-format" }`
beside `cmd`.

In VS Code with the Generic LSP Client, make it the C++ formatter:
`"[cpp]": { "editor.defaultFormatter": "llllvvuu.glspc", "editor.formatOnSave": true }`.
In CLion, LSP4IJ's server settings can let the language server format.

### From the command line

```bash
sfs-lsp --format [--check] [--clang-format PATH] [--root DIR] PATH...
```

formats the C++ files under the paths in place, printing `formatted FILE` for
each it changed, and why a class or file kept its order on stderr. With
`--check` it writes nothing and lists the files that would change. It exits
with 1 when `--check` found one, or when a file couldn't be formatted or
written; with 2 for bad arguments, paths with no C++ files under them, or no
clang-format; and with 0 otherwise.

### Pre-commit hook

SFS's `.githooks/pre-commit` fixes and formats the C++ you commit: it formats
the staged files, applies the `constexpr-name` and `else-after-return` fixes,
formats them again and restages them. It works on the staged versions, so a
partly staged file has only its staged part changed, and a fully staged file
gets the same changes in your working copy. It covers the files under the
repo's `.sfs-format`, minus its `exclude` folders, and does nothing in a repo
without one, so a game copies it as it is into its own `.githooks/` and turns it
on the same way:

```bash
git config core.hooksPath .githooks
```

It runs the sfs-lsp named by `SFS_LSP`, else the one on your `PATH`, and the
clang-format 17.0.6 on your `PATH` (or installs it into `.git/` once). Fixes
it can't make, such as a constant in a header, stay as warnings in your editor.
Skip it for one commit with `git commit --no-verify`.

## The .clangd files

Clang has no switch that silences unknown attributes in one namespace, so the
`.clangd` the editor writes for a project silences them all, and sfs-lsp reports
misspelt standard attributes (and misspelt `sfs` ones) in their place:

```yaml
Diagnostics:
  Suppress: [unknown-attributes]
```

The editor adds this to a project's `.clangd` while it's still as an older
editor wrote it; a `.clangd` you changed is left alone, so add the lines
yourself. The SFS source tree has the same lines in the `.clangd` at its root,
so engine headers read the same way (a test keeps the two alike). For a build outside `find_package(engine)`, which passes these flags
for you, compile with `-Wno-attributes=sfs::` (GCC 12 or later) or
`-Wno-unknown-attributes` (Clang).
