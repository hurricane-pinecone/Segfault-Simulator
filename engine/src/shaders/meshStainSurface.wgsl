// A stain layer's surface (MeshMaterial::stainLayer; see stains.h): each
// quad one of its tiles, its uv's whole part the tile's index in the array
// and its fraction where in the tile (gutter included). The tile holds the
// stains' colour (premultiplied) and coverage; from the coverage round each
// point comes its edge: soft over a few texels, a rim rising over the rim
// width (tilting the normal, so a wet stain's edge catches the light), and a
// deep middle, darker, where it's covered all round. Must match
// WebGpuRenderer's StainUniforms.

struct Stain {
  params: vec4f, // x rim width (in a tile's texture space), y rim height, z depth shade, w roughness
}

@group(1) @binding(0) var<uniform> stain: Stain;
@group(1) @binding(1) var tiles: texture_2d_array<f32>;
@group(1) @binding(2) var tileSampler: sampler;

fn stainAt(uv: vec2f, tile: i32) -> vec4f {
  return textureSampleLevel(tiles, tileSampler, uv, tile, 0.0);
}

fn surface(in: SurfaceIn) -> Surface {
  let tile = i32(floor(in.uv.x));
  let uv = vec2f(in.uv.x - f32(tile), in.uv.y);
  let rim = stain.params.x;
  let near = rim * 0.5;
  let here = stainAt(uv, tile);
  let left = stainAt(uv - vec2f(near, 0.0), tile);
  let right = stainAt(uv + vec2f(near, 0.0), tile);
  let up = stainAt(uv - vec2f(0.0, near), tile);
  let down = stainAt(uv + vec2f(0.0, near), tile);
  let farLeft = stainAt(uv - vec2f(rim, 0.0), tile).a;
  let farRight = stainAt(uv + vec2f(rim, 0.0), tile).a;
  let farUp = stainAt(uv - vec2f(0.0, rim), tile).a;
  let farDown = stainAt(uv + vec2f(0.0, rim), tile).a;
  let deep = rim * 2.5;
  let depth = (stainAt(uv + vec2f(deep, deep), tile).a + stainAt(uv + vec2f(-deep, deep), tile).a +
               stainAt(uv + vec2f(deep, -deep), tile).a + stainAt(uv + vec2f(-deep, -deep), tile).a) * 0.25;

  // Colour and coverage near the point (so the edge is soft, and its colour
  // is the stain's, not the empty ground's).
  let around = here + left + right + up + down;
  let coverage = around.a * 0.2;
  let color = around.rgb / max(around.a, 1e-4);

  // Rising into the stain: the normal tilts out of it (tangent +x is +u,
  // +y is -v).
  let slopeU = (right.a - left.a) + 0.5 * (farRight - farLeft);
  let slopeV = (down.a - up.a) + 0.5 * (farDown - farUp);
  let height = stain.params.y;

  var result: Surface;
  result.baseColor = color * (1.0 - stain.params.z * depth);
  result.alpha = smoothstep(0.05, 0.55, coverage);
  result.metallic = 0.0;
  result.roughness = stain.params.w;
  result.normal = normalize(vec3f(-slopeU * height, slopeV * height, 1.0));
  result.emission = vec3f(0.0);
  result.alphaClip = 0.0;
  result.bloom = 1.0;
  return result;
}

fn surfaceAlphaMode() -> u32 {
  return ALPHA_BLEND;
}
