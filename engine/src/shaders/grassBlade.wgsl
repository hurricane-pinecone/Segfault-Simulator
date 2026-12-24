// A grass blade as it stands this frame, for the passes that draw blades
// (meshGrass.wgsl lit, meshGrassShadow.wgsl into the sun's shadow), so a
// blade's shadow leans, sways and flattens just as it does.
//
// The blade is a curve from its root that bends over toward the sum of its
// own lean, the wind and any trampling.

// A grown blade (see meshGrassGrow.wgsl).
struct GrownBlade {
  root: vec4f, // world root, height
  look: vec4u, // see meshGrassGrow.wgsl
}

// A grass field's settings for drawing it (GrassUniforms).
struct Grass {
  trample: vec4f, // xy the trample map's world min, zw 1 / its world size
  blade: vec4f,   // x stiffness (0..1), y draw distance, z blades a tuft (1: single ones),
                  // w full height
  maps: vec4f,    // xy the maps' grid min (own space), zw 1 / its size (0: unpainted)
  shadow: vec4f,  // x self-shadow strength, y how far blades cast the sun's shadow (0: none),
                  // z how much wider their shadows are than they are
  model: mat4x4f, // the ground's own space to the world
  normalMatrix: mat4x4f,
  inverseModel: mat4x4f,
  vertexSun: vec4f, // x where blades start finding the sun's shadow at their vertices, y over
                    // how far, z how much of the sun's light its blades take per metre of their
                    // height, straight up (0: they cast no shadows; see meshGrass.wgsl), w how much
                    // darker blades shorter than the grass round them are (0 to 1)
  // Its ground past the maps (see meshGrass.wgsl's fs_ground): x how much its
  // terrain's first layer is meadow, y 1 with a terrain (0: no grass past
  // them), z where the blades start thinning out to none (world units)
  far: vec4f,
  farMeadow: vec4f, // how much each of the splat map's channels' layers is
  // The ground's deformation (ruts, see deformation.h): x 1 deformed, y a
  // texel (m), z the windows' size (texels), w how much of its patch's displacement
  // shows (0..1); each window's valid part, the finest
  // first (xy its corner, zw its size, world); its patch (xy centre, z half its size, w the
  // band it hands over in).
  deform: vec4f,
  deformWindows: array<vec4f, 4>,
  deformPatch: vec4f,
  // Its vigour, as meshGrassGrow.wgsl's Grow has it.
  vigour: vec4f,
  vigourRect: vec4f,
  vigourDetail: vec4f,
}

// How far the ground's pressed in (below 0) or pushed up under a blade's root (m), as the
// terrain's patch shows it: all of it inside the patch, handing over to none
// over the band inside its edge (past it the ground's only parallax-mapped,
// its surface where it was), and none off the window. The pass declares
// `grassDeformMap` (r16float, a window a layer, wrapping).
fn grassDeformAt(p: vec2f) -> f32 {
  if (grass.deform.x < 0.5) {
    return 0.0;
  }
  let away = max(abs(p.x - grass.deformPatch.x), abs(p.y - grass.deformPatch.y));
  let weight = grass.deform.w *
               (1.0 - smoothstep(grass.deformPatch.z - grass.deformPatch.w, grass.deformPatch.z, away));
  if (weight <= 0.0) {
    return 0.0;
  }
  // The finest window that reaches it.
  let size = i32(grass.deform.z);
  for (var level = 0; level < 4; level++) {
    let window = grass.deformWindows[level];
    let local = p - window.xy;
    if (all(local >= vec2f(0.0)) && all(local < window.zw)) {
      let texel = vec2i(floor(p * grass.deform.z / window.z));
      let wrapped = ((texel % vec2i(size)) + vec2i(size)) % vec2i(size);
      return textureLoad(grassDeformMap, wrapped, level, 0).r * weight;
    }
  }
  return 0.0;
}

// How far apart a tuft's blades stand, for how wide they are (GRASS_TUFT_STEP
// in framePlan.cpp).
const TUFT_STEP = 1.125;

struct Blade {
  root: vec3f,
  height: f32,
  ground: vec3f, // its ground's normal
  width: f32,
  segments: u32,
  morph: f32,    // how far it's taken on the shape of one with half its segments
  built: f32,    // its tile built lately: 1, or 2 for an edit (debug view; else 0)
  shape: vec4f,  // facing, lean, random, how tall it is among the grass round it (halved)
  across: vec3f, // across its face
  up: vec3f,     // mostly up, a little off the ground's slope
  tip: vec3f,    // which way its tip points from its root
}

