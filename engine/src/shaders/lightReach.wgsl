// What light reaches a point: the sun's through its shadow maps and the clouds,
// and the point lights near it (after meshCommon.wgsl, skyCommon.wgsl and
// air.wgsl). The lit pass lights surfaces by it (meshLit.wgsl), and the air
// between them is lit by it too (airVolume.wgsl).

@group(0) @binding(1) var shadowMap: texture_depth_2d;
@group(0) @binding(2) var shadowSampler: sampler_comparison;

// Sun visibility: 1 = lit, 0 = fully in shadow. A grid of hardware-filtered
// comparison taps, spread by `softness` texels, gives soft edges.
fn sunVisibility(worldPosition: vec3f, normal: vec3f) -> f32 {
  if (frame.shadow.x < 0.5) {
    return 1.0;
  }
  if (frame.cascadeInfo.x > 1.5) {
    return cascadedVisibility(worldPosition, normal);
  }

  // Nudge the lookup off the surface along its normal, by a texel and a half
  // of world distance, so a surface never shadows itself at grazing sun
  // angles.
  let offsetPosition = worldPosition + normal * (frame.shadow.w * 1.5);
  let lightClip = frame.lightViewProjection * vec4f(offsetPosition, 1.0);
  let ndc = lightClip.xyz / lightClip.w;
  let uv = vec2f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);

  // Outside the shadow map's coverage: treat as lit.
  if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0)) || ndc.z > 1.0) {
    return 1.0;
  }

  let depth = ndc.z - frame.shadow.y;
  let spread = frame.shadow.z;
  var sum = 0.0;
  for (var y = -1; y <= 1; y++) {
    for (var x = -1; x <= 1; x++) {
      let tap = uv + vec2f(f32(x), f32(y)) * spread;
      sum += textureSampleCompareLevel(shadowMap, shadowSampler, tap, depth);
    }
  }
  return sum / 9.0;
}

// Where a point is in one cascade's part of the shadow atlas.
struct CascadePlace {
  uv: vec2f,
  depth: f32,  // to compare with the map's
  inside: f32, // how far inside the cascade (0 at its edge, 1 at its centre; below 0: outside it)
}

fn cascadePlace(cascade: u32, worldPosition: vec3f, normal: vec3f) -> CascadePlace {
  let params = frame.cascadeParams[cascade];
  // Off the surface by a texel and a half of this cascade's, as the one map.
  let offsetPosition = worldPosition + normal * (params.x * 1.5);
  let lightClip = frame.cascades[cascade] * vec4f(offsetPosition, 1.0);
  let ndc = lightClip.xyz / lightClip.w;
  let inside = 1.0 - max(abs(ndc.x), abs(ndc.y));
  if (inside <= 0.0 || ndc.z > 1.0 || ndc.z < 0.0) {
    return CascadePlace(vec2f(0.0), 0.0, -1.0);
  }
  // Into its tile of the atlas, the filter's taps kept within it.
  let rect = frame.cascadeRects[cascade];
  let margin = params.zw / rect.zw * 1.5 + vec2f(1e-4);
  let local = clamp(vec2f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5), margin, vec2f(1.0) - margin);
  return CascadePlace(rect.xy + local * rect.zw, ndc.z - params.y, inside);
}

// One cascade's look at a point: x its visibility, y how far inside the
// cascade it is (cascadePlace()).
fn cascadeTap(cascade: u32, worldPosition: vec3f, normal: vec3f) -> vec2f {
  let place = cascadePlace(cascade, worldPosition, normal);
  if (place.inside < 0.0) {
    return vec2f(1.0, -1.0);
  }
  let spread = frame.cascadeParams[cascade].zw;
  var sum = 0.0;
  for (var y = -1; y <= 1; y++) {
    for (var x = -1; x <= 1; x++) {
      let tap = place.uv + vec2f(f32(x), f32(y)) * spread;
      sum += textureSampleCompareLevel(shadowMap, shadowSampler, tap, place.depth);
    }
  }
  return vec2f(sum / 9.0, place.inside);
}

