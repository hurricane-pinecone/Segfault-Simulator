// The lit pass's vertex stage for grass (after meshLit.wgsl, whose fragment
// stage lights it like any surface, with the field's material).
//
// Each instance is one blade, as meshGrassGrow.wgsl grew it this frame,
// drawn as a triangle strip up it: two vertices a row for its segments' rows
// from the root, then the tip, along its curve (grassBlade.wgsl), tapering
// to a point. Near where its detail drops, it takes on the shape it'll have
// with half the segments (its morph), so it doesn't change when it does.
// With the depth pre-pass (off by default, see WebGpuRenderer), their depth
// is drawn first (vs_depth) and they're lit where it's equal: each pixel
// shades only the nearest blade, not the many behind it.
//
// Before the blades, the ground they grow on is drawn again in their colour
// (vs_ground, fs_ground), as much as they cover it: so the gaps between
// blades look like grass. As the blades thin out to none it takes on how
// they look from afar, and carries on so out to the horizon.
//
// There are a great many blades, each a few pixels across but the nearest,
// so what each vertex hands on to its fragments costs as much as what they
// do with it: a vertex hands on as little as it can (BladeOut), and the
// fragments take what's the same all over the blade from the blade itself.
// What barely changes along a blade is found at its vertices, not at each of
// its points, where it pays (GRASS_AT_VERTICES): the rain always; the air
// and the clouds' shadow on the nearest blades, the clouds' shadow on the
// rest, and the sun's shadows on the far ones. All but the nearest
// list's are lit at their vertices altogether, where their material can be
// (meshGrassVertexLit.wgsl).

// GrownBlade, Grass and the blade's shape: grassBlade.wgsl (before this).

// What a pipeline's blades find at their vertices (shadeSeen()'s Found, see
// meshLit.wgsl), as bits: 1 what the air does (airAt()), 2 the clouds'
// shadow (cloudShadowAt()), 4 the sun's shadows (sunVisibility()) past
// grass.vertexSun.x, a blade at a time over the band of grass.vertexSun.y
// past it (by a number of its own, so they change over one by one, and stay
// changed wherever the camera goes; out there neither the blades' own
// shadows nor those of anything else change much along one). The nearest
// list's blades (many pixels each) find the air and the clouds there (3);
// farther ones (a few pixels each: as many points as vertices, so only
// what's dearest at a point) the clouds and the sun (6).
override GRASS_AT_VERTICES: u32 = 0u;

// How shut in a point `t` up a blade `height` tall is by the blades around
// it (the lit pass's SurfaceIn::grass.w): most at the root, none at the tip,
// and less in short grass, which has less over it. It takes the sky's light
// there and some of the sun's, so a field looks deep at any distance, past
// where its blades' own shadows are drawn.
fn deepIn(height: f32, t: f32) -> f32 {
  let below = 1.0 - t;
  return grass.shadow.x * below * sqrt(below) * mix(0.35, 1.0, smoothstep(0.03, 0.3, height));
}

// How much of the sun's light the blades over it leave a point `t` up blades
// `height` tall, on average: what their shadows take there, where they're not
// in the sun's shadow maps. Light crossing leaves falls off by how many it
// meets (Beer's law): those above it (they taper, so most are low down), and
// more the lower the sun, as it comes through more of the field.
fn sunThroughBlades(height: f32, t: f32) -> f32 {
  return exp(-bladesOverRoot(height) * bladesAbove(t));
}

// How much of blades `height` tall the sun's light would cross to a root, if
// they didn't taper...
fn bladesOverRoot(height: f32) -> f32 {
  let up = clamp(normalize(frame.sunDirection.xyz).z, 0.1, 1.0);
  return grass.vertexSun.z * height * sqrt(1.0 - up * up) / up;
}

// ...and what share of that is above a point `t` up them.
fn bladesAbove(t: f32) -> f32 {
  return 2.0 / 3.0 - t + t * t * t / 3.0;
}

// How much of blades' shadows is in the shadow maps so far away: all of it
// near, none past their reach (as meshGrassShadow.wgsl narrows them).
fn bladeShadowsAt(away: f32) -> f32 {
  return 1.0 - smoothstep(grass.shadow.y * 0.7, grass.shadow.y, away);
}