// A blade bent as it is now: by its own lean, the wind (the frame's) and
// `pressed` (the trample map at its root).
fn bladeAt(blade: GrownBlade, stiffness: f32, pressed: vec4f) -> Blade {
  var b: Blade;
  b.root = blade.root.xyz;
  // On the ground as it's pressed (into a rut it's grown back over).
  b.root.z += grassDeformAt(b.root.xy);
  b.height = blade.root.w;
  let tilt = unpack2x16snorm(blade.look.x);
  b.ground = vec3f(tilt, sqrt(max(1.0 - dot(tilt, tilt), 0.0)));
  // (Their signs: its tile built lately, for an edit; see meshGrassGrow.wgsl.)
  let stored = unpack2x16float(blade.look.y);
  let sizes = abs(stored);
  b.width = sizes.x;
  b.segments = u32(sizes.y);
  b.morph = fract(sizes.y);
  b.built = select(0.0, select(1.0, 2.0, stored.y < 0.0), stored.x < 0.0);
  b.shape = unpack4x8unorm(blade.look.z);

  // Which way it faces, and across it.
  let angle = b.shape.x * 6.2831853;
  let facing = vec2f(cos(angle), sin(angle));
  b.across = vec3f(-facing.y, facing.x, 0.0);
  b.up = normalize(vec3f(0.0, 0.0, 1.0) + b.ground * 0.35);

  // A tuft's too wide to stand level on a slope: along the ground's.
  if (grass.blade.z > 1.5) {
    b.across = normalize(vec3f(b.across.xy, -dot(b.ground.xy, b.across.xy) / max(b.ground.z, 0.2)));
  }

  // How it bends (direction and radians, as one vector): its own lean (a
  // rolled blade's, up to 1.2: laid over the way it was rolled)...
  var bend = facing * (b.shape.y * b.shape.y * 1.2);
  // ...the wind: gusts rolling across the field the way it blows, and each
  // blade's own flutter, less for stiffer grass...
  let wind = frame.wind;
  let time = frame.time.x;
  let wave = sin(dot(b.root.xy, wind.xy) * 0.35 - time * 1.7) * 0.5 + 0.5;
  let gusts = mix(0.75, 0.3 + wave * 1.1, wind.w);
  let flutter = sin(time * (3.0 + b.shape.z * 2.5) + b.shape.z * 6.2831853) * 0.18;
  // Long grass waves; short grass hardly moves, mown grass not at all.
  let give = (1.0 - clamp(stiffness, 0.0, 1.0) * 0.85) * smoothstep(0.03, 0.35, b.height);
  bend += wind.xy * (wind.z * give * 1.3 * (gusts + flutter));
  // ...and trampling, which wins where it's flat.
  let pushed = pressed.rg * 2.0 - 1.0;
  if (pressed.b > 0.001 && dot(pushed, pushed) > 1e-6) {
    bend = mix(bend, normalize(pushed) * 1.4, pressed.b);
  }
  let amount = min(length(bend), 1.45);
  let toward = select(vec3f(facing, 0.0), vec3f(bend / max(length(bend), 1e-5), 0.0), amount > 1e-4);
  b.tip = normalize(b.up * cos(amount) + toward * sin(amount));
  return b;
}

// Grass in tufts (GrassShape::bladesPerTuft): what's grown and bent is a tuft,
// blades side by side in a row, each drawn as a strip of its own. Across it,
// in steps from one blade to the next, they stand at 0.5, 1.5... with a
// step's room at each side for those that lean out.

// One of a tuft's blades: where its root is across the tuft (steps), how much
// of the tuft's height it reaches, how far its tip drifts to the side (steps),
// and how light it is.
struct TuftBlade {
  middle: f32,
  tall: f32,
  drift: f32,
  tone: f32,
}

// Blade `i` of a tuft (`look`: its GrownBlade::look.z, whose random byte tells
// tufts apart).
fn tuftBlade(look: u32, i: u32) -> TuftBlade {
  var v = ((((look >> 16u) & 255u) * 8u + i) * 747796405u) + 2891336453u;
  v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
  v = (v >> 22u) ^ v;
  let r = vec4f(vec4u(v, v >> 8u, v >> 16u, v >> 24u) & vec4u(255u)) / 255.0;
  return TuftBlade(f32(i) + 0.5 + (r.x - 0.5) * 0.5, mix(0.65, 1.0, r.y), (r.z - 0.5) * 1.4, mix(0.85, 1.15, r.w));
}

// Whether blade `i` of a tuft stands (what its maps keep bare hasn't any: see
// meshGrassGrow.wgsl's tuftStands()).
fn tuftBladeStands(look: u32, i: u32) -> bool {
  return ((look >> (24u + i)) & 1u) != 0u;
}

// How far a point `at` across a tuft (steps) is from its middle (world units),
// its blades `width` wide.
fn tuftAcross(at: f32, width: f32) -> f32 {
  return (at - grass.blade.z * 0.5) * width * TUFT_STEP;
}

// The point `t` up a blade's curve (0 its root, 1 its tip): rising from the
// root, bending over toward its tip.
fn bladeCenter(b: Blade, t: f32) -> vec3f {
  let p1 = b.root + b.up * b.height * 0.55;
  let p2 = b.root + b.tip * b.height;
  let a = 1.0 - t;
  return a * a * b.root + 2.0 * a * t * p1 + t * t * p2;
}

// Which way the curve runs there (unit).
fn bladeAlong(b: Blade, t: f32) -> vec3f {
  let p1 = b.root + b.up * b.height * 0.55;
  let p2 = b.root + b.tip * b.height;
  return normalize(2.0 * (1.0 - t) * (p1 - b.root) + 2.0 * t * (p2 - p1) + b.up * 1e-4);
}
