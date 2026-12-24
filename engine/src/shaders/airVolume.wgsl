// The air near the camera, lit: a grid over the view (its cells a share of the
// picture across, thinner toward the camera), so fog and rain show the sun's
// shafts between shadows and glow round lamps (after meshCommon.wgsl,
// skyCommon.wgsl, air.wgsl and lightReach.wgsl).
//
// Two passes. cs_light finds the light the air in each cell scatters toward
// the eye, somewhere else in the cell each frame, averaged with the frames
// before (found where the cell was in them). cs_gather adds it up from the
// camera outward, for airSeen.wgsl. A slice's far side is
// (slice / slices)^2 of the grid's reach away, along the view.

struct AirVolume {
  previous: mat4x4f,       // the last frame's view-projection
  previousCamera: vec4f,   // xyz where its camera was, w how much of the last frame's light is kept (0: none)
  previousForward: vec4f,  // xyz which way it looked, w how far its grid reached
  params: vec4f,           // x where in each cell to look (0..1), y how much lamps light the air
}

@group(1) @binding(0) var<uniform> volume: AirVolume;
// cs_light: its own from the frame before; cs_gather: cs_light's.
@group(1) @binding(1) var source: texture_3d<f32>;
@group(1) @binding(2) var linearClamp: sampler;
@group(1) @binding(3) var result: texture_storage_3d<rgba16float, write>;

// Which way a cell's column goes from the camera (unit), by its place on the
// screen (uv).
fn columnDirection(uv: vec2f) -> vec3f {
  let far = frame.inverseViewProjection * vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 1.0, 1.0);
  return normalize(far.xyz / far.w - frame.cameraPosition.xyz);
}

// The light lamps near a point give the air there, toward the eye.
fn lampLight(pixel: vec2f, p: vec3f, direction: vec3f) -> vec3f {
  if (frame.clusterSize.w == 0u || volume.params.y <= 0.0) {
    return vec3f(0.0);
  }
  var sum = vec3f(0.0);
  let range = clusterRanges[clusterOf(pixel, p)];
  for (var i = 0u; i < range.y; i++) {
    let light = pointLights[clusterLights[range.x + i]];
    let shone = lightAt(light, p);
    if (shone <= 0.0) {
      continue;
    }
    let onward = normalize(p - light.positionRadius.xyz);
    let color = light.colorIntensity.rgb / max(max(light.colorIntensity.r, light.colorIntensity.g),
                                               max(light.colorIntensity.b, 1e-3));
    sum += color * (shone * pointShadow(light, p, vec3f(0.0)) * airPhase(dot(-direction, onward)));
  }
  // (As bright as on surfaces: x 2, in the sky's units; x pi, per steradian.)
  return sum * (2.0 * PI * frame.skyLight.z * volume.params.y);
}

@compute @workgroup_size(4, 4, 4)
fn cs_light(@builtin(global_invocation_id) id: vec3u) {
  let size = vec3f(textureDimensions(result));
  if (any(vec3f(id) >= size)) {
    return;
  }
  let uv = (vec2f(id.xy) + 0.5) / size.xy;
  let direction = columnDirection(uv);
  let slant = max(dot(direction, frame.cameraForward.xyz), 1e-3);
  let within = (f32(id.z) + volume.params.x) / size.z;
  let p = frame.cameraPosition.xyz + direction * (within * within * frame.air.w / slant);
  var light = airLight(direction, sunReachesAir(p) * cloudShadowAt(p)) +
              lampLight(uv * frame.rainVeil.yz, p, direction) + lightningGlowAt(p) * 0.3;

  // The frames before's, where the middle of the cell was in the last.
  if (volume.previousCamera.w > 0.0) {
    let middle = (f32(id.z) + 0.5) / size.z;
    let q = frame.cameraPosition.xyz + direction * (middle * middle * frame.air.w / slant);
    let clip = volume.previous * vec4f(q, 1.0);
    let along = dot(q - volume.previousCamera.xyz, volume.previousForward.xyz);
    if (clip.w > 0.0 && along > 0.0) {
      let ndc = clip.xy / clip.w;
      let was = vec3f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, sqrt(along / volume.previousForward.w));
      if (all(was >= vec3f(0.0)) && all(was <= vec3f(1.0))) {
        light = mix(light, textureSampleLevel(source, linearClamp, was, 0.0).rgb, volume.previousCamera.w);
      }
    }
  }
  textureStore(result, id, vec4f(light, 1.0));
}

@compute @workgroup_size(8, 8, 1)
fn cs_gather(@builtin(global_invocation_id) id: vec3u) {
  let size = textureDimensions(result);
  if (any(id.xy >= size.xy)) {
    return;
  }
  let direction = columnDirection((vec2f(id.xy) + 0.5) / vec2f(size.xy));
  let reach = frame.air.w / max(dot(direction, frame.cameraForward.xyz), 1e-3);
  var added = vec3f(0.0);
  var through = 1.0;
  var near = 0.0;
  for (var slice = 0u; slice < size.z; slice++) {
    let share = f32(slice + 1u) / f32(size.z);
    let far = share * share * reach;
    let past = exp(-airDepth(direction, near, far));
    added += textureLoad(source, vec3u(id.xy, slice), 0).rgb * (through * (1.0 - past));
    through *= past;
    near = far;
    textureStore(result, vec3u(id.xy, slice), vec4f(added, through));
  }
}
