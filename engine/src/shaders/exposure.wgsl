// Auto exposure (ColorGrading::autoExposure), before the composite: one pixel,
// written each frame, holding the exposure correction in stops (r). It meters the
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

@group(0) @binding(3) var corrected: texture_storage_2d<rgba16float, write>;

// The grid of points: ACROSS x DOWN invocations, POINTS metered by each.
const ACROSS: u32 = 16u;
const DOWN: u32 = 9u;
const POINTS: u32 = 4u;
// The histogram: from the darkest it tells apart (log2 brightness), in bins of
// a third of a stop.
const BINS: i32 = 64;
const DARKEST: f32 = -14.0;
const BINS_A_STOP: f32 = 3.0;

var<workgroup> histogram: array<atomic<u32>, BINS>;

// Counts an invocation's points into the histogram.
fn meter(at: vec2u) {
  let size = exposure.source.xy;
  for (var i = 0u; i < POINTS; i++) {
    let point = vec2f(at * 2u + vec2u(i & 1u, i >> 1u)) + 0.5;
    let uv = point / vec2f(f32(ACROSS * 2u), f32(DOWN * 2u));
    let texel = vec2i(min(uv * size, size - 1.0));
    let light = dot(textureLoad(scene, texel, 0).rgb, vec3f(0.2126, 0.7152, 0.0722));
    let bin = (log2(max(light, 1e-6)) - DARKEST) * BINS_A_STOP;
    atomicAdd(&histogram[clamp(i32(bin), 0, BINS - 1)], 1u);
  }
}

// The average brightness (log2) of the part of the picture that counts
// (exposure.meter), once it's all metered.
fn meteredBrightness() -> f32 {
  let points = f32(ACROSS * DOWN * POINTS);
  var skip = points * exposure.meter.x;
  let counting = points * (exposure.meter.y - exposure.meter.x);
  var left = counting;
  var total = 0.0;
  for (var bin = 0; bin < BINS; bin++) {
    let found = f32(atomicLoad(&histogram[bin]));
    let skipped = min(found, skip);
    skip -= skipped;
    let counted = min(found - skipped, left);
    left -= counted;
    total += counted * (DARKEST + (f32(bin) + 0.5) / BINS_A_STOP);
  }
  return total / counting;
}

@compute @workgroup_size(ACROSS, DOWN)
fn cs_meter(@builtin(local_invocation_id) at: vec3u, @builtin(local_invocation_index) index: u32) {
  // Emptied first: it can still hold the last frame's counts (wgpu doesn't
  // always clear a workgroup's memory).
  if (index < u32(BINS)) {
    atomicStore(&histogram[index], 0u);
  }
  workgroupBarrier();
  let on = exposure.source.z > 0.5;
  if (on) {
    meter(at.xy);
  }
  workgroupBarrier();
  if (index != 0u) {
    return;
  }

  var correction = 0.0;
  if (on) {
    let off = exposure.params.x - meteredBrightness();
    let madeUp = select(off, off * exposure.source.w, off > 0.0);
    let wanted = clamp(madeUp, -exposure.params.y, exposure.params.z);
    let before = textureLoad(previous, vec2i(0), 0).r;
    correction = mix(before, wanted, exposure.params.w);
  }
  textureStore(corrected, vec2i(0), vec4f(correction, 0.0, 0.0, 1.0));
}
