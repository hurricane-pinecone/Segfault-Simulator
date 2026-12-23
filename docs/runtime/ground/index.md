# Ground and wheels

Ground that gives: boots sink into snow, tyres rut wet soil, a track gets
packed hard with use. This page covers the ground's state (`GroundComponent`)
and the wheels that roll on it (`WheelComponent`). The marks you see in it, the
treads and ridges, are [deformation](../rendering/meshes-and-lighting/index.md#deformation).

## Ground

Put a `GroundComponent` on a terrain and list what it's made of. Its state is a
grid of square cells over the terrain's mesh, each with:

| Per cell | Meaning | Who usually changes it |
| --- | --- | --- |
| Material | Which of the component's `materials` it is | Your game |
| Wetness | 0 dry to 1 waterlogged | Your game: rain, drying, streams |
| Density | 0 loose to 1 packed | Whatever presses it; your game where it's worked |
| Rut | How deep it's pressed in, metres | Whatever presses it; your game where it's levelled |

`cellSize` (0.32 m) is a cell's side. The cells are made once the mesh has
loaded, or by your game with `GroundGrid::make()` when they must line up with a
grid of its own.

### Materials

A `GroundMaterial` is an asset: snow, mud, sand, turf. The fields that matter
most:

| Field | Meaning |
| --- | --- |
| `referenceSink`, `referencePressure` | How far that pressure (kPa) sinks into it at its softest |
| `sinkExponent` | How much further more pressure sinks |
| `maxSink` | The deepest anything sinks |
| `firmBelow`, `softAbove`, `drySoftness` | How wetness softens it |
| `looseSink`, `packedSink` | How its density changes the sink |
| `muddyAbove`, `mudSink` | When it turns to mud, and how much further things sink then |
| `packing`, `dryPacking`, `wetPacking` | How much of what's left to fully packed one pass packs |

Snow with no weather is one material with `drySoftness` 1: it's always soft, and
its wetness is never touched.

### From a game

Through `ground()` (the ground [facility](../facilities/index.md)), got where
it's used:

- `grid(entity)` is a ground's `GroundGrid`, to read or write in place. There's
  one copy of the state, and it's this one.
- `at(point)` is the state at a point.
- `press(patch, pressure, by)` presses once: a footstep, a dropped crate.
- `under(patch, pressure)` is what a patch would find there: how far down it
  rests, how soft, muddy, wet and rough it is.
- `loosen(entity, cells, density)` works cells: they're level again, and that
  dense.

```cpp
// Rain, on every cell.
if (sfs::GroundGrid* grid = ground().grid(field))
  for (std::size_t i = 0; i < grid->wetnesses().size(); ++i)
    grid->setWetness(i, glm::min(grid->wetnesses()[i] + soaked, 1.0f));
```

The marks drawn in the ground are asked for here too: `imprint()`, `level()`
and `weather()` ([Deformation](../rendering/meshes-and-lighting/index.md#deformation)).

Listen for `GroundPressedEvent` to react to what presses the ground, such as
wearing grass away: it names the wheel (or what `press()` was given), the
stretch pressed and the pressure.

A setter bumps the revision of the cell's tile (`GroundGrid::TILE` cells a
side) when the value changes. Anything you work out from the cells, such as a
painted map, compares `revision(tile)` with what it last saw.

## Wheels

A `WheelComponent` goes on the node that turns, below a vehicle or anything
else that rolls. `radius` and `width` left at 0 are measured from its mesh, and
its axle is the way its mesh is round about. Mark the wheels that steer (`steered`)
and those the engine turns (`driven`).

`WheelSystem`, which every standard scene has, finds the ground under each
wheel (`WheelComponent::ground`), then ruts and packs the ground the wheel has
left. A wheel never finds its own rut; one following in its track does. A pass
leaves the same ground however fast it goes.

It also works out each `VehicleComponent`'s `wheelbase` and `fixedAxle`, from
its spec or, where the spec has none, from its wheels. Navigation plans by
those, and leaves out a vehicle that has neither. Its `mostSink` is the furthest
the scene's ground can let it down (the deepest `maxSink` of its materials):
navigation plans raised parts, a lifted bucket say, that much lower, so what
they pass over is cleared wherever the ground is soft.

There are two ways to move a vehicle:

- **Physics moves it.** Give it a `RigidBody3DComponent` that isn't kinematic,
  and a collider that clears the ground. Each wheel's `suspension` holds it up,
  and the wheels push, brake and hold the road within their `grip`. Drive it by
  writing `VehicleComponent::controls`: `throttle`, `brake` and `steer`.
- **Your game moves it.** Write each wheel's `load` (kilograms), place the
  vehicle yourself, and rest it by what its wheels found: `ground.rest` is how
  far below the unpressed surface each one sits.

To say more of a wheel than the engine does, derive your own
([component inheritance](../../core/ecs/index.md)):

```cpp
struct [[sfs::component]] TruckWheel : sfs::WheelComponent
{
  float tyreWear = 0.0f;
};
```

`WheelSystem` rolls it like any other.
