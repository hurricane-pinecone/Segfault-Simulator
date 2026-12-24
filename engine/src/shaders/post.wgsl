// The renderer's passes after the lit scene: bloom, then the composite
// into the target. Each draws one full-screen triangle.
//
// Bloom, as a lens scatters a little of all the light through it: the light
// that blooms (the scene x each material's Bloom, which the lit pass writes
// beside it) is halved (a lone bright pixel counted for less, see karis()) and
// halved again and again (a 13-tap filter, so the result doesn't shimmer);
// each level is then mixed, by a tent filter, into the one above it, back up to
// the first: the picture spread wide, no brighter than it was. The composite
// takes that share of its light from there, then grades it (ColorGrading):
// exposure, white balance, contrast and saturation on the light, a tone mapper
// (or, with none, a clamp to 0..1), then lift / gamma / gain and a vignette, and
// dithers it. Ungraded (the default) it only clamps: lit surfaces never go above
// 1 then.

struct Post {
  texel: vec4f,    // xy the source's texel size; the composite's z, w: SFS_FIREFLIES
  bloom: vec4f,    // x how much of each wider level the next takes in, w how much of the light spreads
  tone: vec4f,     // x tone mapper (0 none, 1 ACES, 2 AgX, 3 neutral), y exposure (x), z contrast, w saturation
  grade: vec4f,    // x graded (0: only clamp), y vignette, z its softness, w aspect (width / height)
  balance0: vec4f, // white balance: a 3x3 matrix's columns
  balance1: vec4f,
  balance2: vec4f,
  lift: vec4f,     // rgb
  gamma: vec4f,    // rgb 1 / gamma
  gain: vec4f,     // rgb
  scale: vec4f,    // the composite's: xy the output's pixels per source pixel (1: read as it is)
}

@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var linearClamp: sampler;
@group(0) @binding(2) var<uniform> post: Post;
@group(0) @binding(3) var glow: texture_2d<f32>; // the composite's bloom
// Auto exposure's correction, in stops (r; exposure.wgsl): 0 when it's off.
@group(0) @binding(4) var exposureMap: texture_2d<f32>;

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

fn tap(uv: vec2f) -> vec3f {
  return textureSampleLevel(source, linearClamp, uv, 0.0).rgb;
}

// A 13-tap downsample (as in Call of Duty: Advanced Warfare's bloom): four
// overlapping 2x2 boxes and a centre one, weighted so it doesn't alias.
fn downsample(uv: vec2f) -> vec3f {
  let t = post.texel.xy;
  let a = tap(uv + t * vec2f(-2.0, -2.0));
  let b = tap(uv + t * vec2f(0.0, -2.0));
  let c = tap(uv + t * vec2f(2.0, -2.0));
  let d = tap(uv + t * vec2f(-2.0, 0.0));
  let e = tap(uv);
  let f = tap(uv + t * vec2f(2.0, 0.0));
  let g = tap(uv + t * vec2f(-2.0, 2.0));
  let h = tap(uv + t * vec2f(0.0, 2.0));
  let i = tap(uv + t * vec2f(2.0, 2.0));
  let j = tap(uv + t * vec2f(-1.0, -1.0));
  let k = tap(uv + t * vec2f(1.0, -1.0));
  let l = tap(uv + t * vec2f(-1.0, 1.0));
  let m = tap(uv + t * vec2f(1.0, 1.0));
  return e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
}

// A 2x2 box's weight in the prefilter: less the brighter it is (Karis's
// average), so a lone very bright pixel (a glint on something thinner than
// it) can't flash a blob of bloom around itself; broad bright light blooms
// as before.
fn karis(c: vec3f) -> f32 {
  return 1.0 / (1.0 + max(max(c.r, c.g), c.b));
}

// The 13 taps of downsample() as its five 2x2 boxes, each weighted by
// karis() (its weight's share kept).
fn downsampleSteady(uv: vec2f) -> vec3f {
  let t = post.texel.xy;
  let a = tap(uv + t * vec2f(-2.0, -2.0));
  let b = tap(uv + t * vec2f(0.0, -2.0));
  let c = tap(uv + t * vec2f(2.0, -2.0));
  let d = tap(uv + t * vec2f(-2.0, 0.0));
  let e = tap(uv);
  let f = tap(uv + t * vec2f(2.0, 0.0));
  let g = tap(uv + t * vec2f(-2.0, 2.0));
  let h = tap(uv + t * vec2f(0.0, 2.0));
  let i = tap(uv + t * vec2f(2.0, 2.0));
  let j = tap(uv + t * vec2f(-1.0, -1.0));
  let k = tap(uv + t * vec2f(1.0, -1.0));
  let l = tap(uv + t * vec2f(-1.0, 1.0));
  let m = tap(uv + t * vec2f(1.0, 1.0));
  let inner = (j + k + l + m) * 0.25;
  let topLeft = (a + b + d + e) * 0.25;
  let topRight = (b + c + e + f) * 0.25;
  let bottomLeft = (d + e + g + h) * 0.25;
  let bottomRight = (e + f + h + i) * 0.25;
  let wInner = 0.5 * karis(inner);
  let wTopLeft = 0.125 * karis(topLeft);
  let wTopRight = 0.125 * karis(topRight);
  let wBottomLeft = 0.125 * karis(bottomLeft);
  let wBottomRight = 0.125 * karis(bottomRight);
  let sum = inner * wInner + topLeft * wTopLeft + topRight * wTopRight + bottomLeft * wBottomLeft +
            bottomRight * wBottomRight;
  return sum / max(wInner + wTopLeft + wTopRight + wBottomLeft + wBottomRight, 1e-6);
}