// A blade's vertex, for its fragments: as little as can be (what's the same
// all over the blade they take from the blade, see bladeVertexOut()).
//
// Its values are taken at the middle of what of a pixel the blade covers
// (centroid), not at the pixel's middle: a far blade is a sliver, often
// covering a few of a pixel's samples (MSAA) but not its middle, and its
// values carried on past the triangle out to there can be anything (a
// blade tens of times too bright: a flash).
//
// Its position is invariant: the depth pre-pass (vs_depth) places it with
// the same sums, so the lit pass finds its depth there exactly (equal).
struct BladeOut {
  @builtin(position) @invariant clip: vec4f,
  @location(0) @interpolate(perspective, centroid) worldPosition: vec3f,
  @location(1) @interpolate(perspective, centroid) normal: vec3f,
  // x how far up it (0 root, 1 tip), y across it (its uv.x), z how shut in by
  // the blades around (deepIn()), w how wet (surfaceWetness())
  @location(2) @interpolate(perspective, centroid) along: vec4f,
  @location(3) @interpolate(perspective, centroid) dripped: f32, // dripLineWetness()
  @location(4) @interpolate(flat) blade: u32, // which, in `blades`
  // What it found at its vertices (GRASS_AT_VERTICES; sun below 0 where
  // it's found at each point).
  @location(5) @interpolate(perspective, centroid) air: vec4f,
  @location(6) @interpolate(perspective, centroid) clouds: f32,
  @location(7) @interpolate(perspective, centroid) sun: f32,
  @location(8) @interpolate(flat) tone: f32, // how light it is, of its tuft's
}

@group(2) @binding(0) var<storage, read> blades: array<GrownBlade>;
@group(2) @binding(1) var<uniform> grass: Grass;
@group(2) @binding(2) var trampleMap: texture_2d<f32>; // rg direction, b how flat
@group(2) @binding(3) var trampleSampler: sampler;
@group(2) @binding(4) var dataMap: texture_2d<f32>; // the maps' data channels
// As they are now (growing, GrassMaps::nowPixels()): r coverage, g length, b
// the band, a bounds.
@group(2) @binding(5) var shapeMap: texture_2d<f32>;
// Counting the blades' work (SFS_GRASS_STATS): the fragments each pixel
// shades (fs_counted), a row grass.shadow.w long.
@group(2) @binding(6) var<storage, read_write> fragmentCounts: array<atomic<u32>>;
// Where the list drawn starts in `blades` (x).
@group(2) @binding(7) var<uniform> grassList: vec4u;
// The splat map of the terrain the grass grows on (its ground's material),
// for its ground past the maps (see fs_ground; a stand-in without one).
@group(2) @binding(8) var farSplat: texture_2d<f32>;
// Its ground's deformation windows (r: the offset, m; see grassDeformAt()).
@group(2) @binding(9) var grassDeformMap: texture_2d_array<f32>;
// The field it grows by (vigour; its ground's, at its vertices).
@group(2) @binding(10) var vigourMap: texture_2d<f32>;

// A blade's vertex as placed (bladePoint()): the blade, how far up the
// grass round it (upAmong()), which side, where, which way along it, and how shut in.
struct BladePoint {
  b: Blade,
  up: f32,
  side: f32,
  position: vec3f,
  along: vec3f,
  deep: f32,
  one: TuftBlade, // which of its tuft's blades
  at: u32,        // where it (or its tuft) is in `blades`
}

// Where a blade's vertex is: vs_main's and vs_depth's, the same sums.
fn bladePoint(index: u32, instance: u32) -> BladePoint {
  let perTuft = u32(grass.blade.z);
  let at = grassList.x + instance / perTuft;
  let grown = blades[at];
  let pressed = textureSampleLevel(trampleMap, trampleSampler,
                                   (grown.root.xy - grass.trample.xy) * grass.trample.zw, 0.0);
  let b = bladeAt(grown, grass.blade.x, pressed);
  let height = b.height;
  let segments = b.segments;

  // Which of its tuft's (a single one: in its middle, as tall as it is).
  var one = TuftBlade(grass.blade.z * 0.5, 1.0, 0.0, 1.0);
  if (perTuft > 1u) {
    one = tuftBlade(grown.look.z, instance % perTuft);
    if (!tuftBladeStands(grown.look.z, instance % perTuft)) {
      one.tall = 0.0;
    }
  }

  // Where up the blade this vertex is: a row's left or right, or the tip.
  let row = min(index / 2u, segments);
  let t = f32(row) / f32(segments);
  let side = select(f32(index % 2u) * 2.0 - 1.0, 0.0, index >= 2u * segments);

  var center = bladeMiddle(b, one, t);
  var along = bladeAlong(b, t * one.tall);
  // Full width low down, narrowing to a point.
  var half = b.width * 0.5 * (1.0 - t * t);
  var up = upAmong(b, one, t);
  var deep = deepIn(height, up);
  // Toward the coarser blade's shape: on the straight line between the rows
  // either side that it has, as wide as it is there, and shaded as it is.
  if (b.morph > 0.0 && segments > 1u) {
    let coarse = f32(segments / 2u);
    let low = min(floor(t * coarse) / coarse, 1.0 - 1.0 / coarse);
    let high = low + 1.0 / coarse;
    let s = (t - low) * coarse;
    center = mix(center, mix(bladeMiddle(b, one, low), bladeMiddle(b, one, high), s), b.morph);
    along = normalize(mix(along, mix(bladeAlong(b, low * one.tall), bladeAlong(b, high * one.tall), s), b.morph));
    let narrows = mix(1.0 - low * low, 1.0 - high * high, s);
    half = mix(half, b.width * 0.5 * narrows, b.morph);
    let lowUp = upAmong(b, one, low);
    let highUp = upAmong(b, one, high);
    up = mix(up, mix(lowUp, highUp, s), b.morph);
    deep = mix(deep, mix(deepIn(height, lowUp), deepIn(height, highUp), s), b.morph);
  }
  if (one.tall == 0.0) {
    half = 0.0;
  }
  return BladePoint(b, up, side, center + b.across * (side * half), along, deep, one, at);
}

