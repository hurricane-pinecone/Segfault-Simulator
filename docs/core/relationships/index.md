# Relationships

A relationship is a link from one entity (its source) to another (its
target) that the engine keeps both ways: a rider on its mount, a guard in
its team, a shell fired by a turret. Code reads it from either side, and the
engine ends it when its target goes.

```cpp
#pragma once
#include <sfs/sfs.h>

// A rider on a mount: one mount each, one rider per mount.
struct [[sfs::relationship(one_to_one)]] MountedOn
{
};

// A team member, with their rank (the pair's data). Many members a team.
struct [[sfs::relationship]] MemberOf
{
  int rank = 0;
};

// What a turret fired goes with it. Runtime only: never saved.
struct [[sfs::relationship(on_delete_target = delete, hidden)]] FiredBy
{
};
```

A relationship type is a component, marked `[[sfs::relationship]]`. Its fields
are the pair's data, saved and shown as a component's; an empty one is a tag
relationship. The target isn't a field: the registry keeps it in its links,
so it's set with `addRelation` and read with `target`.

## Declaring

`[[sfs::relationship(...)]]` takes these options, in any order, each once:

| Option | Means |
| --- | --- |
| `on_delete_target = remove` | The default: when a target is destroyed, each of its sources loses the relationship (its removal hooks run). |
| `on_delete_target = delete` | When a target is destroyed, its sources are destroyed too, in the same flush, each with its whole branch (its children and everything below them, as Flecs and Bevy do), and theirs in turn (a cycle is safe). |
| `one_to_one` | A target takes one source: a second is refused. |
| `hidden` | Runtime only: never saved, and shown read-only in the editor. |

A source has at most one target of each relationship type; an entity may have
many types. sfs-codegen checks the declaration (`relationship-declaration`):
an unknown or repeated option, or a relationship that's also scene data, an
event or a type with a base, is an error.

## The source's side

```cpp
rider.addRelation<MountedOn>(horse);                  // true: rider now rides horse
guard.addRelation<MemberOf>(redTeam, MemberOf{.rank = 2});

const sfs::EntityView mount = rider.target<MountedOn>(); // invalid when it has none
if (guard.hasRelation<MemberOf>(redTeam)) ...         // that pair exactly
if (guard.hasComponent<MemberOf>()) ...               // in some team: R is a component
if (MemberOf* member = guard.getComponent<MemberOf>())
  member->rank += 1;                                  // the pair's data

guard.addRelation<MemberOf>(blueTeam);                // moves teams: removed, then added
rider.removeRelation<MountedOn>();
```

- `addRelation<R>(target, data...)` returns true when the entity now has R to
  `target`. It's refused (false, an error logged, nothing changed) for a
  handle or target that isn't valid, a target in another registry, the
  entity itself, or a `one_to_one` target that already has a source. Check
  first with `relations::isTargeted<R>(target)` where a refusal is an outcome
  your game handles.
- Adding R to another target is a removal and then an addition: the removal
  hooks run for the old target, then the addition's for the new. The same
  target again only replaces the data, as `addComponent` over a component
  does.
- The link shows at once, both ways, before any flush, as `setParent`'s does;
  lists join at the next flush as they do for any component. A destroyed but
  not yet flushed target is still a target until its flush.
- `addComponent<R>`, `addTag<R>` and `removeComponent<R>` don't compile for a
  relationship type: it needs its target. `addRelation` doesn't compile for a
  type that isn't marked.

## The target's side

```cpp
#include "engine/core/ecs/relations.h"

for (const sfs::EntityView& member : sfs::relations::sourcesOf<MemberOf>(redTeam))
  ...;                                                         // id order, no allocation

// Rows, as hierarchy::childrenOf<Terms...> gives them: name R to bind its data.
for (auto [member, membership, health] :
     sfs::relations::sourcesOf<MemberOf, MemberOf, Health>(redTeam))
  ...;

const sfs::EntityView rider = sfs::relations::sourceOf<MountedOn>(horse); // one_to_one: its only one
const sfs::EntityView captain = sfs::relations::findSource<MemberOf, Captain>(redTeam);
sfs::relations::findSources<MemberOf, Archer>(redTeam, m_archers);         // into a buffer you keep
if (sfs::relations::isTargeted<MountedOn>(horse)) ...                     // one bit test
sfs::relations::clearSources<MemberOf>(redTeam);                          // everyone leaves, hooks per source
```

