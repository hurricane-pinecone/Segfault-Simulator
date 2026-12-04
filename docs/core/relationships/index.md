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
are the pair's data, held by the source, saved and shown as a component's; an
empty one is a tag relationship. The target isn't a field: the registry keeps
it in its links, so it's set with `addRelation` and read with `relation`. One
name serves both ends: the same `MountedOn` is read from the rider and from
the horse, with nothing to declare for the other direction.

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

## Adding and removing

```cpp
rider.addRelation<MountedOn>(horse);                  // true: rider now rides horse
guard.addRelation<MemberOf>(redTeam, MemberOf{.rank = 2});

if (MemberOf* member = guard.getComponent<MemberOf>())
  member->rank += 1;                                  // the pair's data, on the source

guard.addRelation<MemberOf>(blueTeam);                // moves teams: removed, then added
rider.removeRelation<MountedOn>();
registry->clearRelations<MemberOf>(redTeam);          // out of R at both ends, hooks per pair
```

- `addRelation<R>(target, data...)` returns true when the entity now has R to
  `target`. It's refused (false, an error logged, nothing changed) for a
  handle or target that isn't valid, a target in another registry, the
  entity itself, or a `one_to_one` target that already has a source. Check
  first with `target.hasRelation<R>()` where a refusal is an outcome your
  game handles.
- Adding R to another target is a removal and then an addition: the removal
  hooks run for the old target, then the addition's for the new. The same
  target again only replaces the data, as `addComponent` over a component
  does.
- The link shows at once, both ways, before any flush, as `setParent`'s does;
  lists join at the next flush as they do for any component. A destroyed but
  not yet flushed target is still a target until its flush.
- `registry->clearRelations<R>(e)` takes `e` out of R at both ends: its own R
  goes, then every source pointing at it loses R, each with its removal hooks.
- `addComponent<R>`, `addTag<R>`, `removeComponent<R>` and `hasComponent<R>`
  don't compile for a relationship type: it's added with its target, and
  asked for at either end with `hasRelation`. `addRelation` doesn't compile
  for a type that isn't marked.

## Reading either end

```cpp
const sfs::EntityView mount = rider.relation<MountedOn>(); // its target
const sfs::EntityView rider = horse.relation<MountedOn>(); // one_to_one: its one source
const sfs::EntityView team = guard.relation<MemberOf>();   // many-to-one, from a source

for (const sfs::EntityView& member : redTeam.relations<MemberOf>())
  ...;                                          // its sources, id order, no allocation

if (horse.hasRelation<MountedOn>()) ...         // at either end: one bit test
if (horse.hasRelation<MountedOn>(rider)) ...    // linked to that entity, either way

// Precise reads, for an entity at both ends of a chain and explicit code.
const sfs::EntityView ahead = wagon.target<TowedBy>();  // as a source
const sfs::EntityView behind = wagon.source<TowedBy>(); // as a target (one_to_one)
```

- `relation<R>()` is a link read, O(1). It gives the target from a source; the
  one source from the target of a `one_to_one` type; an invalid view from an
  entity at neither end. Where the other end isn't one entity it logs an
  error, once per call site, and gives an invalid view: the target of a
  many-to-one type (it has many: walk `relations<R>()`), and an entity at both
  ends of R (read `target<R>()` or `source<R>()`).
