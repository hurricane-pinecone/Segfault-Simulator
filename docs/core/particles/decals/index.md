# Decals & splatter

A decal is a **permanent mark stamped onto a surface** where a particle lands —
blood pooling on the ground, streaking down a wall, soaking into a platform. This
page is the authoring side: what a mark looks like and how it's shaped. *Enabling*
stains in a game (wiring collision + the decal sink) is runtime — see
[Particles in your game](../../../runtime/particles/index.md#making-decals-stick).

## Landing behaviour

For a particle to land and mark, give its effect a ground behaviour:

```cpp
d.ground = sfs::GroundBehavior::Die;  // land, stamp, vanish (most splatter)
//          GroundBehavior::Stick     // land and linger for stickDuration
//          GroundBehavior::None      // ignore the ground (no decal)
```

## Tuning the splatter look

The `decal` sub-spec controls the mark. A hit produces a soft **pool** plus a few
crisp directional **streaks**, scaled by how fast the particle was travelling:

```cpp
d.leavesDecal = true;
d.decal.look = sfs::ParticleShape::Radial; // mark texture (or decal.texture for custom art)
d.decal.useParticleColor = true;           // tint from the particle's current colour
d.decal.impactRef = 500.0f;                // speed at which streaks elongate/fan fully
d.decal.pool.size = {6.0f, 16.0f};         // soft pool footprint
d.decal.pool.alpha = 0.85f;
d.decal.streaks.maxCount = 2;              // crisp streaks flung along the impact
d.decal.streaks.width = 1.5f;
```

A mark is lit as its surface says: `decal.normalTexture` (a normal map,
`"asset:<id>"` of a texture, turned with the mark) and `decal.roughness` (1
matte, like dust or paint; low, like blood or oil, glossy, so a light or a
bright sky glints off it). A normal map whose edge rises like a pool's
meniscus is what reads as wet: the rim tilts toward the lights and catches
them where a flat mark wouldn't. Each look (texture, normal map, roughness)
is one material, drawn in one batch.

`impactRef` is in the effect's velocity units (a few tiles/sec in an isometric
game, a few hundred px/sec in a flat game in pixels), so set it to roughly the
speed at which you want a hit to read as a full directional splash.

## Surfaces