Walks read the links as they go. To add or remove this relationship while
walking, walk a copy (`findSources`); `clearSources` copies for you. Main
thread only, as the hierarchy is.

## What a lookup gives: EntityView

`target<R>()` and the `sfs::relations` walks give an `sfs::EntityView`: a
read-only handle. It reads the entity's components (`getComponent<T>()` gives
`const T*`), relationships, validity, and through the hierarchy's view
overloads its parts and pose (`hierarchy::parentOf(view)`, `childrenOf(view)`,
`findChild<T>(view)`, `descendants(view)`, `worldPosition(view)`, ...), and
can't change them; a walk's rows bind their components `const`. An `Entity`
converts to a view at no cost; only the registry or the scene converts one
back. The engine's other answers about entities you reached are views too:
a raycast's hit (`physics().raycast()`), a mesh pick (`meshes().pickEntity()`),
the active camera (`cameras().active()`), the entities a physics snapshot's
filter is shown, a navigation event's other agent (`nav::AgentEvent::other`),
and what reflection's relationship calls give tools.

So a [service](../services/index.md) reads what it reaches through these and
changes only what its events hand it, and the compiler checks it. Entity
fields of a component it reads, and the parent and children of an entity it
was handed, are still `sfs::Entity`: there it's the rule, not the compiler.

A system may change any entity, and the registry, which a service never
holds, gives it writable spellings of the same lookups:

| Reading (anyone, views) | Changing (a system, handles) |
| --- | --- |
| `e.target<R>()` | `registry->target<R>(e)` |
| `sfs::relations::sourcesOf<R>(t)` | `registry->sourcesOf<R>(t)` |
| `sfs::relations::sourceOf<R>(t)` | `registry->sourceOf<R>(t)` |
| `sfs::relations::sourcesOf<R, Terms...>(t)` (const rows) | `registry->sourcesOf<R, Terms...>(t)` (rows as a query's) |
| `sfs::relations::findSources<R, Terms...>(t, views)` | `registry->findSources<R, Terms...>(t, handles)` |

Use the views to read, and the registry's spellings where a system writes
what it reached; a system's own lists bind targets as handles too
(`query<Target<R>>()`). A game object writes through its scene's
`scene().getEntity(view)`.

## Queries

```cpp
// Sources with any target: R as a component. Target<R> also binds the target.
for (auto [rider, mount] : registry->query<sfs::Target<MountedOn>>())
  follow(rider, mount);

// Targets: Targeted<R> binds nothing and works in Excluding and Any.
for (auto [horse, saddle] : registry->query<Saddle, sfs::Excluding<sfs::Targeted<MountedOn>>>())
  offer(horse); // the free horses

using Mounted = sfs::Query<sfs::Target<MountedOn>, Rider>; // systems register terms as usual
```

`Target<R>` lists what `R` does (`query<Target<R>>()` and `query<R>()` share
one list); its rows bind each source's target where the term is written, in
term order, as an `Entity`. `Targeted<R>` is a tag the engine keeps on every entity with at
least one source of R: game code can't add or remove it (it doesn't compile),
and it isn't saved or shown. `e.matches<sfs::Targeted<R>>()` is one bit test.
A specific target's sources are a walk (`sourcesOf`), never a list kept per
target.

## Hooks and observers

- `registerComponent<MountedOn>()`: riders join as they mount, and leave as
  they get off, as their mount goes, or as they're destroyed.
  `observe<sfs::Targeted<MountedOn>>(added, removed)`: mounts become or stop
  being ridden.