// How far up the grass round it a point `t` up a blade is, to be shaded by (1:
// its height on average, and over): a short one's tip is down among the
// others, not as bright as theirs, by grass.vertexSun.w of the way to that.
fn upAmong(b: Blade, one: TuftBlade, t: f32) -> f32 {
  let among = select(b.shape.w * 2.0, one.tall, grass.blade.z > 1.5);
  return min(t * mix(1.0, among, grass.vertexSun.w), 1.0);
}

// The middle of a blade `t` up it: along its tuft's curve, at its place across it.
fn bladeMiddle(b: Blade, one: TuftBlade, t: f32) -> vec3f {
  return bladeCenter(b, t * one.tall) + b.across * tuftAcross(one.middle + one.drift * t * t, b.width);
}

// The depth pre-pass: a blade's vertex, its position only (as vs_main's), so
// the lit pass shades only the nearest blade at each pixel (testing for
// equal depth), however many lie behind it.
@vertex
fn vs_depth(@builtin(vertex_index) index: u32, @builtin(instance_index) instance: u32)
    -> @builtin(position) @invariant vec4f {
  return frame.viewProjection * vec4f(bladePoint(index, instance).position, 1.0);
}

@vertex
fn vs_main(@builtin(vertex_index) index: u32, @builtin(instance_index) instance: u32) -> BladeOut {
  return bladeOut(bladePoint(index, instance));
}

// A blade's vertex, with what it finds there (GRASS_AT_VERTICES).
fn bladeOut(point: BladePoint) -> BladeOut {
  let b = point.b;
  let shape = b.shape;
  let across = b.across;
  let ground = b.ground;
  let t = point.up;
  let side = point.side;
  let along = point.along;
  let deep = point.deep;
  let position = point.position;

  // Its face, turned to the camera (blades show both sides), rounded across
  // its width and softened toward the ground's, so a field shades smoothly.
  var normal = normalize(cross(across, along));
  let turned = dot(normal, frame.cameraPosition.xyz - position) < 0.0;
  if (turned) {
    normal = -normal;
  }
  normal = normalize(normal + across * (side + point.one.drift / 0.7) * 0.3 + ground * 0.6);

  var out: BladeOut;
  out.clip = frame.viewProjection * vec4f(position, 1.0);
  out.worldPosition = position;
  out.normal = normal;
  // How wet it is in the rain, here rather than at each of its points.
  out.along = vec4f(t, side * 0.5 + 0.5, deep, surfaceWetness(position, normal));
  out.dripped = dripLineWetness(position, normal);
  out.blade = point.at;
  out.tone = point.one.tone;
  if ((GRASS_AT_VERTICES & 1u) != 0u) {
    let air = airAt(position);
    out.air = vec4f(air.added, dot(air.through, vec3f(0.2126, 0.7152, 0.0722)));
  }
  if ((GRASS_AT_VERTICES & 2u) != 0u) {
    out.clouds = cloudShadowAt(position);
  }
  out.sun = -1.0;
  if ((GRASS_AT_VERTICES & 4u) != 0u) {
    let away = distance(b.root, frame.cameraPosition.xyz);
    if (away > grass.vertexSun.x + grass.vertexSun.y * fract(shape.z * 151.31 + shape.x * 37.31)) {
      // (Off the side its fragments light: the one the rasterizer finds
      // facing the camera, which isn't the one turned to it.)
      out.sun = sunVisibility(position, normal * select(1.0, -1.0, turned));
    }
  }
  return out;
}

// A blade's fragment, lit as any surface (a back face lit as seen, as fs_main
// does).
fn shadeBlade(in: BladeOut, front: bool) -> vec4f {
  var seen = bladeVertexOut(in);
  seen.normal = select(-seen.normal, seen.normal, front);
  var found = bladeFound(in, seen.normal);
  found.sun *= bladeSunShare(in);
  return shadeSeen(seen, found);
}

