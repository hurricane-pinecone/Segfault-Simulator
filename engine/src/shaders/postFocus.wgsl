// Depth of field (DepthOfFieldSettings), between the lit pass and bloom: what's
// nearer or farther than the focus spreads over a disc, its circle of
// confusion, as wide as a thin lens makes it.
//
// What's behind the focus and what's before it are blurred apart, at half
// size: a far blur never spreads over what's sharp in front of it, a near one
// does, over whatever is behind.
// - fs_prepare halves the scene, with each pixel's blur beside it in alpha: its
//   disc's radius (half-size texels), below 0 nearer than the focus;
// - fs_tiles finds the widest near blur in each square tile of that, and
//   fs_spread the widest in the tiles in reach of each, so a sharp pixel knows
//   what's blurred over it from beyond its own;
// - fs_far gathers a disc round each far pixel, from the taps blurred enough to
//   reach it;
// - fs_near gathers a disc as wide as the near blur around each pixel, each tap
//   spread as thinly as its own disc is wide: how much of the pixel it covers
//   is in alpha;
// - fs_combine lays the far blur, then the near, over the full-size scene in
//   place (blended), leaving what's blurred by less than about a pixel as it is.
// Each draws one full-screen triangle. Blurred colours are held x their alpha.

struct Focus {
  depth: vec4f, // x projection[2][2], y projection[3][2], z how many tiles the most any is blurred
                // reaches over
  focus: vec4f, // x the distance focused on, y the radius the lens blurs an infinitely far point to,
                // z the most any is (half-size texels), w a tile's size (half-size texels)
  texel: vec4f, // xy a half-size texel (uv), z the radius (half-size texels) below which a blur isn't
                // worth drawing
}

@group(0) @binding(0) var source: texture_2d<f32>; // the scene, its half, or the tiles (fs_combine's: fs_spread's)
@group(0) @binding(1) var linearClamp: sampler;
@group(0) @binding(2) var<uniform> focus: Focus;
@group(0) @binding(3) var depthMap: texture_depth_multisampled_2d; // the lit pass's
@group(0) @binding(4) var farBlur: texture_2d<f32>;  // fs_combine's; fs_near's: fs_spread's tiles
@group(0) @binding(5) var nearBlur: texture_2d<f32>; // fs_combine's

struct Varyings {
  @builtin(position) position: vec4f,
  @location(0) uv: vec2f, // (0, 0) at the top left
}

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> Varyings {
  // One triangle covering the screen.
  let corner = vec2f(f32((index << 1u) & 2u), f32(index & 2u));
  var out: Varyings;
  out.position = vec4f(corner * vec2f(2.0, -2.0) + vec2f(-1.0, 1.0), 0.0, 1.0);
  out.uv = corner;
  return out;
}

const TAPS: i32 = 48;
// A blur's radius (half-size texels) from which only the blurred picture shows.
const WHOLE: f32 = 1.0;

// The radius a full-size pixel is blurred to (half-size texels), below 0 nearer
// than the focus: a thin lens's, y x (d - s) / d at a distance d, focused at s.
fn blurAt(pixel: vec2i) -> f32 {
  let size = vec2i(textureDimensions(depthMap));
  let d = textureLoad(depthMap, clamp(pixel, vec2i(0), size - 1), 0); // its first sample
  let away = max(focus.depth.y / min(d + focus.depth.x, -1e-6), 1e-3);
  return clamp(focus.focus.y * (1.0 - focus.focus.x / away), -focus.focus.z, focus.focus.z);
}

// The i-th of the taps spread evenly over a disc of radius 1 (a golden-angle
// spiral), as an offset and its distance from the middle.
fn tapAt(i: i32) -> vec3f {
  let r = sqrt((f32(i) + 0.5) / f32(TAPS));
  let angle = f32(i) * 2.39996323;
  return vec3f(cos(angle) * r, sin(angle) * r, r);
}

@fragment
fn fs_prepare(in: Varyings) -> @location(0) vec4f {
  // The four pixels it halves, each counted by how blurred it is (so sharp
  // ones don't bleed into the blur beside them), and less the brighter (so a
  // lone glint can't flash a disc).
  let first = vec2i(in.position.xy) * 2;
  let last = vec2i(textureDimensions(source)) - 1;
  var sum = vec3f(0.0);
  var total = 0.0;
  var nearest = 0.0;
  var farthest = 0.0;
  for (var i = 0; i < 4; i++) {
    let pixel = min(first + vec2i(i & 1, i >> 1u), last);
    let color = textureLoad(source, pixel, 0).rgb;
    let blur = blurAt(pixel);
    let weight = (abs(blur) + 0.01) / (1.0 + max(max(color.r, color.g), color.b));
    sum += color * weight;
    total += weight;
    nearest = min(nearest, blur);
    farthest = max(farthest, blur);
  }
  return vec4f(sum / total, select(farthest, nearest, -nearest > farthest));
}