// Sun visibility from cascades: the finest whose box holds the point,
// blended into the next over its edge, fading out at the far end.
fn cascadedVisibility(worldPosition: vec3f, normal: vec3f) -> f32 {
  let count = u32(frame.cascadeInfo.x);
  let band = frame.cascadeInfo.y;
  let along = dot(worldPosition - frame.cameraPosition.xyz, frame.cameraForward.xyz);
  let fade = smoothstep(frame.cascadeInfo.z, frame.cascadeInfo.w, along);
  if (fade >= 1.0) {
    return 1.0;
  }
  for (var c = 0u; c < count; c++) {
    let tap = cascadeTap(c, worldPosition, normal);
    if (tap.y < 0.0) {
      continue;
    }
    var visibility = tap.x;
    if (tap.y < band && c + 1u < count) {
      let next = cascadeTap(c + 1u, worldPosition, normal);
      if (next.y >= 0.0) {
        visibility = mix(next.x, tap.x, tap.y / band);
      }
    }
    return mix(visibility, 1.0, fade);
  }
  return 1.0;
}

// Sun visibility at a point in the air: one tap of the finest cascade that
// holds it (the air's own cells and frames smooth it).
fn sunReachesAir(p: vec3f) -> f32 {
  if (frame.shadow.x < 0.5 || frame.cascadeInfo.x < 1.5) {
    return sunVisibility(p, vec3f(0.0));
  }
  let along = dot(p - frame.cameraPosition.xyz, frame.cameraForward.xyz);
  let fade = smoothstep(frame.cascadeInfo.z, frame.cascadeInfo.w, along);
  for (var c = 0u; c < u32(frame.cascadeInfo.x); c++) {
    let place = cascadePlace(c, p, vec3f(0.0));
    if (place.inside >= 0.0) {
      return mix(textureSampleCompareLevel(shadowMap, shadowSampler, place.uv, place.depth), 1.0, fade);
    }
  }
  return 1.0;
}

// The frame's point lights, and which of them each cluster (a screen tile x a
// depth slice) lists; see lightClusters.h, whose ClusterGrid this must match.
struct PointLight {
  positionRadius: vec4f, // xyz world position, w reach
  colorIntensity: vec4f, // rgb tint, w intensity
  shadow: vec4f,         // x its shadow map's layer (-1: none), y 1 / its face size,
                         // z how big it is (its source's radius), w a spot's
                         // 1 / (cos inner - cos outer) (0: not a spot)
  spot: vec4f,           // a spot's: xyz its axis, w the cosine of its outer angle
}

@group(0) @binding(3) var<storage, read> pointLights: array<PointLight>;
// Per cluster: its lights' first index and count, its decals' (see
// lightClusters.h).
@group(0) @binding(4) var<storage, read> clusterRanges: array<vec4u>;
// Indices into pointLights, then into decals.
@group(0) @binding(5) var<storage, read> clusterLights: array<u32>;
// The shadowed lights' cube shadow maps: each texel how far the nearest
// surface in its direction is from the light, / the light's reach (see
// meshPointShadow.wgsl).
@group(0) @binding(6) var pointShadowMaps: texture_depth_cube_array;

// How strongly a point light shines at a point, by how far off it is and,
// for a spot, where in its cone (none past its reach or outside the cone).
fn lightAt(light: PointLight, worldPosition: vec3f) -> f32 {
  let toLight = light.positionRadius.xyz - worldPosition;
  let dist = length(toLight);
  let reach = 1.0 - dist / light.positionRadius.w;
  if (reach <= 0.0) {
    return 0.0;
  }
  // A spot lights only its cone, fading out between its inner and outer
  // angles (a point light's w is 0: all round).
  var cone = 1.0;
  if (light.shadow.w > 0.0) {
    let direction = toLight / max(dist, 1e-4);
    cone = clamp((dot(-direction, light.spot.xyz) - light.spot.w) * light.shadow.w, 0.0, 1.0);
    cone = cone * cone * (3.0 - 2.0 * cone);
  }
  return light.colorIntensity.w * cone * reach * reach * reach * (reach * (reach * 6.0 - 15.0) + 10.0);
}

