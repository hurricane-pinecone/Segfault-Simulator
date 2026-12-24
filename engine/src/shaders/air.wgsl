// The air between the camera and what's seen: how much fog and falling rain
// stand in the way, and the light they scatter toward the eye (after
// meshCommon.wgsl). Shared by the grid of air near the camera
// (airVolume.wgsl) and what reads it (airSeen.wgsl).

const PI: f32 = 3.14159265;

// The rain's veil starts this far off (m): the streaks themselves fill what's
// nearer.
const VEIL_START: f32 = 5.0;

// How thick the fog and the rain's veil are along `direction` (unit) from the
// camera, from `near` to `far` metres away: their optical depth (e to the
// minus this gets through). The fog, thickest at its base height and thinning
// exponentially above, in closed form (as fogOpacity() in fog.cpp); the veil
// is as thick at every height.
fn airDepth(direction: vec3f, near: f32, far: f32) -> f32 {
  var depth = frame.rainVeil.x * max(far - max(near, VEIL_START), 0.0);
  let start = max(near, frame.fog.w);
  let travelled = far - start;
  if (frame.fog.x <= 0.0 || travelled <= 0.0) {
    return depth;
  }
  let k = frame.fog.y;
  let height = frame.cameraPosition.z + direction.z * start - frame.fog.z;
  let rise = direction.z * travelled;
  let here = exp(min(-k * height, 80.0));
  let there = exp(min(-k * (height + rise), 80.0));
  let slope = k * rise;
  let level = abs(slope) <= 1e-3;
  let mean = select((here - there) / select(slope, 1.0, level), 0.5 * (here + there), level);
  depth += frame.fog.x * travelled * mean;
  return depth;
}

// How much of a light's is scattered by `cosAngle` from where it was going
// (Henyey-Greenstein, per steradian: fogPhase() in fog.cpp), and scattered
// again: in fog, light that's scattered out of its way mostly comes back by
// another, each time more evenly (Wrenninge 2013's octaves).
fn airPhase(cosAngle: f32) -> f32 {
  var sum = 0.0;
  var share = 1.0;
  var g = frame.fogLight.y;
  for (var i = 0; i < 3; i++) {
    let d = 1.0 + g * g - 2.0 * g * clamp(cosAngle, -1.0, 1.0);
    sum += share * (1.0 - g * g) / (4.0 * PI * d * sqrt(d));
    share *= 0.5;
    g *= 0.5;
  }
  return sum;
}

// The light fog and rain scatter toward the eye looking along `direction`
// (unit), where they're thick: what of the sun's reaches them (`sunReach`,
// 0..1), and the sky's from all around. Under a flat sky, its colour.
fn airLight(direction: vec3f, sunReach: f32) -> vec3f {
  if (frame.skyMode.x < 0.5) {
    return frame.sky.rgb;
  }
  let sun = frame.sunLight.rgb * frame.sunBalance.rgb;
  let around = max(frame.skyIrradiance[0].rgb * 0.282095, vec3f(0.0)) * frame.ambientBalance.rgb;
  return sun * (PI * airPhase(dot(direction, frame.sunDirection.xyz)) * sunReach) + around;
}