What a particle lands on depends on the collision source the game turned on
(see [Making decals stick](../../../runtime/particles/index.md#making-decals-stick)),
and the mark adapts to it:

- **On a terrain** (an `ITerrainSurfaceSource`, such as a voxel world):
  - **Ground**: a pool with directional streaks where it landed.
  - **Wall**: a particle that runs into a taller tile hits its camera-facing
    face: splatter at the impact height, scattered along the travel direction
    (faster hits throw a wider splash), with a drip running down from the hit.
  - **Water**: a single mark that fades over time.
- **On colliders** (`SolidObject` + `BoxCollider2D`): the mark is stamped onto
  the collider it hit and clipped to it, so it never spills off a platform.

Marks from particles lie flat on the game's plane. A 3D game lays marks on
walls, cars and bodies itself, as [projected marks](#projected-marks).

## How marks are kept

Each mark is a tinted image lying on the game's plane, drawn by the
`DecalModule` the game gave as the sink. Lasting marks stay until there are
too many: the module keeps at most `setMaxDecals(n)` (20000 by default, the
oldest going first), and `setCoverage(cellSize, perCell)` caps the lasting
marks on each spot of the plane (4 by default), so a spot hit again and again
loses its oldest marks rather than piling up more. Every mark is drawn every
frame, so this bound is what keeps a long fight's blood cheap: marks drawn
over one another cost the GPU for each layer. With no `cellSize` (the
default) a mark's spot is a square twice its own size, so marks of any size,
in any game's units, are kept about four deep; a big pool and the small
drops on it are counted apart. Fading marks (water, drips) aren't counted,
and go when they've faded.

Marks live in one ring of plain records and their spots in one
open-addressed table, each allocated as it first fills; laying or losing a
mark costs the same however many there are.

## Laying marks directly

A game can lay authored marks itself rather than from particles, as most
shooters do (a splash on the ground behind each hit, a pool under a body):
`decals().add()` (the decals facility, on any System, Service, GameObject or
Scene: `<engine/runtime/facilities/decals.h>`) with a `DecalSpawn`. It does
nothing in a scene that draws no marks (a headless run), and says so by giving
`false`. `decals().setStainLayer()` sets how the stain layer that merged marks
join looks. Its `textureId` and `normalTextureId` point at the look's
names, `rotation` turns it (the image's +x along it), and `spreadTime` makes
it well up from a fifth of its size to all of it over that many seconds:

```cpp
sfs::DecalSpawn pool;
pool.worldPos = glm::vec2(body.position);
pool.size = glm::vec2(1.8f);
pool.color = glm::vec4(0.2f, 0.008f, 0.006f, 1.0f);
pool.textureId = &spec.poolTexture;
pool.normalTextureId = &spec.poolNormal;
pool.roughness = 0.08f;
pool.spreadTime = 5.0f;
pool.clipping = sfs::Clipping::None;
decals().add(pool);
```

## Merging marks

Marks drawn one by one stack: where two overlap, both edges show and their
colours double up. A mark spawned with `merge = true` (on the ground) is
instead stamped on the GPU into the module's **stain layer**, one surface on
the ground: overlapping marks become one shape, their colours blend, and the
wet rim the layer works out from their coverage runs round the outline of
the whole, never through it. Its image gives only its shape (its alpha); the
layer gives the surface:

```cpp
sfs::StainLayerSettings stains;
stains.texel = 0.02f;      // world units a texel (detail)
stains.maxTiles = 256;     // tiles kept (256 KB of GPU memory each)
stains.roughness = 0.08f;  // wet
stains.rimWidth = 0.05f;   // the raised edge round a stain
stains.depthShade = 0.35f; // a deep middle, darker
decals().setStainLayer(stains);

spawn.merge = true;
decals().add(spawn);
```

How it works (`stains.h`):

- The layer is a texture array of tiles, 256 texels square, made only where
  something's stained. A mark is stamped (a quad, its image's alpha tinted
  by its colour, premultiplied "over" what's there) into each tile it
  reaches, gutter included, so the rim carries on across tile edges.
- A spreading mark (`spreadTime`) is stamped again ten times a second as it
  grows.
- Each tile is drawn only where it's stained: a quad for each run of
  stained cells (an eighth of a tile), lit with the layer's roughness, its
  normal tilted by the coverage around each point.
- Marks last until the layer runs out of tiles, when the tile stained
  longest ago is emptied for the next. They don't fade or clip, and they
  lie on the plane at elevation 0.
- Stamping costs a render pass for each tile stamped that frame (nothing
  otherwise). Drawing costs one see-through quad per run of stained cells,
  however many marks lie there.

Where the renderer has no stain layers, or in a flat 2D game whose plane is
the screen, marks to merge are drawn one by one, as other marks are.

## Projected marks

In a 3D scene a mark can be projected onto whatever surfaces lie in a box,
as Unity's Decal Projector and Godot's Decal node do: a wound on a body, a
spatter on the wall behind it, a scorch across a car door. Give the spawn a
`depth` (how far the box reaches through the surface, in metres) and the
surface's outward normal as `facing`; its middle is `worldPos` at
`elevation`, and its image is `size` across, turned by `rotation` about the
normal. Give it an entity to `follow` and it moves and turns with that
entity, and goes when the entity does:

```cpp
const std::optional<sfs::RaycastHit3D> hit =
    physics().raycast(sfs::Ray{shot.point, shot.direction}, 2.5f);

if (hit)
{
  sfs::DecalSpawn spatter;
  spatter.worldPos = glm::vec2(hit->point);
  spatter.elevation = hit->point.z;
  spatter.facing = hit->normal;
  spatter.depth = 0.5f;
  spatter.size = glm::vec2(0.9f);
  spatter.color = glm::vec4(0.2f, 0.008f, 0.006f, 1.0f);
  spatter.roughness = 0.1f;
  spatter.textureId = &spec.splatTexture;
  spatter.follow = hit->entity; // a car drives off with it
  decals().add(spatter);
}
```

A mark laid in the world by hand, not in play, is a `DecalProjectorComponent`
(a painted sign, an oil stain draped over a curb): its box sits on its
entity, `size` metres wide, long and deep, and projects along the entity's
-Z (down, unturned). Turn the entity to aim it.

How it's drawn:

- The renderer lays each mark on the surfaces in its box as it lights them,
  before rain wets them: the mark's colour, roughness and (with a
  `normalTextureId`) its normal take the surface's place where its image is
  solid, so it's lit, shadowed and wetted as the surface is. It fades toward
  the box's front and back and on surfaces turned away from it (a
  projector's `angleFade`). Foliage and grass blades take none.
- Projected marks are listed in the light clusters (see
  [Point lights](../../../runtime/rendering/meshes-and-lighting/index.md)),
  each in the clusters its box reaches, so a pixel looks only at the few
  near it. A cluster lists at most 32; a frame draws at most 4096.
- Their images share the decal atlas, one texture of `decals().setAtlasSize()`
  texels square (2048 by default), a colour page and a normal-map page, each
  with mip levels (5: full size down to a sixteenth): about 43 MB of GPU
  memory at 2048, 171 MB at 4096. Each image is placed once, the first time
  it's drawn, shrunk to a quarter of the atlas if it's bigger, and its smaller
  sizes made then (colour averaged as light, weighted by how solid each texel
  is, so edges don't darken). A pixel reads the size whose texels are about
  as big as it is on the surface, so a mark far off doesn't shimmer. Images
  sit in cells of whole 16-texel blocks, so they don't bleed into each other
  at any size. A full atlas logs a warning and its newest images go undrawn. A
  new size (rounded down to 16 texels) makes the atlas again and lays the
  images in again as they're next drawn.
- Kept marks are a ring of plain records (`setMaxProjected()`, 2048 by
  default, the oldest overwritten first), aged and handed to the frame in one
  pass; nothing is allocated a frame once they're laid.
- A renderer without a decal atlas (a 2D backend, a test's) lays a mark with
  depth flat on the plane instead. A headless run keeps none.

## Custom splatter topology

To replace the default pool-and-streaks pattern entirely, implement `ISplatterShaper`
and point the spec at it — it produces the set of marks for each hit:

```cpp
d.decal.shaper = &myShaper; // owned by you
```

The default (`defaultSplatterShaper()`) is used when `shaper` is null.