// What a blade's light takes that was found at its vertices, and what's found
// here (`normal` the side that's lit); the sun's before the share of it the
// blades over it leave (bladeSunShare()).
fn bladeFound(in: BladeOut, normal: vec3f) -> Found {
  var air = Air(vec3f(0.0), vec3f(-1.0));
  if ((GRASS_AT_VERTICES & 1u) != 0u) {
    air = Air(in.air.rgb, vec3f(in.air.w));
  }
  let clouds = select(-1.0, in.clouds, (GRASS_AT_VERTICES & 2u) != 0u);
  var sun = select(-1.0, in.sun, (GRASS_AT_VERTICES & 4u) != 0u);
  if (sun < 0.0) {
    sun = sunVisibility(in.worldPosition, normalize(normal));
  }
  return Found(air, clouds, sun, false);
}

// How much of the sun's light the blades over a blade's point leave it, where
// their shadows aren't in the maps: what they'd take on average, so the field
// is as bright either side of their reach.
fn bladeSunShare(in: BladeOut) -> f32 {
  let shadowed = bladeShadowsAt(distance(in.worldPosition, frame.cameraPosition.xyz));
  if (shadowed >= 1.0) {
    return 1.0;
  }
  return mix(sunThroughBlades(blades[in.blade].root.w, in.along.x), 1.0, shadowed);
}

// A blade's point as the lit pass's fragment stage takes it (meshLit.wgsl):
// what's the same all over the blade from the blade itself.
fn bladeVertexOut(in: BladeOut) -> VertexOut {
  let grown = blades[in.blade];
  let shape = unpack4x8unorm(grown.look.z);
  let t = in.along.x;
  var out: VertexOut;
  out.clip = in.clip;
  out.worldPosition = in.worldPosition;
  out.normal = in.normal;
  // Lighter or darker, a little yellower or bluer: no two alike; and darker
  // down in the grass, where less light gets in.
  let tone = fract(shape.z * 113.17);
  let light = (0.82 + tone * 0.3) * in.tone;
  let shift = (fract(shape.z * 7.31) - 0.5) * 0.16;
  out.vertexColor = vec3f(light * (1.0 + shift), light, light * (1.0 - shift)) * mix(0.55, 1.0, t);
  out.uv = vec2f(in.along.y, 1.0 - t);
  // (Its tile built lately, in the debug view (SFS_GRASS_TILES): blue, or
  // magenta for an edit; see bladeAt().)
  let stored = unpack2x16float(grown.look.y);
  out.tint = select(vec4f(1.0), select(vec4f(0.4, 1.2, 3.0, 1.0), vec4f(3.0, 0.4, 3.0, 1.0), stored.y < 0.0),
                    stored.x < 0.0);
  // For its material (the Grass node): its length, how far up it, its own
  // random number, and the maps' data where it grows.
  out.grass = vec4f(grown.root.w / max(grass.blade.w, 1e-4), t, shape.z, in.along.z);
  out.grassData = unpack4x8unorm(grown.look.w);
  out.rain = vec2f(in.along.w, in.dripped);
  return out;
}

// The ground under the grass, as its mesh (buffer 0 only): where it is,
// which way it faces, where it is on the mesh (its terrain's splat map lies
// over its UVs) and, where it's past the maps (a big mesh's window of them),
// what their data hold on average there, as the blades' material takes it.
struct GroundOut {
  // Exactly where the ground's own lit pass put it (VertexOut's, also
  // invariant), so it's drawn over it at its very depth, with no pull toward
  // the camera: depth's steps grow with distance (metres apart, a kilometre
  // off), and any pull would grow with them, over what stands on the ground.
  @builtin(position) @invariant clip: vec4f,
  @location(0) worldPosition: vec3f,
  @location(1) normal: vec3f,
  @location(2) uv: vec2f,
  @location(3) data: vec4f,
  @location(4) vigour: f32, // groundVigour()
}

// The ground's vigour at a world point, as meshGrassGrow.wgsl's vigourOf()
// grows its blades (with its detail noise).
fn groundVigour(world: vec2f) -> f32 {
  if (grass.vigour.x == 0.0) {
    return smoothstep(0.0, 1.0, grass.vigour.y);
  }
  var w = grass.vigourDetail.w;
  if (grass.vigourRect.z > 0.0) {
    let uv = (world - grass.vigourRect.xy) * grass.vigourRect.zw;
    let edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
    if (edge > 0.0) {
      let field = textureSampleLevel(vigourMap, trampleSampler, uv, 0.0).r;
      w = mix(w, field, smoothstep(0.0, 0.03, edge));
    }
  }
  let size = grass.vigourDetail.y;
  let detail = groundNoise(world / size + 17.3) * 0.65 + groundNoise(world / (size * 0.37) - 5.1) * 0.35;
  w += (detail - 0.5) * grass.vigourDetail.x;
  return smoothstep(0.0, 1.0, w * grass.vigour.x + grass.vigour.y);
}

