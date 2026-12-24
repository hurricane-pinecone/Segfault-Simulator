// Auto exposure (ColorGrading::autoExposure), before the composite: one pixel,
// drawn each frame, holding the exposure correction in stops (r). It meters the
// lit scene on a grid of points: how many are of each brightness (a histogram,
// in stops), and the average of those between its darkest and its brightest, so
// neither a black corner nor the sun's disk or a lamp sways it. From that it
// works out the correction that brings the average to the target (within the
// limits, and for a dim view only the share it makes up for), and eases the
// last frame's (`previous`, a copy of this pixel) toward it, as eyes adjust.
// Off, it's 0: no correction.

struct Exposure {
  params: vec4f, // x the target (log2 brightness), y the most it darkens, z brightens (stops),
                 // w how far toward what it wants it eases this frame (0..1)
  source: vec4f, // xy the scene's size (texels), z on (0/1), w how much of a dim view's darkness
                 // it makes up for (0..1)
  meter: vec4f,  // xy the shares of the view, darkest first, counted from and up to (0..1)
}

@group(0) @binding(0) var scene: texture_2d<f32>;
@group(0) @binding(1) var previous: texture_2d<f32>;
@group(0) @binding(2) var<uniform> exposure: Exposure;

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> @builtin(position) vec4f {
  // One triangle covering the (one-pixel) target.
  let corner = vec2f(f32((index << 1u) & 2u), f32(index & 2u));
  return vec4f(corner * vec2f(2.0, -2.0) + vec2f(-1.0, 1.0), 0.0, 1.0);
}

const ACROSS: i32 = 32;
const DOWN: i32 = 18;
// The histogram: from the darkest it tells apart (log2 brightness), in bins of
// a third of a stop.
const BINS: i32 = 64;
const DARKEST: f32 = -14.0;
const BINS_A_STOP: f32 = 3.0;

var<private> histogram: array<f32, BINS>;

// The average brightness (log2) of the part of the picture that counts
// (exposure.meter).
fn meteredBrightness(size: vec2f) -> f32 {
  for (var y = 0; y < DOWN; y++) {
    for (var x = 0; x < ACROSS; x++) {
      let uv = (vec2f(f32(x), f32(y)) + 0.5) / vec2f(f32(ACROSS), f32(DOWN));
      let texel = vec2i(min(uv * size, size - 1.0));
      let light = dot(textureLoad(scene, texel, 0).rgb, vec3f(0.2126, 0.7152, 0.0722));
      let bin = (log2(max(light, 1e-6)) - DARKEST) * BINS_A_STOP;
      histogram[clamp(i32(bin), 0, BINS - 1)] += 1.0;
    }
  }

  let points = f32(ACROSS * DOWN);
  var skip = points * exposure.meter.x;
  let counting = points * (exposure.meter.y - exposure.meter.x);
  var left = counting;
  var total = 0.0;
  for (var bin = 0; bin < BINS; bin++) {
    let skipped = min(histogram[bin], skip);
    skip -= skipped;
    let counted = min(histogram[bin] - skipped, left);
    left -= counted;
    total += counted * (DARKEST + (f32(bin) + 0.5) / BINS_A_STOP);
  }
  return total / counting;
}

@fragment
fn fs_meter() -> @location(0) vec4f {
  if (exposure.source.z < 0.5) {
    return vec4f(0.0, 0.0, 0.0, 1.0);
  }
  let off = exposure.params.x - meteredBrightness(exposure.source.xy);
  let madeUp = select(off, off * exposure.source.w, off > 0.0);
  let wanted = clamp(madeUp, -exposure.params.y, exposure.params.z);
  let before = textureLoad(previous, vec2i(0), 0).r;
  return vec4f(mix(before, wanted, exposure.params.w), 0.0, 0.0, 1.0);
}
