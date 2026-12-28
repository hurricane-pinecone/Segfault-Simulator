# Ground, wheels and marks: internals

What it's for and how a game uses it:
[Ground and wheels](../../../../docs/runtime/ground/index.md).

Ground has two halves that don't read each other. The **state** (how wet,
dense and rutted each cell is) is what a game plays by, and runs headless. The
**marks** (treads, ridges, footprints) are only drawn.

## State

`GroundComponent` (`engine/core/components/groundComponent.h`) holds a
`GroundGrid` (`engine/core/ground/groundGrid.h`): flat row-major arrays of
density, material index, rut and wetness, and a revision per tile of
`GroundGrid::TILE` (16) cells a side. Every setter goes through `set()`, which
bumps the tile's revision only when the value changes. Anything derived from
the cells compares revisions.

How ground gives under a load is worked out in one place, the pure functions of
`groundLaws.h` (`namespace ground`): softness, mud, sink, rest depth, packing
and ponding, each from a `GroundMaterial` and a `GroundState`. Don't work any of
these out elsewhere.

- `press()` presses the cells under a patch once. A patch smaller than a cell
  presses its cell by the share it covers.
- `roll()` presses the cells a moving patch has **left** since it last pressed,
  each once a pass however small the steps. `GroundTrack` keeps where it has
  pressed up to. The cells still under the patch are left alone, so a wheel
  never finds its own rut.
- `under()` reads what a patch finds, each cell weighted by how much of it is
  covered.

## Systems

`addStandardScene` adds `GroundSystem`, then `WheelSystem`, before any game
system, so each step presses what moved up to the end of the last.

`GroundSystem` makes each ground's cells to cover its mesh's world bounds once
the mesh has loaded (unless the grid was already made). Each update it reads
every ground and its resolved materials into two reused vectors, which `at()`
and `mostSink()` answer from. They're read again early if a ground came or
went. `at()` is a linear scan of the grounds.

`WheelSystem` does three things each update:

1. For each vehicle, sets `mostSink` and measures `wheelbase`, `fixedAxle` and
   the wheels' span. It measures again only while the wheelbase is unknown or
   after a `WheelComponent` came or went.
2. For a vehicle with a dynamic body and a spec, runs the suspension: one
   `raycastAll` a wheel (skipping the vehicle's own colliders), a spring and
   damper sized from the wheel's share of the mass and its `sag`, then drive,
   brake and lateral grip capped at the load times `grip`. All wheels read the
   body's motion before any pushes it, then the impulses are applied together.
   Each wheel stops only half its slide a step (`STOPPED_A_STEP`), or together
   they would swing the body back.
3. For every wheel over ground, writes `WheelComponent::ground` and, if it has
   a load, calls `roll()` and sends `GroundPressedEvent`. A wheel off the
   ground has its track reset, so it starts again where it lands.

A wheel's pressure is its load times gravity over its contact patch
(`contactLength`, or 0.7 of its radius, by its width).

## Marks

`facility::Ground::imprint()`, `level()` and `weather()` queue a `GroundMark` on
`GroundComponent::marks`, only where something is presented.
`DeformationModule` (a render module) drives the rest:

- `MarkGatherer` looks at every `DeformerComponent` mesh. One that has gone its
  stride becomes a `MarkPress` with all it takes to press it copied, including
  a `SoftnessPatch` from the cells. At most `MOST_WAITING` (4) presses of a mesh
  wait for the worker; after that it isn't pressed again until they've gone,
  and then along all the way it went, so a slow worker never builds a backlog.
- `GroundMarks` owns a ground's marks. One job at a time works it (`work()`),
  and the game never reads it. It holds a `DeformationMap` with every mark in
  full, and `LEVELS` (4) nested windows of `WINDOW` (1024) texels round the
  view, `SCALES` times coarser (1, 2, 4, 16). A job hands back only the blocks
  the GPU is missing.
- `MarkPresser` presses a mesh's underside along the way it went, in scratch
  it reuses. One belongs to whatever presses one map at a time.
- Past `GroundComponent::mostImprints` the oldest imprints are smoothed back
  out, where nothing has changed them since. Weathering does at most
  `MOST_WEATHERED` (32) tiles a job.

The module draws a patch of `PATCH_RINGS` (4) rings around where the view meets
the ground, `PATCH_SPACING` (4 cm) between vertices at the middle, displaced on
the GPU by the windows. The terrain's own mesh is cut away under it, and the
ground beyond is parallax mapped. Puddles are told of the change at most every
`PUDDLE_INTERVAL` (0.5 s). The patch isn't drawn when its finest triangles
would be under `PATCH_LEAST_PIXELS` across.

The frame never waits for a job: marks appear a moment after what made them.

## Cost

- Simulation: per wheel, one ground lookup and the cells under its patch; per
  sprung wheel, one raycast. The ground and wheel lists are reused.
- Cells: 3 floats and a byte a cell, and a revision a tile.
- Rendering: the gathering is on the main thread, the pressing on a worker.
  `SFS_DEFORMATION_NO_PRESS` and `SFS_DEFORMATION_NO_PATCH` measure each part.

## Tests

`groundTests`, `groundMarksTests`, `deformationTests` (core),
`markGathererTests`, `wheelSystemTests` (runtime).
