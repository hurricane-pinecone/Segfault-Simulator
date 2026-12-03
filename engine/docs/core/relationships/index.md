# Relationships internals

How relationships work inside the engine. What they're for and how a game uses
them: [Relationships](../../../../docs/core/relationships/index.md).

The code is `engine/include/engine/core/ecs/relationTraits.h` (traits,
`Targeted<R>`, `Target<R>`, the compile checks), `links.h` and
`engine/src/core/ecs/links.cpp` (the link nodes and the one link algorithm),
`entityView.h` (the read-only handle), `relations.h` (the target-side walks),
the storage and calls in `registry.h`, `registry.inl` and `registry.cpp`, the
query terms in `query.h` and `queryView.h`, and reflection's `RelationOps` in
`engine/include/engine/core/reflection/reflection.h` and `registration.h`.

## Marking

`struct [[sfs::relationship(...)]] MemberOf` is read by sfs-codegen
(`AttributeId::Relationship`, `AttributeArgs::Options`, `RelationModel` on the
type's `TypeModel`). The options are read from the attribute's text, as
`delete` is a keyword the grammar's argument list can't hold. An unknown or
repeated option, a bad `on_delete_target`, or a relationship that's also
scene data, an event or a type with a base is a `relationship-declaration`
error. For each marked type codegen writes, into the target's traits header
(as it does for scene data), a declaration of the type and

```cpp
template <>
struct RelationTraits<::game::MemberOf>
{
  static constexpr bool MARKED = true;
  static constexpr OnDeleteTarget ON_DELETE_TARGET = OnDeleteTarget::Remove;
  static constexpr bool ONE_TO_ONE = false;
  static constexpr bool HIDDEN = false;
};
```

`addComponent`, `addTag` and `removeComponent` assert `NotARelation<T>` and
`NotTargeted<T>`; the relationship calls assert `RequireRelation<T>`, which
passes for any type in a build without codegen (`TRAITS_MADE`), where every
relationship has the default traits. `componentType<T>()` (registration.h)
reads the traits too: a relationship's `TypeInfo::relation` is set, its
`ComponentOps::add` is null and its `remove` unrelates, and `relationOps<T>()`
fills the type-erased calls the serializer and the editor use.

## Layout

```
LinkNode (16 bytes, by entity id):  to | first | next | prev
```

- `to`: what the node links to (a relationship's target; the hierarchy's
  parent). `first`: as a target, its lowest-id source. `next`/`prev`: among
  its target's sources, in id order; the first source's `prev` is the last
  source, so an append is O(1).
- The hierarchy keeps `DenseLinks` (a node for every id, sized with the
  registry's per-id arrays). Each relationship type keeps `PagedLinks`: pages
  of 64 nodes (1 KiB), made the first time a link touches one of their ids.
- `links::link`, `unlink` and `orphanSources` are the one algorithm both use
  (templates over the two layouts). The hierarchy's `relink` and
  `unlinkRemoved` are calls to them.
- The registry keeps, per relationship type, a `RelationTable` (its links, its
  change count, the two component ids, its policy, `one_to_one`, and a
  function that fills or empties its `Targeted<R>` slot), made at the type's
  first use and kept for the registry's life; `m_relationOf`, by component id
  (R's or `Targeted<R>`'s), points at it: one load from a type to its links.
  `m_relationBits`, `m_targetedBits` and `m_deleteTargetedBits` are the ids of
  every R, every `Targeted<R>`, and those of `delete`-policy types.
- R's data is R's own pool by source id. `Targeted<R>` is a real empty
  component with a pool, so `Any<...>` rows find it and `Excluding`/`With`
  work unchanged; `BoundOf<Targeted<R>>` is empty, so a plain term binds
  nothing.
- Nothing is allocated per frame or per target: a table at a type's first
  use, a page per block of 64 ids it touches, and reused scratch
  (`m_relationScratch`, `m_removing`, `m_marked`) grown with the ids.

## Adding and removing

`addRelation<R>` makes R's table if needed, then `linkRelation()` checks
(source and target valid, the same registry, not itself; `one_to_one`: the
target's `first` is free) and logs a refusal. The same target again replaces
R's data only. A source with R to another target is unrelated first, with its
hooks (a retarget is a removal and an addition). Then the source is linked in
id order, R is put (lists naming R, hooks), and a target that had no source
gets its `Targeted<R>` (its lists, hooks).

`unrelate()` clears R's bit and syncs the lists first, so removal hooks still
read R's data and its target, then unlinks, drops R's data, and takes
`Targeted<R>` from a target left with no source (bit first, hooks, then its
slot, as a removed component's hooks still find it).

## The flush

`flushEntities()` does nothing new while no relationship type is in use. Once
one is, it begins by marking every entity being removed that's in a
relationship (a source or a target: two signature ANDs each) in
`m_removing`, so later steps tell what's going without searching the set of
removals, and:

1. `cascadeDeletes()`, when a `delete`-policy type is in use, adds the sources
   of the marked targets of `delete`-policy relationships to the removals,
   each with its whole hierarchy branch (as Flecs and Bevy take it), and
   theirs in turn, each once: a cycle ends where it began.
   `Registry::deletedWith()` walks the same way without removing anything.
2. Each removed entity leaves its lists (hooks run with its links intact both
   ways), loses its components and its hierarchy links, and is marked dead,
   as before. Then `relationsRemoved()`, from its components before the
   flush:
   - As a source (each R bit): it's unlinked; a target left with no source,
     living and not being removed, loses `Targeted<R>` with its hooks. One
     being removed keeps the bit for its own removal, which takes it out of
     the lists naming it.
   - As a target (each `Targeted<R>` bit): its sources are copied, then each
     one being removed is unlinked and left to its own removal, and each other
     (the `remove` policy) loses R: its bit is cleared and its lists synced
     (its hooks read R's data, and `target<R>()` gives an invalid view, as the
     target is already dead), then it's unlinked and R's data dropped.
   - So every node of a removed id ends unlinked, and a reused id starts
     clean: `createEntity()` touches no table.

An entity in no relationship costs two signature ANDs here.

## Reads

`Registry::target<R>()` reads the source's node through R's table and makes
the target's handle (`getEntity(to)`, which is invalid for a dead target);
`Entity::target<R>()` gives it as a view. Walks are `linkWalks.h`'s, the one
implementation the hierarchy's child walks use too: `LinkRange<THandle,
TStep>` (handles or views) and `LinkRows<TRow, TStep, Terms...>` (a query's
rows or read-only ViewRows), stepping with `DenseStep` (the hierarchy: the
node read by id each hop, so entities made during a walk don't move it) or
`PagedStep` (a relationship: within a page, from the current node, so a hop
is one load). `relations::` walks give views; `Registry::sourcesOf` and
`findSources`, a system's, give handles and a query's rows. `Target<R>` is a query term that sets R's bit; its row binding
(`TargetOf<R>`) reads through a `TargetFinder` holding R's table, made where
the loop begins, as a component's `Finder` holds its pool.

## Read-only handles

`EntityView` holds an `Entity` and forwards its reads, `getComponent<T>()`
giving `const T*`. `Entity` converts to it; it never converts back
(`detail::EntityAccess::entity()` is the engine's own way, for the checked
`Registry::getEntity(const EntityView&)`). Relationship lookups give views
everywhere, as they can't tell a system from a service; so do the facilities'
answers about reached entities (`RaycastHit3D::entity`, a snapshot's filter,
`nav::AgentEvent::other`), and their questions about an entity take one.
