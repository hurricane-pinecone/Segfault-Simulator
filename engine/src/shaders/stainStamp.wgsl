// Stamps shapes into a stain layer's tile (see stains.h): each instance a
// quad in the tile's texture space (u right, v down), its image's alpha
// tinted by its colour, drawn over what's there premultiplied, so the tile
// keeps the stains' colour (premultiplied) and coverage.

struct Stamp {
  @location(0) centreHalfU: vec4f, // xy where its middle lands, zw to its right edge
  @location(1) halfV: vec4f,       // xy to its bottom edge
  @location(2) color: vec4f,       // linear rgb, and how much of it shows
}

struct Stamped {
  @builtin(position) position: vec4f,
  @location(0) uv: vec2f,
  @location(1) color: vec4f,
}

@group(0) @binding(0) var shape: texture_2d<f32>;
@group(0) @binding(1) var shapeSampler: sampler;

@vertex
fn vs_stamp(@builtin(vertex_index) index: u32, stamp: Stamp) -> Stamped {
  var corners = array<vec2f, 6>(
    vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0),
    vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
  let corner = corners[index];
  let at = stamp.centreHalfU.xy + stamp.centreHalfU.zw * corner.x + stamp.halfV.xy * corner.y;
  var out: Stamped;
  out.position = vec4f(at.x * 2.0 - 1.0, 1.0 - at.y * 2.0, 0.0, 1.0);
  out.uv = corner * 0.5 + 0.5;
  out.color = stamp.color;
  return out;
}

@fragment
fn fs_stamp(in: Stamped) -> @location(0) vec4f {
  let coverage = textureSample(shape, shapeSampler, in.uv).a * in.color.a;
  return vec4f(in.color.rgb * coverage, coverage);
}