- `relations<R>()` walks every entity at the other end: the target (when the
  entity is a source), then its sources in id order (when it's a target);
  both for an entity in the middle of a chain. It reads the links as it goes
  and allocates nothing; to add or remove R while walking, walk a copy. Main
  thread only, as the hierarchy is.
- `target<R>()` is the source side's read and `source<R>()` the target side's,
  for a `one_to_one` type; on a many-to-one type `source` logs and gives an
  invalid view, as `relation` does.
- `hasRelation<R>()` is one signature bit; `hasRelation<R>(other)` two link
  reads.

## What a read gives: EntityView

The relationship reads give an `sfs::EntityView`: a read-only handle. It
reads the entity's components (`getComponent<T>()` gives `const T*`),
relationships, validity, and through the hierarchy's view overloads its
parts and pose (`hierarchy::parentOf(view)`, `childrenOf(view)`,
`findChild<T>(view)`, `descendants(view)`, `worldPosition(view)`, ...), and
can't change them. An `Entity` converts to a view at no cost; only the
registry or the scene converts one back. The engine's other answers about
entities you reached are views too: a raycast's hit (`physics().raycast()`),
a mesh pick (`meshes().pickEntity()`), the active camera
(`cameras().active()`), the entities a physics snapshot's filter is shown, a
navigation event's other agent (`nav::AgentEvent::other`), and what
reflection's relationship calls give tools.

So a [service](../services/index.md) reads what it reaches through these and
changes only what its events hand it, and the compiler checks it. Entity
fields of a component it reads, and the parent and children of an entity it
was handed, are still `sfs::Entity`: there it's the rule, not the compiler.

A system may change any entity: it promotes what it reached with
`registry->getEntity(view)`, and a game object with its scene's
`scene().getEntity(view)`:

```cpp
for (const sfs::EntityView& member : team.relations<MemberOf>())
  if (member.matches<Wounded>())
    m_toHeal.push_back(registry->getEntity(member)); // a copy, to change R after
```

## Queries

```cpp
// R stands for both ends, binds nothing, and works in Any, With and Excluding.
for (const sfs::Entity& horse : registry->query<Horse, sfs::Excluding<MountedOn>>())
  offer(horse); // nobody rides it

for (auto [rider, saddle] : registry->query<Saddle, MountedOn>())
  check(rider.relation<MountedOn>(), saddle); // rows read the other end

using Mounted = sfs::Query<Rider, MountedOn>; // systems register terms as usual
```

A relationship type R as a query term lists the entities at either end of R:
one signature bit the engine keeps (set as an entity joins R at its first
end, cleared as it leaves its last), so it costs what any component term
costs, with no walk per row. It binds nothing in rows, in an `Any` group too:
rows read the other end with `relation<R>()` and the pair's data with
`getComponent<R>()` on the source. Add a term of the side you mean where
only one end should be listed (`query<Rider, MountedOn>()`: the mounted
riders). `e.matches<R>()` is the same bit test. A specific entity's other
ends are a walk (`relations`), never a list kept per target.

## Hooks and observers

- `registerComponent<MountedOn>()` and `observe<MountedOn>(added, removed)`:
  each end joins as it joins R (a rider as it mounts, its horse as it's
  first ridden) and leaves as it leaves R (getting off, its other end
  destroyed, or itself destroyed). An entity in the middle of a chain stays
  while it's at either end.
- An end joins once the data and the link are there, so `added` reads both
  (the source joins first, then its target). It leaves while they're still
  there (the source first), so in a removal hook `getComponent<R>()` gives
  the data, and `relation<R>()` the other end, or an invalid view when that
  end was destroyed. So "got off" and
  "the mount was destroyed" tell apart with no event:

```cpp
void RiderSystem::onEntityRemoved(const sfs::Entity& entity)
{
  // A rider (the source) holds the data; its mount doesn't.
  if (entity.getComponent<MountedOn>() && !entity.relation<MountedOn>())
    putOnFoot(entity); // the mount was destroyed under them
}
```

- A retarget is a leave and then a join, for both ends that change.
- `registry->relationChanges<R>()` goes up at every change of R's links (an
  add, a removal, both for a retarget, each source a destroyed target
  loses), for a cache rebuilt when it moves.
- The engine sends no relationship events. What a service must hear about
  comes as your game's news, from whoever removed the relationship or
  destroyed the target.

## Systems, services, objects

- **Systems:** everything: the entity calls, `registry->clearRelations`,
  `registerComponent`, `getEntities`, `observe` and `registry->query` with
  `R`.
- **Services:** the entity calls on the entities their events hand them: they
  read either end (as views) and add and remove relationships on the entities
  they were handed. No queries or observers, as before.
- **Game objects and UI:** as systems, with `scene().query<...>()` for lists.

```cpp
m_idle = consumer<GuardIdleEvent>().onEvent(
    [this](const sfs::Entity& guard, const GuardIdleEvent&)
    {
      const sfs::EntityView team = guard.relation<MemberOf>();
      int wounded = 0;

      // What it reaches, it reads.
      for (const sfs::EntityView& member : team.relations<MemberOf>())
        if (const Health* health = member.getComponent<Health>())
          wounded += health->value < 10 ? 1 : 0;

      // What it was handed, it changes.
      if (const Barracks* barracks = sceneData<const Barracks>(); barracks && wounded > 2)
        guard.addRelation<MemberOf>(barracks->reserves);
    });
```

## Across a parent and its parts

A relationship often targets a part of an entity's model (a turret mounted on
a ship's mount point). Both directions are one relationship hop and one
hierarchy hop, read-only as reached entities are: the ship a turret is on is
`hierarchy::parentOf(turret.relation<MountedOn>())`, and what's mounted on a
ship is each mount point's `point.relation<MountedOn>()`, its points being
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
| `relation<R>()`, `target<R>()`, `source<R>()` | A handle check and one node read: about a `getComponent` |
| `hasRelation<R>()`, `matches<R>()`, the query term R | One signature bit |
| `hasRelation<R>(other)` | Two node reads |
| `relations<R>()` | One node read an entity, no allocation |
| `addRelation` / `removeRelation` | A component add or removal, an O(1) link change, the tag of each end that joins or leaves R, and the target's own tag when it gains its first or loses its last source |
| Destroying an entity in no relationship | Two signature tests |
| Destroying a target with k sources | O(k): k removals with their hooks, or k destroys |

Each relationship type takes 1 KiB for each block of 64 entity ids it links,
made the first time; nothing is allocated per frame or per target. Each type
uses three of the 256 component ids (R, and two tags the engine keeps: one on
its targets, one on both ends).

## Saving and the editor

A relationship is saved on its source, as its component, with its target as
a `"$target"` reference in the forms entity fields use
([serialization](../../runtime/serialization/index.md)); the target side is
never saved, and a `hidden` type never is. In the editor's Inspector, an
entity's relationships have a section of their own under its tags, with the
target in an entity slot (drag, picker or eyedropper), and an entity that's a
target lists, under Linked from, what points at it ([editor](../../editor/index.md)).
