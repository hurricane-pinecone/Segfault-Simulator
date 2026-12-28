# Grass: internals

What it's for and how a game uses it:
[Grass](../../../../../docs/runtime/rendering/meshes-and-lighting/index.md#grass).
That page also describes the tiles, the growth passes and the measuring
switches.

## Data

- `GrassGround` (`engine/core/rendering/grass.h`): a mesh seen from above, a
  normal and height a texel (about 0.25 units), uploaded once. A big mesh has
  one only over a window around the camera, rebuilt as a background job and
  swapped in.
- `GrassMaps`: coverage, length, four data channels and bounds, a byte each, in
  `GrassTiles` of 16 texels a side. A tile that's one value keeps only that.
  Growth keeps a `GrassAnchor` a texel (when it changed and how it was), and how
  it is now is worked out from that, so growing grass costs nothing a frame on
  the CPU. The GPU is told a tile at a time, when it has changed by a step that
  would show.
- `GrassTrample`: the flattened grass, updated only where grass is down or a
  bender reaches.
- `GrassModule` uploads only what changed.

## Tiles

`GrassTileCache` (`engine/runtime/rendering/grassTiles.h`) keeps built blades on
the GPU, `kKeptBladeBytes` (16) each, in chunks of `kGrassChunk` (64) from a
`GrassChunkPool` (first fit, joined up when given back). Its `Limits`:

| Limit | Default |
| --- | --- |
| `startChunks` | 4096 (256k blades) |
| `softChunks` | 32768, past it unused tiles are let go |
| `mostChunks` | 131072 (8M blades, 128 MB) |
| `mostTiles` | 65536 |
| `unusedFrames` | 180 |
| `shrinksPerFrame` | 16 |

A tile keeps only the blades ranked low enough for its distance, at one of
`kTileLevels` (21) levels, and is built again with more as the camera nears. It
is also rebuilt when the maps or terrain under it change, and every tile is when
the ground, the placement or the blade settings change.

## Hidden tiles

`grassCulling.wgsl` takes the farthest view depth of the occlusion pass's half
size depths over blocks of the screen, in up to 6 levels stored as `R32Uint`.
`cs_count` drops a tile whose box is nowhere nearer than what's drawn over it.
It uses this frame's depth, so turning the camera leaves no holes.

## Shadows

Grass casts into the nearest `kGrassShadowCascades` (2) cascades, to at most
`kGrassShadowMostReach` (32), or `kGrassShadowOneMapReach` (8) with one map.

## Depth pre-pass

A depth pre-pass for blades is off by default: measured, placing the blades a
second time cost more than it saved in shading. `SFS_GRASS_PREPASS` turns it on
for comparing.
