# Rendering: internals

What it's for and how a game uses it:
[Rendering](../../../../docs/runtime/rendering/index.md). How the shaders are
composed: [Shaders](../../shaders.md). Grass has its
[own page](grass/index.md).

## A frame's GPU work

`WebGpuRenderer` encodes in this order. The order matters where one pass reads
another's result.

1. Skinning.
2. Puddles, where they've changed.
3. Ambient occlusion's depth and normals, when ambient occlusion or contact
   shadows are on.
4. Grass culling, which reads that depth.
5. Grass growth, before the sun's shadows because the nearest blades cast into
   them.
6. Sun shadows, the rain map, point shadows.
7. The air grid, which reads the shadows.
8. The lit pass, temporal anti-aliasing, depth of field, bloom, exposure.

Each step has a `gpu/...` name in GPU timing.

## Air

Fog and the rain's veil near the camera are lit in a 3D texture
(`airVolume.wgsl`), 160 x 90 x 64 cells of `rgba16float`. Slices thin toward
the camera: a slice's far side is `(slice / slices)^2` of the grid's reach
(`FogSettings::litReach`) along the view.

- `cs_light` finds the light each cell's air scatters toward the eye: the sun
  through its shadows and the clouds, the cluster's lamps through their point
  shadows, and lightning. It looks somewhere else in the cell each frame (a
  Halton sequence of 16) and keeps 0.9 of the last frame's light, reprojected.
  Nothing is kept while lightning flashes, which would trail.
- `cs_gather` adds it up from the camera outward into what each cell adds and
  lets through.

`airSeen.wgsl` reads the grid in the lit pass, and finishes in closed form past
its reach. Without a grid it does the whole way in closed form. `air.wgsl` holds
the density and phase function both use, so the two always agree. Under a
physical sky `airAt()` then adds the clear air's own scattering toward the
horizon's colour.

The grid is on only with a physical sky, a perspective view, `litReach` above 0
and fog or rain in the air (`FramePlan::airGridOn()`), and never on OpenGL,
which has no arrays of cube shadow maps in compute. `lightReach.wgsl` holds what
light gets to a place, shared with the lit pass.

## Sun shadows

`sunShadow.h`. With 2 to 4 cascades, `fitSunCascades()` splits the view by the
practical split scheme and fits each slice's bounding sphere, so a cascade
keeps its texel size as the camera turns, snapped to whole texels so shadows
don't shimmer. The splits don't depend on what the camera looks at, so shadows
keep their sharpness as it zooms. The cascades share one depth atlas
(`shadowAtlasSize()`), and each neighbour blends over `CASCADE_BLEND` of a
cascade's half size.

## Depth of field

`postFocus.wgsl`, between the lit pass and bloom. Blur is a thin lens's circle
of confusion. The scene is halved with each pixel's signed blur radius in alpha
(`fs_prepare`). Near blur is spread over tiles (`fs_tiles`, `fs_spread`), so a
sharp pixel knows what's blurred over it. Far and near are gathered apart, 48
taps each, so a far blur never spreads over what's sharp in front of it.
`fs_combine` blends both over the full-size scene in place, and discards pixels
with neither, found from the tiles alone.

## Bloom

A chain of at most 6 levels: the blooming light is halved into level 0 and on
down, then each level is mixed into the one above. `BloomSettings::radius` sets
how much each level takes from the wider ones.

## Auto exposure

`exposure.wgsl`, one compute dispatch writing one pixel: the correction in
stops. It meters the lit scene on a 32 x 18 grid of points into a histogram of
third-of-a-stop bins, averages the share of the view between the settings' two
limits, and eases the last frame's correction toward what that asks for. The
dispatch runs when auto exposure is off too, and writes 0. It holds while
lightning flashes.
