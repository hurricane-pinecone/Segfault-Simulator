# 3D physics internals: queries

How `PhysicsSystem3D` answers queries on its live bodies. What they are and how
game code uses them: [3D physics](../../../docs/runtime/physics-3d/index.md).

## Overlap queries

`PhysicsSystem3D::overlap(shape, position, rotation, filter, out)` (the
`physics().overlap()` and `overlaps()` facility calls) is one Jolt
`NarrowPhaseQuery::CollideShape` on the live `JPH::PhysicsSystem`, on the
scene's thread.

- **The shape** is built in place, never on Jolt's heap: `collisionWorld::LocalShape`
  (in `collisionWorld3D.inl`) holds one `BoxShape`, `SphereShape` or
  `CapsuleShape` in a `std::optional` on the stack, marked embedded so no
  reference frees it. The `CollisionShape3D`'s offset and rotation (and the
  quarter turn that stands Jolt's Y-up capsule along Z) go into the query
  transform instead of a `RotatedTranslatedShape`. `collisionWorld::primitiveOf()`
  works out the sizes and that placement for both this and the snapshot's
  `build()`, so the two make the same shape.
- **The filter** runs at two levels. `OverlapBroadPhase` drops the static or
  the moving broad-phase layer (the system's two object layers map one to
  one onto broad-phase layers) when the filter leaves all of its kinds out,
  so a query that ignores moving bodies never walks their tree.
  `Impl::OverlapBodies` checks each candidate body under its lock: sensor
  flag and motion type first (on the `JPH::Body`), then, only when the
  filter has a layer mask or an ignore list, its record.
- **Body to record**: each body's user data is its entity's id, so
  `Impl::recordOf()` is `slots[id]` plus a check that the record holds that
  body. A record keeps `layers`, a bit for each of its colliders' layers,
  set when the body is made (a change of colliders rebuilds the body, and so
  the mask).
- **The result**: `Impl::OverlapEntities` is a `CollideShapeCollector` that
  writes the record's entity straight into the caller's span. Jolt calls
  `OnBody()` before a body's narrow-phase hits and hands them over together,
  so one flag per body keeps each entity once (a compound body may hit with
  several sub-shapes). It calls `ForceEarlyOut()` once the span is full: a
  span of one is the yes-or-no `overlaps()`.

**Memory and cost.** Nothing is allocated: the shape, the filters and the
collector are on the stack, the result goes to the caller's buffer, and
Jolt's convex-versus-convex test (GJK, then EPA for the depth) works in
fixed-size arrays. A query costs one AABB walk of the broad-phase trees it
keeps, plus one convex test per candidate body (one per sub-shape for a
compound), each preceded by a body lock read. The system's only new data is
the 4-byte `layers` mask per record.

**What it sees.** The bodies as Jolt has them: static bodies where `sync()`
last put them, dynamic ones where the last step left them, and kinematic
ones where their last `MoveKinematic` step took them, which may trail a
transform moved since by up to one step. Bodies made this update appear
after the next `sync()`.
