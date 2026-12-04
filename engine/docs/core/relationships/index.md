# Relationships internals

How relationships work inside the engine. What they're for and how a game uses
them: [Relationships](../../../../docs/core/relationships/index.md).

The code is `engine/include/engine/core/ecs/relationTraits.h` (traits, the
engine's tags `detail::Targeted<R>` and `detail::InRelation<R>`, the compile
checks), `links.h` and `engine/src/core/ecs/links.cpp` (the link nodes and the
one link algorithm), `relationRange.h` (the walk of an entity's other ends),
`entityView.h` (the read-only handle), the reads on `Entity` and `EntityView`
(`entity.inl`), the storage and calls in `registry.h`, `registry.inl` and
`registry.cpp`, the query terms in `query.h` and `queryView.h`, and
reflection's `RelationOps` in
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
`NotARelationTag<T>`, and `hasComponent` asserts `NotARelationHas<T>`; the
relationship calls assert `RequireRelation<T>`, which
passes for any type in a build without codegen (`TRAITS_MADE`), where every
relationship has the default traits. `componentType<T>()` (registration.h)
reads the traits too: a relationship's `TypeInfo::relation` is set, its
`ComponentOps::add` is null, its `remove` unrelates, and its `has` and
`holders` are its sources (the engine-internal term `detail::SourceEnd<R>`,
R's own bit), which hold the data the serializer saves; `relationOps<T>()`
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
  change count, the three component ids, its policy and `one_to_one`), made
  at the type's first use and kept for the registry's life; `m_relationOf`,
  by component id (R's or `Targeted<R>`'s), points at it: one load from a
  type to its links. `m_relationBits`, `m_targetedBits` and
  `m_deleteTargetedBits` are the ids of every R, every `Targeted<R>`, and
  those of `delete`-policy types.
- R's data is R's own pool by source id. `Targeted<R>` (on every target) and
  `InRelation<R>` (on every entity at either end: R's bit or `Targeted<R>`'s)
  are signature bits alone: their pools exist, for the flush's removals, and
  stay empty, as nothing reads a slot of theirs. `settleEnd()` sets an
  entity's three bits of R from its links (R's while it links to a target,
  `Targeted<R>` while it has a source, `InRelation<R>` while either holds) in
  one change: each changed bit counted, and one sync of the lists naming any
  of them (merged into a per-depth scratch when more than one bit is named),
  so an add or a remove costs one change an end.
- The query term R is `InRelation<R>`'s bit (`TermBit` in `query.h`, in plain
  terms and inside `Any`, `With` and `Excluding`), so an either-end filter is
  one signature bit like any component, not a walk per row; `FILTERS_ONLY`
  makes `BoundOf` and `AnyBoundOf` bind nothing for it. `SourceEnd<R>` is R's
  own bit, for reflection's holders.
- Nothing is allocated per frame or per target: a table at a type's first
  use, a page per block of 64 ids it touches, and reused scratch
  (`m_relationScratch`, `m_removing`, `m_marked`) grown with the ids.

## Adding and removing

`addRelation<R>` makes R's table if needed, then `linkRelation()` checks
(source and target valid, the same registry, not itself; `one_to_one`: the
target's `first` is free) and logs a refusal. The same target again replaces
R's data only. A source with R to another target is unrelated first, with its
hooks (a retarget is a removal and an addition). Then the source is linked in
id order, R's data is put, and each end is settled, the source and then the
target, so R's lists' hooks read the data and the link.

`unrelate()` settles the source as if unlinked first, while its data and
link are still there for its lists' hooks, and with R's bit cleared, so a
hook can't give R back while it goes (a linked source without R's bit is one
losing it: `linkRelation()` refuses it, logged); then the target the same
way when this was its last source. Then it unlinks and drops R's data, and,
when any hooks ran, settles both ends again in case one joined R again.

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
   - As a source (each R bit): it's unlinked; a target living and not being
     removed is settled (a target left with no source loses `Targeted<R>`,
     and `InRelation<R>` unless it's a source too), with its hooks. One being removed keeps
     its bits for its own removal, which takes it out of the lists naming
     them.
   - As a target (each `Targeted<R>` bit): its sources are copied, then each
     one being removed is unlinked and left to its own removal, and each other
     (the `remove` policy) loses R: it's settled as if unlinked (its hooks
     read R's data, and `relation<R>()` gives an invalid view, as the target
     is already dead), then it's unlinked and R's data dropped.
   - So every node of a removed id ends unlinked, and a reused id starts
     clean: `createEntity()` touches no table.

An entity in no relationship costs two signature ANDs here.

## Reads

`relation<R>()`, `target<R>()` and `source<R>()` are
`Registry::relationEnd<R>()`: one node read through R's table, `to` for a
source (`getEntity(to)`, invalid for a dead target), `first` for a
`one_to_one` target; an ambiguous read (both ends, or a many-to-one target)
goes to `misreadRelation()`, which logs once per call site (a
`std::source_location` default argument) and type, the only allocation, on
that error path. `relations<R>()` is a `RelationRange` (`relationRange.h`):
the node's `to` (skipped when that target is already dead in a flush), then
its sources from `first`, a hop within a page read from the current node; it's
declared ahead of the registry, so its iterator makes handles through
`detail::EntityAccess::entityAt()`. `hasRelation<R>()` is `InRelation<R>`'s
bit; `hasRelation<R>(other)` reads both nodes' `to`. The hierarchy's child
walks are `linkWalks.h`'s `LinkRange` and `LinkRows`, stepping with
`DenseStep`.

## Read-only handles

`EntityView` holds an `Entity` and forwards its reads, `getComponent<T>()`
giving `const T*`. `Entity` converts to it; it never converts back
(`detail::EntityAccess::entity()` is the engine's own way, for the checked
`Registry::getEntity(const EntityView&)`). Relationship lookups give views
everywhere, as they can't tell a system from a service; so do the facilities'
answers about reached entities (`RaycastHit3D::entity`, a snapshot's filter,
`nav::AgentEvent::other`), and their questions about an entity take one.