// Where a point of the ground's own XY is on the maps, and how far in from
// their edge it is (all of them, unpainted, as they cover it all).
fn groundOnMaps(local: vec2f) -> vec3f {
  let uv = (local - grass.maps.xy) * grass.maps.zw;
  let edge = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
  return vec3f(uv, select(edge, 1.0, grass.maps.z <= 0.0));
}

@vertex
fn vs_ground(in: VertexIn) -> GroundOut {
  let world = (grass.model * vec4f(in.position, 1.0)).xyz;
  var out: GroundOut;
  out.clip = frame.viewProjection * vec4f(world, 1.0);
  out.worldPosition = world;
  out.normal = normalize((grass.normalMatrix * vec4f(in.normal, 0.0)).xyz);
  out.uv = in.uv;
  out.data = vec4f(0.0);
  out.vigour = groundVigour(world.xy);
  if (groundOnMaps(in.position.xy).z < kGroundMapsEdge) {
    for (var y = 0; y < 4; y++) {
      for (var x = 0; x < 4; x++) {
        out.data += textureSampleLevel(dataMap, trampleSampler, (vec2f(f32(x), f32(y)) + 0.5) / 4.0, 0.0);
      }
    }
    out.data /= 16.0;
  }
  return out;
}

// Over how much of the maps' edge (a share of them) grass's ground hands
// over to what lies past them.
const kGroundMapsEdge = 0.04;

// Grass's ground as it stands in for the blades on it (fs_ground), as
// measured against them (by noon, golden hour, overcast and in autumn, within
// about 3%): its tone (the vertex colour's, as theirs is on average as seen
// from afar: mostly their upper parts), how far up a blade it's shut in from the
// sun by the others as (deepIn()) and how much of the sun's light that takes
// (their tops are open to the sky, so its light isn't shut out), how much they
// lean back from facing the camera and how much of the sun's light comes through
// them (bladesFacing()), how strong the grain of them is, the finest it gets (m),
// and how much lighter or darker it gets as gusts bend them.
const kFarTone = 0.45;
const kFarUp = 0.3;
const kFarShade = 0.81;
const kFarLean = 1.67;
const kFarThrough = 0.4;
const kFarGrain = 2.8;
const kFarFinestGrain = 0.02;
const kFarGusts = 0.15;
// Where the grain fades out: over how many metres a pixel spans (x to y),
// and how high the camera is above the ground (x to y, metres); and, as it
// does, how much lighter or darker (x) and yellower or bluer (y) the field
// gets in patches tens of metres across instead.
const kFarGrainPixels = vec2f(0.07, 0.25);
const kFarGrainHeights = vec2f(35.0, 110.0);
const kFarPatches = vec2f(0.14, 0.08);

// A hash of a lattice point, 0..1 (grass's ground's own).
fn groundHash(p: vec2f) -> f32 {
  let q = fract(p * vec2f(0.1031, 0.1030));
  let r = q + dot(q, q.yx + 33.33);
  return fract((r.x + r.y) * r.x);
}

