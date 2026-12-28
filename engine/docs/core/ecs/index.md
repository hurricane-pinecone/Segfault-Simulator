# ECS internals

How component inheritance works inside the registry and its queries. What it's
for and how a game uses it:
[Component inheritance](../../../../docs/core/ecs/index.md#component-inheritance).

The code is `componentFamily.h`, `registry.h`, `registry.inl` and `query.h`
under `engine/include/engine/core/ecs/`, and `componentFamily.cpp` (the table),
`registry.cpp` (storage and lookup) and `query.cpp` (query signatures) under
`engine/src/core/ecs/`.

## Component families

A family is a root component and every type derived from it.
`detail::ComponentFamilies` is one table per process, indexed by component id:

| Array | Holds |
| --- | --- |
| `base` | the type's base, or `NO_BASE` |
| `root` | its family's root (itself for a type with no base) |
| `flags` | `Derived` (it has a base), `Extended` (types derive from it), 0 outside any family |
| `lineage` | its own bit and its bases' |
| `derived` | every type derived from it, at any depth |

`declareComponent<T, TBase>()` fills it, from generated registration (or by
hand for a type codegen doesn't read, as in tests). It is refused and logged
for a chain longer than `MAX_CHAIN` (4), a type that would be its own base, or
a new base for a type (or one derived from it) that a living registry stores.
`countComponentPools()` is how the table knows what is stored.

A component is plain data with one public, non-virtual base and no virtual
functions, so a member's base part starts at the member's own address.
`detail::memberAs<T>()` relies on that to turn a `void*` into any type of the
member's lineage.

## Storage

Each type still has its own `Pool`. Inheritance adds two things:

- An entity holding a member has every bit of its `lineage` set in its
  signature, so queries, hooks, observers and `hasComponent()` on a base need no
  code of their own.
- Reading a base needs to know which pool the member is in. For each family in
  use whose root is extended, the registry keeps a dense array of member
  addresses by entity id (`m_members`, a deque so each array's address is
  stable, found through `m_membersOf[root]`). It is made on first need and
  filled from what entities already hold.

An entity holds one member of a family at most, and `put()` refuses a second
one (`mayJoinFamily()`). Removing a base or a derived type removes the member:
`leaveFamily()` clears its whole lineage, syncs the queries once, then empties
the slot and destroys the component. While removal hooks run the bits are
already gone, so `getComponent()` of a base finds the member through
`leavingMember()`.

When several bits can change at once (a family member joining or leaving, or a
relationship end), `componentsChanged(id, before, changed)` merges the query
lists that name any of them into a scratch list per nesting depth, and syncs
each list once.

`getExactComponent<T>()` reads T's own pool only. Reflection's `ComponentOps`
use it so that tools handle each component type once.

## Query signatures

`QuerySignature::canonical()` drops terms that another term already says: a
base beside its derived type in `all`, and a derived type beside its base in
`any` or `excluding`. So two spellings of one query share one list.
`implies()` closes each side over `lineage` or `derived` before comparing.

## Cost

- A component in no family pays one flags test when it's added, removed or
  read.
- A base that others derive from is read through the member array: one more
  load than a plain component.
- Each family in use with an extended root costs one pointer per entity id.
- The merge scratch lists are reused, so a change allocates only when they grow.