@fragment
fn fs_prefilter(in: Varyings) -> @location(0) vec4f {
  return vec4f(downsampleSteady(in.uv), 1.0);
}

@fragment
fn fs_downsample(in: Varyings) -> @location(0) vec4f {
  return vec4f(downsample(in.uv), 1.0);
}

// Mixed into the level above (blended, by its alpha): a 3x3 tent.
@fragment
fn fs_upsample(in: Varyings) -> @location(0) vec4f {
  let t = post.texel.xy;
  var sum = tap(in.uv) * 4.0;
  sum += (tap(in.uv + vec2f(-t.x, 0.0)) + tap(in.uv + vec2f(t.x, 0.0)) + tap(in.uv + vec2f(0.0, -t.y)) +
          tap(in.uv + vec2f(0.0, t.y))) * 2.0;
  sum += tap(in.uv + vec2f(-t.x, -t.y)) + tap(in.uv + vec2f(t.x, -t.y)) + tap(in.uv + vec2f(-t.x, t.y)) +
         tap(in.uv + vec2f(t.x, t.y));
  return vec4f(sum / 16.0, post.bloom.x);
}

// --- Tone mappers: linear light in, linear 0..1 out ---------------------------

// ACES, as Stephen Hill fitted its RRT and ODT (sRGB in and out), with the
// usual 1 / 0.6 so mid-grey stays about where it was.
fn rrtAndOdtFit(v: vec3f) -> vec3f {
  let a = v * (v + 0.0245786) - 0.000090537;
  let b = v * (0.983729 * v + 0.4329510) + 0.238081;
  return a / b;
}

fn toneAces(color: vec3f) -> vec3f {
  // Columns of Hill's matrices (which he gives as rows).
  let toAces = mat3x3f(vec3f(0.59719, 0.07600, 0.02840),
                       vec3f(0.35458, 0.90834, 0.13383),
                       vec3f(0.04823, 0.01566, 0.83777));
  let fromAces = mat3x3f(vec3f(1.60475, -0.10208, -0.00327),
                         vec3f(-0.53108, 1.10813, -0.07276),
                         vec3f(-0.07367, -0.00605, 1.07602));
  return clamp(fromAces * rrtAndOdtFit(toAces * (color / 0.6)), vec3f(0.0), vec3f(1.0));
}

