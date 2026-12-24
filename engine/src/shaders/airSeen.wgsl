// What the air does to what's seen through it (after air.wgsl, and the sky's
// textures declared): the lit pass's surfaces, its rain and the sky behind.
//
// Two kinds of air, one after the other. Fog and the rain's veil: near the
// camera from the grid of them (airVolume.wgsl), lit through the sun's
// shadows; past it, and where there's no grid, in closed form. And under a
// physical sky the clear air itself, which turns far things blue.

// The fog and rain between the camera and each point of a grid over the view
// (see airVolume.wgsl): rgb the light they add, a how much gets through. Read
// only while frame.air.w is above 0.
@group(0) @binding(17) var airVolume: texture_3d<f32>;

// What the air does to a point's light: what it adds, and how much of the
// point's own gets through.
struct Air {
  added: vec3f,
  through: vec3f,
}

// The sky at the horizon that way: what everything far enough off fades to.
fn horizonSky(direction: vec3f) -> vec3f {
  if (frame.skyMode.y < 0.5) {
    return max(frame.skyIrradiance[0].rgb * 0.282095, vec3f(0.0)) * frame.skyScale.rgb;
  }
  let level = normalize(vec3f(direction.xy, 0.05 * length(direction.xy) + 1e-4));
  return overcastHaze(textureSampleLevel(skyRadiance, skySampler, octEncode(level), 0.0).rgb) * frame.skyScale.rgb;
}

// What fog and the rain's veil do on the way to a point (rgb added, a through).
fn fogTo(worldPosition: vec3f) -> vec4f {
  let away = worldPosition - frame.cameraPosition.xyz;
  let reach = length(away);
  if (reach <= 0.0 || (frame.fog.x <= 0.0 && frame.rainVeil.x <= 0.0)) {
    return vec4f(0.0, 0.0, 0.0, 1.0);
  }
  let direction = away / reach;
  var seen = vec4f(0.0, 0.0, 0.0, 1.0);
  var start = 0.0;

  // The grid's, as far as it goes. Each of its slices holds what's between
  // the camera and its far side; before the first's, part of that.
  let along = dot(away, frame.cameraForward.xyz);
  if (frame.air.w > 0.0 && along > 0.0) {
    let slices = f32(textureDimensions(airVolume).z);
    let clip = frame.viewProjection * vec4f(worldPosition, 1.0);
    let ndc = clip.xy / max(clip.w, 1e-4);
    let slice = sqrt(min(along / frame.air.w, 1.0)) * slices;
    let at = vec3f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, (slice - 0.5) / slices);
    let grid = textureSampleLevel(airVolume, skySampler, at, 0.0);
    seen = mix(vec4f(0.0, 0.0, 0.0, 1.0), grid, min(slice, 1.0));
    start = reach * min(frame.air.w / along, 1.0);
  }
  if (reach > start) {
    let through = exp(-airDepth(direction, start, reach));
    let light = airLight(direction, 1.0) + lightningGlowAt(frame.cameraPosition.xyz + away * 0.5) * 0.3;
    seen = vec4f(seen.rgb + light * (seen.a * (1.0 - through)), seen.a * through);
  }

  // The most it's let hide.
  let hidden = 1.0 - seen.a;
  let most = frame.fogLight.x;
  if (hidden > most) {
    return vec4f(seen.rgb * (most / hidden), 1.0 - most);
  }
  return seen;
}

// What all the air between the camera and a point does. Clear air scatters the
// same light all along a way near the ground, so what it has added by some
// distance is the horizon's (what it adds in the end) x the share of that far
// its own scattering makes up, each colour by itself: blue soonest.
fn airAt(worldPosition: vec3f) -> Air {
  let fog = fogTo(worldPosition);
  if (frame.skyMode.x < 0.5) {
    return Air(fog.rgb, vec3f(fog.a));
  }
  let away = worldPosition - frame.cameraPosition.xyz;
  let clear = exp(-frame.air.rgb * length(away));
  return Air(fog.rgb + horizonSky(away) * (vec3f(1.0) - clear) * fog.a, clear * fog.a);
}