// How much of a shadowed light reaches a point (0 to 1): its distance from
// the light against the nearest surface's in that direction, softened over a
// few texels. 1 for a light without shadows.
fn pointShadow(light: PointLight, worldPosition: vec3f, geometryNormal: vec3f) -> f32 {
  let layer = i32(light.shadow.x);
  if (layer < 0) {
    return 1.0;
  }
  // Under a physical sky, a lamp's shadow fades out as daylight drowns the
  // lamp out (PhysicalSky::lampShadow), until it's no longer drawn.
  var shows = 1.0;
  if (frame.skyMode.x > 0.5) {
    shows = smoothstep(0.2, 0.4, light.colorIntensity.w * frame.skyLight.x);
  }
  let center = light.positionRadius.xyz;
  // A texel there is about this wide (a face spans 90 degrees): step off the
  // surface by a little more, so it doesn't shadow itself.
  let texel = 2.0 * distance(worldPosition, center) * light.shadow.y;
  let toPoint = worldPosition + geometryNormal * (texel * 1.5) - center;
  let reference = length(toPoint) / light.positionRadius.w - 0.002;

  // Five taps: the direction, and a texel either way across it.
  let direction = normalize(toPoint);
  let helper = select(vec3f(0.0, 0.0, 1.0), vec3f(1.0, 0.0, 0.0), abs(direction.z) > 0.9);
  let across = normalize(cross(direction, helper)) * (2.0 * light.shadow.y);
  let up = cross(direction, across);
  var lit = textureSampleCompareLevel(pointShadowMaps, shadowSampler, direction, layer, reference);
  lit += textureSampleCompareLevel(pointShadowMaps, shadowSampler, direction + across, layer, reference);
  lit += textureSampleCompareLevel(pointShadowMaps, shadowSampler, direction - across, layer, reference);
  lit += textureSampleCompareLevel(pointShadowMaps, shadowSampler, direction + up, layer, reference);
  lit += textureSampleCompareLevel(pointShadowMaps, shadowSampler, direction - up, layer, reference);
  return mix(1.0, lit / 5.0, shows);
}

// The cluster a pixel (framebuffer position) at a world position is in.
fn clusterOf(pixel: vec2f, worldPosition: vec3f) -> u32 {
  let size = frame.clusterSize;
  let depthRange = frame.clusterDepth;
  let tile = min(vec2u(floor(pixel / depthRange.w)), size.xy - vec2u(1u));
  let depth = dot(worldPosition - frame.cameraPosition.xyz, frame.cameraForward.xyz);
  let slice = clamp(floor(log(max(depth, depthRange.x) / depthRange.x) * depthRange.z), 0.0,
                    f32(size.z - 1u));
  return (u32(slice) * size.y + tile.y) * size.x + tile.x;
}

// How much of the sun's (or the moon's) light a physical sky's clouds let
// reach a point, x frame.cloudBase.w (sunLight is dimmed by their average:
// this puts it back where they aren't, and takes it where they are): their
// layer where the light's line to the point crosses it. 1 without clouds.
fn cloudShadowAt(worldPosition: vec3f) -> f32 {
  if (frame.cloudBase.w <= 0.0) {
    return 1.0;
  }
  let toLight = frame.sunDirection.xyz;
  let rise = CLOUD_ALTITUDE * 1000.0 - worldPosition.z;
  let slant = toLight.xy / max(toLight.z, 0.08);
  let p = (worldPosition.xy + slant * rise) * 0.001 + frame.windDrift.zw;
  // A closing deck has no gaps left to let the sun through (as clearSky()).
  let deck = smoothstep(0.75, 1.0, frame.rainClouds.w);
  let density = mix(cloudDensityAt(p, frame.rainClouds.w, 4), 1.0, deck);
  let blocked = (0.85 + 0.12 * frame.cloudLight.w) * density;
  return (1.0 - blocked) * (1.0 - 0.9 * deck) * frame.cloudBase.w;
}