@fragment
fn fs_tiles(in: Varyings) -> @location(0) vec4f {
  let tile = i32(focus.focus.w);
  let first = vec2i(in.position.xy) * tile;
  let last = vec2i(textureDimensions(source)) - 1;
  var widest = 0.0;
  for (var y = 0; y < tile; y++) {
    for (var x = 0; x < tile; x++) {
      widest = max(widest, -textureLoad(source, min(first + vec2i(x, y), last), 0).a);
    }
  }
  return vec4f(widest, 0.0, 0.0, 1.0);
}

@fragment
fn fs_spread(in: Varyings) -> @location(0) vec4f {
  let middle = vec2i(in.position.xy);
  let last = vec2i(textureDimensions(source)) - 1;
  var widest = 0.0;
  let reach = i32(focus.depth.z);
  for (var y = -reach; y <= reach; y++) {
    for (var x = -reach; x <= reach; x++) {
      widest = max(widest, textureLoad(source, clamp(middle + vec2i(x, y), vec2i(0), last), 0).r);
    }
  }
  return vec4f(widest, 0.0, 0.0, 1.0);
}

@fragment
fn fs_far(in: Varyings) -> @location(0) vec4f {
  let center = textureLoad(source, vec2i(in.position.xy), 0);
  let radius = center.a;
  if (radius < focus.texel.z) {
    return vec4f(0.0);
  }
  var sum = center.rgb;
  var total = 1.0;
  for (var i = 0; i < TAPS; i++) {
    let tap = tapAt(i);
    let there = textureSampleLevel(source, linearClamp, in.uv + tap.xy * radius * focus.texel.xy, 0.0);
    // Only far taps blurred enough to reach here.
    let weight = clamp(there.a - tap.z * radius + 1.0, 0.0, 1.0) * step(focus.texel.z, there.a);
    sum += there.rgb * weight;
    total += weight;
  }
  return vec4f(sum / total, 1.0);
}

@fragment
fn fs_near(in: Varyings) -> @location(0) vec4f {
  let tile = vec2i(in.position.xy) / i32(focus.focus.w);
  let radius = textureLoad(farBlur, min(tile, vec2i(textureDimensions(farBlur)) - 1), 0).r;
  if (radius < focus.texel.z) {
    return vec4f(0.0);
  }
  var sum = vec3f(0.0);
  var total = 0.0;
  for (var i = 0; i < TAPS; i++) {
    let tap = tapAt(i);
    let there = textureSampleLevel(source, linearClamp, in.uv + tap.xy * radius * focus.texel.xy, 0.0);
    let own = -there.a;
    if (own < focus.texel.z) {
      continue;
    }
    // Its light spread over its own disc, which this pixel is in or not: the
    // smaller the disc, the more of it lands here.
    let thinned = radius / max(own, 1.0);
    let weight = clamp(own - tap.z * radius + 1.0, 0.0, 1.0) * thinned * thinned;
    sum += there.rgb * weight;
    total += weight;
  }
  let covered = clamp(total / f32(TAPS), 0.0, 1.0);
  return vec4f(sum / max(total, 1e-4) * covered, covered);
}

// A half-size blurred picture at `uv`, averaged over a few texels: what the
// gathering's few taps leave speckled is filled in.
fn filled(blur: texture_2d<f32>, uv: vec2f) -> vec4f {
  let t = focus.texel.xy * 0.75;
  return (textureSampleLevel(blur, linearClamp, uv + vec2f(-t.x, -t.y), 0.0) +
          textureSampleLevel(blur, linearClamp, uv + vec2f(t.x, -t.y), 0.0) +
          textureSampleLevel(blur, linearClamp, uv + vec2f(-t.x, t.y), 0.0) +
          textureSampleLevel(blur, linearClamp, uv + vec2f(t.x, t.y), 0.0)) * 0.25;
}

// The scene's own light is kept by 1 - alpha.
@fragment
fn fs_combine(in: Varyings) -> @location(0) vec4f {
  // Nothing blurred here, as in most of most views: found from the tiles alone.
  let tile = vec2i(in.position.xy) / (2 * i32(focus.focus.w));
  let near = textureLoad(source, min(tile, vec2i(textureDimensions(source)) - 1), 0).r >= focus.texel.z;
  let far = focus.focus.y >= focus.texel.z;
  if (!near && !far) {
    discard;
  }

  let blur = blurAt(vec2i(in.position.xy));
  var color = vec3f(0.0);
  var kept = 1.0;
  if (far && blur > focus.texel.z) {
    let behind = filled(farBlur, in.uv);
    if (behind.a > 0.0) {
      let amount = smoothstep(focus.texel.z, WHOLE, blur);
      color = behind.rgb / behind.a * amount;
      kept = 1.0 - amount;
    }
  }

  // A near pixel itself is all blur, however little its disc covers it.
  if (near) {
    let before = filled(nearBlur, in.uv);
    if (before.a > 0.0) {
      let covered = max(before.a, smoothstep(focus.texel.z, WHOLE, -blur));
      color = mix(color, before.rgb / before.a, covered);
      kept *= 1.0 - covered;
    }
  }
  return vec4f(color, 1.0 - kept);
}