- In a removal hook, `getComponent<R>()` still gives the data, and
  `target<R>()` the old target, or an invalid view when the target was
  destroyed. So "got off" and "the mount was destroyed" tell apart with no
  event:

```cpp
void RiderSystem::onEntityRemoved(const sfs::Entity& rider)
{
  if (!rider.target<MountedOn>())
    putOnFoot(rider); // the mount was destroyed under them
}
```

- `registry->relationChanges<R>()` goes up at every change of R's links (an
  add, a removal, both for a retarget, each source a destroyed target
  loses), for a cache rebuilt when it moves.
- The engine sends no relationship events. What a service must hear about
  comes as your game's news, from whoever removed the relationship or
  destroyed the target.

## Systems, services, objects

- **Systems:** everything: the entity calls, the walks, `registerComponent`,
  `getEntities`, `observe` and `registry->query` with `R`, `Target<R>` and
  `Targeted<R>`.
- **Services:** the entity calls and walks on the entities their events hand
  them: they read targets and sources (as views) and add and remove
  relationships on the entities they were handed. No queries or observers,
  as before.
- **Game objects and UI:** as systems, with `scene().query<...>()` for lists.

```cpp
m_idle = consumer<GuardIdleEvent>().onEvent(
    [this](const sfs::Entity& guard, const GuardIdleEvent&)
    {
      const sfs::EntityView team = guard.target<MemberOf>();
      int wounded = 0;

      // What it reaches, it reads.
      for (auto [member, health] : sfs::relations::sourcesOf<MemberOf, Health>(team))
        wounded += health.value < 10 ? 1 : 0;

      // What it was handed, it changes.
      if (const Barracks* barracks = sceneData<const Barracks>(); barracks && wounded > 2)
        guard.addRelation<MemberOf>(barracks->reserves);
    });
```

## Across a parent and its parts

A relationship often targets a part of an entity's model (a turret mounted on
a ship's mount point). Both directions are one relationship hop and one
hierarchy hop, read-only as reached entities are: the ship a turret is on is
`hierarchy::parentOf(turret.target<MountedOn>())`, and what's mounted on a
ship is each mount point's `sourceOf<MountedOn>(point)`, its points being
authored part references on the ship's root.

## Relationship or entity field

A relationship is for a link that's a lasting fact about two entities, which
code reads from either side, or which must end when its target goes. A plain
`sfs::Entity` field stays for:

- parts of the entity's own model (authored prefab references);
- a task's orders (they end with the task, which handles a gone target as an
  outcome);
- records and history (a log keeps what was);
- caches of engine state;
- what's picked for one update (what's under the cursor this frame).

Storing a link as an entity field and searching every holder for the other
side is what sfs-lsp's `reverse-scan` warns about.

## Cost

| Operation | Cost |
| --- | --- |
| `target<R>()` | A handle check and one node read: about a `getComponent` |
| `isTargeted<R>()`, `matches<Targeted<R>>()` | One signature bit |
| `sourcesOf<R>(target)` | One node read a source, no allocation |
| `addRelation` / `removeRelation` | A component add or removal, an O(1) link change, and the target's tag when it gains its first or loses its last source |
| Destroying an entity in no relationship | Two signature tests |
| Destroying a target with k sources | O(k): k removals with their hooks, or k destroys |

Each relationship type takes 1 KiB for each block of 64 entity ids it links,
made the first time; nothing is allocated per frame or per target. Each type
uses two of the 256 component ids (R and `Targeted<R>`).

## Saving and the editor

A relationship is saved on its source, as its component, with its target as
a `"$target"` reference in the forms entity fields use
([serialization](../../runtime/serialization/index.md)); the target side is
never saved, and a `hidden` type never is. In the editor's Inspector, an
entity's relationships have a section of their own under its tags, with the
target in an entity slot (drag, picker or eyedropper), and an entity that's a
target lists what targets it ([editor](../../editor/index.md)).