// Smooth value noise, 0..1.
fn groundNoise(p: vec2f) -> f32 {
  let cell = floor(p);
  let f = p - cell;
  let u = f * f * (3.0 - 2.0 * f);
  let a = groundHash(cell);
  let b = groundHash(cell + vec2f(1.0, 0.0));
  let c = groundHash(cell + vec2f(0.0, 1.0));
  let d = groundHash(cell + vec2f(1.0, 1.0));
  return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// Noise in streaks along `along` (a unit direction over the ground), -0.5..0.5:
// cells `across` wide, kStreak times as long, fixed to the world, at the two
// sizes a power of 2 apart either side of it (blended, so it holds still as
// the camera moves).
fn groundStreaks(p: vec2f, along: vec2f, across: f32, seed: f32) -> f32 {
  let level = log2(across);
  let low = floor(level);
  let q = vec2f(dot(p, vec2f(-along.y, along.x)), dot(p, along) / kStreak);
  let a = groundNoise(q / exp2(low) + seed);
  let b = groundNoise(q / exp2(low + 1.0) + seed * 1.7);
  return mix(a, b, level - low) - 0.5;
}

// How much longer than wide a streak of grass's grain is on the ground: about
// a blade's height on screen, from afar.
const kStreak = 6.0;

// The grain of blades too far off to tell apart, -0.5..0.5: streaks fixed to
// the world, about a pixel (`pixel` m) across, as fine as the blades it
// stands in for (any coarser and it looks smeared: out of focus beside
// what stands on it, and so like depth of field gone wrong), running toward
// the camera (`toward`, over the ground), so they stand up on screen as
// blades do. (The world's, along four directions, the two nearest the
// camera's blended: so they don't turn as it moves.)
fn groundGrain(p: vec2f, toward: vec2f, pixel: f32, finest: f32) -> f32 {
  let across = max(pixel, finest);
  let angle = atan2(toward.y, toward.x);
  let turn = fract(angle / 3.14159265) * 4.0;
  let k = floor(turn);
  let f = smoothstep(0.0, 1.0, turn - k);
  let a0 = k * 0.78539816;
  let a1 = a0 + 0.78539816;
  let first = groundStreaks(p, vec2f(cos(a0), sin(a0)), across, 17.0 + k * 13.0);
  let second = groundStreaks(p, vec2f(cos(a1), sin(a1)), across, 17.0 + ((k + 1.0) % 4.0) * 13.0);
  // (Two noises blended are flatter: as contrasty again.)
  return mix(first, second, f) * (1.0 + 0.8 * f * (1.0 - f));
}

// Which way the ground faces as it stands in for the blades on it, on
// `ground` (a unit normal), seen from `toward` (a unit direction): so the sun
// lights it as much as it does them on average. They face every way round, up
// off the ground by about `lean` (what's level for every 1 that's up), and are
// seen the more the more they face the camera (but all of them some, past each
// other); so the sun lights more of them the lower it is (their sides), and
// those it's behind more than those it's in front of, though some of its light
// comes through these. Straight down, they're all seen alike. Its normal is then the one,
// between straight up and the sun's way over the ground, it lights as much.
fn bladesFacing(ground: vec3f, toward: vec3f, lean: f32) -> vec3f {
  let toSun = normalize(frame.sunDirection.xyz);
  let level = toSun - ground * dot(toSun, ground);
  if (dot(level, level) < 1e-6) {
    return ground;
  }
  let sunward = normalize(level);
  let side = cross(ground, sunward);
  var lit = 0.0;
  var seen = 0.0;
  for (var i = 0; i < 8; i++) {
    let a = (f32(i) + 0.5) / 8.0 * 6.2831853;
    let facing = normalize(ground + (sunward * cos(a) + side * sin(a)) * lean);
    let shows = max(dot(facing, toward), 0.0) + 1.0;
    let sunny = dot(facing, toSun);
    lit += max(sunny, -sunny * kFarThrough) * shows;
    seen += shows;
  }
  lit /= seen;
  let high = asin(clamp(dot(toSun, ground), -1.0, 1.0));
  let tilt = clamp(asin(clamp(lit, 0.0, 1.0)) - high, -1.2, 1.2);
  return normalize(ground * cos(tilt) + sunward * sin(tilt));
}

// The shape maps at `uv` as the ground under the blades takes them: r how
// much grass covers it, g how long it is, b where it may grow at all (cut
// at a half, see GrassMaps::boundsValue()). As meshGrassGrow.wgsl's
// grassShape() grows blades to them, but for coverage their density on
// average there (thinning over the band where coverage falls), not their
// clumps, and green only where that's nearly full (kGroundFrom up): smooth,
// so it doesn't shimmer as the camera moves, and never green on part-worn
// ground where blades are few (it's the ground's own there: a game paints
// it as worn soil). Keep the band as theirs.
const kGroundFrom = 0.75;

fn grassShape(uv: vec2f) -> vec4f {
  let maps = textureSampleLevel(shapeMap, trampleSampler, uv, 0.0);
  if (min(maps.r, maps.b) >= 0.999) {
    return vec4f(1.0, maps.g, maps.a, 1.0);
  }
  let edge = smoothstep(0.25, 1.0, maps.b / max(maps.r, 1e-3));
  let density = maps.r * edge;
  return vec4f(smoothstep(kGroundFrom, 1.0, density), maps.g * mix(0.45, 1.0, edge), maps.a,
               smoothstep(0.15, 0.6, density));
}

// From how much grass on it the ground counts as wholly covered (less counts
// for as much more, so there's no line where it starts): what lies under isn't
// drawn there (see fs_covered()). Grass is a little sparse over most of a
// field, and the little of the soil that would show costs as much as all of it.
const kGroundCovered = 0.85;

// Below how much there's none to see.
const kGroundBare = 0.002;

// How grass covers a point of its ground.
struct GroundCover {
  amount: f32, // how much of what's under it it hides
  tall: f32,   // how long it is (the maps' length)
  short: f32,  // how much it's short (mown), sitting on its own turf
  dense: f32,  // its density
  data: vec4f, // the maps' data, as its blades see them
}

fn groundCover(in: GroundOut) -> GroundCover {
  // Its maps here: how much grass covers it, and (for the material, as the
  // blades see them) how long it is and its data.
  let local = (grass.inverseModel * vec4f(in.worldPosition, 1.0)).xy;
  let onMaps = groundOnMaps(local);
  let maps = grassShape(onMaps.xy);
  // To the blade at the maps' bounds: cut at a half, smoothed over a pixel.
  let cut = max(fwidth(maps.b), 1e-4) * 0.5;
  var coverage = maps.r * smoothstep(0.5 - cut, 0.5 + cut, maps.b);
  // (Short grass's turf covers part-worn ground too, thinning with it: maps.w its density, not cut at kGroundFrom.)
  let turfCover = maps.w * smoothstep(0.5 - cut, 0.5 + cut, maps.b);
  var tall = maps.g;
  var data = textureSampleLevel(dataMap, trampleSampler, onMaps.xy, 0.0);
  // Past them, grass where its terrain's layers are meadow, long, with the
  // maps' data as they hold it on average; handing over at their edge.
  let inside = smoothstep(0.0, kGroundMapsEdge, onMaps.z);
  if (inside < 1.0) {
    var meadow = 0.0;
    if (grass.far.y > 0.5) {
      let splat = clamp(textureSampleLevel(farSplat, trampleSampler, in.uv, 0.0), vec4f(0.0), vec4f(1.0));
      let sum = splat.x + splat.y + splat.z + splat.w;
      let shares = select(splat, splat / sum, sum > 1.0);
      meadow = max(1.0 - min(sum, 1.0), 0.0) * grass.far.x + dot(shares, grass.farMeadow);
    }
    coverage = mix(meadow, coverage, inside);
    tall = mix(1.0, tall, inside);
    data = mix(in.data, data, inside);
  }
  // As the blades grow by their vigour: fewer and shorter where it's low, and
  // its Data 0, if it drives that.
  coverage *= mix(grass.vigour.w, 1.0, in.vigour);
  tall *= mix(grass.vigour.z, 1.0, in.vigour);
  if (grass.vigourDetail.z > 0.5) {
    data.x = 1.0 - in.vigour;
  }
  // Over a rut (the ground pressed in under it, drawn lower by its terrain's
  // patch) it's left to the blades standing in it: this is the ground's own
  // surface, above the rut's floor.
  coverage *= 1.0 - smoothstep(0.015, 0.04, -grassDeformAt(in.worldPosition.xy));
  // Short grass (mown) sits on its own turf: a dense mat of leaves and thatch under the blades, the grass's colour,
  // where long grass shows the ground down between its stems. By how short it is; worn grass (sparse: less
  // coverage) shows the soil again.
  let short = (1.0 - smoothstep(0.15, 0.55, tall)) * grass.far.w;

  // As much as grass covers it, where it faces up enough to grow any (out
  // to the horizon: past the maps, as much as its terrain's layers are
  // meadow, see meshTerrainSurface.wgsl).
  // Short grass's turf: right under the blades' bases, as much as it covers (worn: browner, and gaps of soil).
  let up = smoothstep(0.45, 0.55, normalize(in.normal).z);
  let turf = mix(coverage, max(coverage, turfCover), short) * up;
  let amount = max(coverage * up, turf * short);
  return GroundCover(min(amount / kGroundCovered, 1.0), tall, short, maps.w, data);
}

// The depth alone of what's wholly covered, before the terrain it lies on (at
// the same depth): the terrain isn't shaded where none of it would show.
// Apart from the ground's light, as what cuts itself out while writing depth
// is shaded even where it's hidden.
@fragment
fn fs_covered(in: GroundOut) {
  if (groundCover(in).amount < 1.0) {
    discard;
  }
}

// The ground, blended by how much grass covers it, over what's under it.
@fragment
fn fs_ground(in: GroundOut) -> @location(0) vec4f {
  // How many metres a pixel spans here (in uniform control flow).
  let pixel = min(length(dpdx(in.worldPosition)), length(dpdy(in.worldPosition)));
  let cover = groundCover(in);
  if (cover.amount < kGroundBare) {
    discard;
  }
  let tall = cover.tall;
  let short = cover.short;
  let normal = normalize(in.normal);

  let toCamera = frame.cameraPosition.xyz - in.worldPosition;
  let distanceAway = length(toCamera);
  // It looks as the blades do together at any distance: as bright as they are
  // on average, turned toward the camera as they are. So however much of it
  // shows between them (more looking straight down, more the farther off),
  // the field is as bright. Farther out, where it stands in for blades that
  // thin out (from grass.far.z to the draw distance) and past them, it takes
  // on a grain of them too fine to tell apart, and their gusts rolling over it.
  let gone = smoothstep(grass.far.z, grass.blade.y, distanceAway);
  let toward = toCamera / max(distanceAway, 1e-4);
  let facing = bladesFacing(normal, toward, kFarLean);
  // What the blades take of the sun's light: in among them, and by their
  // shadows, deeper the more straight down it's seen.
  let height = tall * grass.blade.w;
  let sunShare = (1.0 - deepIn(height, kFarUp) * kFarShade) *
                 sunThroughBlades(height, 1.0 - (1.0 - kFarUp) * clamp(dot(toward, normal), 0.0, 1.0));
  // (Short grass's turf mottled finely, while it's near enough to see.)
  let mottle = groundNoise(in.worldPosition.xy * 5.0 + 17.0) - 0.5 + 0.5 * (groundNoise(in.worldPosition.xy * 13.0) - 0.5);
  var tone = vec3f(kFarTone * (1.0 + mottle * 0.22 * short * (1.0 - gone)));
  if (gone > 0.0) {
    let wind = frame.wind;
    let wave = sin(dot(in.worldPosition.xy, wind.xy) * 0.35 - frame.time.x * 1.7) * 0.5 + 0.5;
    let gusts = mix(0.75, 0.3 + wave * 1.1, wind.w);
    let give = (1.0 - clamp(grass.blade.x, 0.0, 1.0) * 0.85) * smoothstep(0.03, 0.35, height);
    let swayed = 1.0 + (gusts - 0.75) * clamp(wind.z, 0.0, 1.5) * give * kFarGusts;
    // The grain only as near and low as it reads as blades: from high up or
    // far off its streaks, all pointing back at the camera, look like paint
    // run down the screen; there the field is smooth instead, but for gentle
    // patches tens of metres across (as a field looks from a plane).
    let above = frame.cameraPosition.z - in.worldPosition.z;
    let fine = (1.0 - smoothstep(kFarGrainPixels.x, kFarGrainPixels.y, pixel)) *
               (1.0 - smoothstep(kFarGrainHeights.x, kFarGrainHeights.y, above));
    var grain = 0.0;
    if (fine > 0.0) {
      let level = toCamera - normal * dot(toCamera, normal);
      let along = select(vec2f(0.0), normalize(level).xy, dot(level, level) > 1e-6);
      grain = groundGrain(in.worldPosition.xy, along, pixel, kFarFinestGrain) * fine;
    }
    let patches = (groundNoise(in.worldPosition.xy / 23.0 + 5.3) - 0.5) +
                  (groundNoise(in.worldPosition.xy / 61.0 - 11.7) - 0.5);
    let hue = (groundNoise(in.worldPosition.xy / 47.0 + 31.1) - 0.5) * kFarPatches.y;
    let varied = max(1.0 + grain * kFarGrain, 0.1) * swayed * (1.0 + patches * kFarPatches.x * (1.0 - fine));
    let farColour = varied * mix(vec3f(1.0), vec3f(1.0 + hue, 1.0, 1.0 - hue), 1.0 - fine);
    tone *= mix(vec3f(1.0), farColour, gone);
  }

  var here: VertexOut;
  here.clip = in.clip;
  here.worldPosition = in.worldPosition;
  here.normal = facing;
  here.vertexColor = tone;
  here.uv = vec2f(0.5, 0.95);
  here.tint = vec4f(1.0);
  here.grass = vec4f(tall, 0.05, 0.5, 0.0);
  here.grassData = cover.data;
  here.rain = vec2f(-1.0, 0.0);
  // (The shadows on it: at the blades' tops, clear of their own.)
  let sun = sunVisibility(in.worldPosition + normal * height, facing) * sunShare;
  let lit = shadeSeen(here, Found(airAt(in.worldPosition), -1.0, sun, true));
  var colour = lit.rgb;
  if (short > 0.0) {
    let worn = clamp(1.0 - cover.dense, 0.0, 1.0) * short;
    colour = mix(colour, colour * vec3f(1.25, 1.0, 0.55), worn * 0.8);
  }
  return vec4f(colour, cover.amount);
}

// The depth pre-pass's fragments (vs_depth): depth only, nothing written.
@fragment
fn fs_depth() {}

// The blades' fragments.
@fragment
fn fs_blade(in: BladeOut, @builtin(front_facing) front: bool) -> @location(0) vec4f {
  return shadeBlade(in, front);
}

// The same, counted at their pixels.
@fragment
fn fs_counted(in: BladeOut, @builtin(front_facing) front: bool) -> @location(0) vec4f {
  let pixel = vec2u(in.clip.xy);
  atomicAdd(&fragmentCounts[pixel.y * u32(grass.shadow.w) + pixel.x], 1u);
  return shadeBlade(in, front);
}