// AgX (Troy Sobotka's; this is Benjamin Wrensch's fit of its default look):
// into AgX's log space, its S-curve, and back out through the display's 2.2.
fn agxCurve(x: vec3f) -> vec3f {
  let x2 = x * x;
  let x4 = x2 * x2;
  return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

fn toneAgx(color: vec3f) -> vec3f {
  let inset = mat3x3f(vec3f(0.842479062253094, 0.0423282422610123, 0.0423756549057051),
                      vec3f(0.0784335999999992, 0.878468636469772, 0.0784336),
                      vec3f(0.0792237451477643, 0.0791661274605434, 0.879142973793104));
  let outset = mat3x3f(vec3f(1.19687900512017, -0.0528968517574562, -0.0529716355144438),
                       vec3f(-0.0980208811401368, 1.15190312990417, -0.0980434501171241),
                       vec3f(-0.0990297440797205, -0.0989611768448433, 1.15107367264116));
  let minEv = -12.47393;
  let maxEv = 4.026069;
  var v = inset * max(color, vec3f(1e-10));
  v = clamp(log2(v), vec3f(minEv), vec3f(maxEv));
  v = agxCurve((v - minEv) / (maxEv - minEv));
  v = outset * v;
  return pow(clamp(v, vec3f(0.0), vec3f(1.0)), vec3f(2.2));
}

// Khronos PBR Neutral: the materials' colours kept, only the brightest
// compressed (and desaturated as they are).
fn toneNeutral(color: vec3f) -> vec3f {
  let startCompression = 0.8 - 0.04;
  let desaturation = 0.15;
  let x = min(color.r, min(color.g, color.b));
  let offset = select(0.04, x - 6.25 * x * x, x < 0.08);
  var c = color - offset;
  let peak = max(c.r, max(c.g, c.b));
  if (peak < startCompression) {
    return clamp(c, vec3f(0.0), vec3f(1.0));
  }
  let d = 1.0 - startCompression;
  let newPeak = 1.0 - d * d / (peak + d - startCompression);
  c *= newPeak / peak;
  let g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
  return clamp(mix(c, vec3f(newPeak), g), vec3f(0.0), vec3f(1.0));
}

fn luminance(c: vec3f) -> f32 {
  return dot(c, vec3f(0.2126, 0.7152, 0.0722));
}

// The light graded into what the screen shows (ColorGrading's order).
fn grade(light: vec3f, uv: vec2f) -> vec3f {
  // On the light: exposure, white balance, contrast (around mid-grey, in
  // stops) and saturation.
  var c = max(light * post.tone.y, vec3f(0.0));
  c = max(mat3x3f(post.balance0.xyz, post.balance1.xyz, post.balance2.xyz) * c, vec3f(0.0));
  let midGrey = 0.18;
  c = midGrey * pow(max(c, vec3f(1e-6)) / midGrey, vec3f(post.tone.z));
  c = max(mix(vec3f(luminance(c)), c, post.tone.w), vec3f(0.0));

  // Into the screen's 0..1.
  let mapper = i32(post.tone.x + 0.5);
  if (mapper == 1) {
    c = toneAces(c);
  } else if (mapper == 2) {
    c = toneAgx(c);
  } else if (mapper == 3) {
    c = toneNeutral(c);
  } else {
    c = min(c, vec3f(1.0));
  }

  // On what the screen shows: lift, gain, gamma; then the vignette (from the
  // middle, 0, to the corners, 1, round on any screen).
  c = post.gain.rgb * (c + post.lift.rgb * (vec3f(1.0) - c));
  c = pow(clamp(c, vec3f(0.0), vec3f(1.0)), post.gamma.rgb);
  let fromMiddle = (uv - 0.5) * vec2f(post.grade.w, 1.0);
  let reach = length(fromMiddle) / length(vec2f(post.grade.w, 1.0) * 0.5);
  let edge = smoothstep(mix(0.9, 0.15, post.grade.z), 1.05, reach);
  return c * (1.0 - post.grade.y * edge);
}

// A tone-mapped colour (linear) with up to half a step of the screen's 8 bits
// of noise either way, so a smooth sky doesn't show in bands: interleaved
// gradient noise, which looks even. The target encodes it as sRGB, near enough
// a square root for how much light a step is.
fn dithered(color: vec3f, pixel: vec2f) -> vec3f {
  if (post.tone.x < 0.5) {
    return color;
  }
  let noise = fract(52.9829189 * fract(dot(pixel, vec2f(0.06711056, 0.00583715)))) - 0.5;
  let step = max(2.0 * sqrt(max(color, vec3f(0.0))), vec3f(1.0 / 12.92)) / 255.0;
  return color + step * noise;
}

@fragment
fn fs_composite(in: Varyings) -> @location(0) vec4f {
  // Drawn at the output's resolution, read pixel for pixel; at a render
  // scale, sampled where this pixel falls on it, stretched to fill.
  let scaled = post.scale.x != 1.0 || post.scale.y != 1.0;
  let pixel = select(vec2i(in.position.xy),
                     vec2i(in.uv * vec2f(textureDimensions(source))),
                     scaled);
  let scene = select(textureLoad(source, pixel, 0).rgb,
                     textureSampleLevel(source, linearClamp, in.uv, 0.0).rgb,
                     scaled);
  // (SFS_FIREFLIES: a pixel far brighter than those around it, magenta;
  // one not a number or infinite, cyan.)
  if (post.texel.z > 0.5) {
    let here = luminance(scene);
    let bits = bitcast<u32>(here) & 0x7f800000u;
    if (bits == 0x7f800000u) {
      return vec4f(0.0, 1.0, 1.0, 1.0);
    }
    var around = 0.0;
    for (var y = -1; y <= 1; y++) {
      for (var x = -1; x <= 1; x++) {
        if (x != 0 || y != 0) {
          around += luminance(textureLoad(source, pixel + vec2i(x, y), 0).rgb);
        }
      }
    }
    if (here > 4.0 * (around / 8.0) + post.texel.w) {
      return vec4f(1.0, clamp(log2(here) * 8.0 + 64.0, 0.0, 200.0) / 255.0, 1.0, 1.0);
    }
  }
  let light = mix(scene, textureSampleLevel(glow, linearClamp, in.uv, 0.0).rgb, post.bloom.w);
  // The target's alpha stays 1 (the editor shows the viewport as an image).
  if (post.grade.x < 0.5) {
    return vec4f(min(light, vec3f(1.0)), 1.0);
  }
  let corrected = exp2(textureLoad(exposureMap, vec2i(0), 0).r);
  return vec4f(dithered(grade(light * corrected, in.uv), in.position.xy), 1.0);
}
