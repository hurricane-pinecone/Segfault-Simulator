// Grass blades lit at their vertices (after meshGrass.wgsl), for all but
// the nearest list's: a triangle or three each, a pixel or a few wide. A triangle that small is
// shaded a block of 2 x 2 pixels at a time however little of each it covers,
// so its fragments cost several times what they show; its vertices, lit
// by the very same light (shadeSurface()), cost less and look the same.
//
// Only for a surface that can be found at a vertex: one that samples no
// textures by their derivatives and cuts nothing out (see
// shaders::surfaceFitsVertices()).

//
// Its light runs near enough straight from vertex to vertex, but for the
// sun's as the blades over it take it (sunThroughBlades()): that falls off in
// a curve, so its fragments find that share, or a far field would be brighter
// than a near one.

struct LitBladeOut {
  @builtin(position) @invariant clip: vec4f,
  // Its light, but the sun's; and how far up it (bladesAbove()'s t).
  @location(0) @interpolate(perspective, centroid) color: vec4f,
  // The sun's, as if no blades were over it; and how much is (bladesOverRoot()).
  @location(1) @interpolate(perspective, centroid) sunlit: vec4f,
}

@vertex
fn vs_lit(@builtin(vertex_index) index: u32, @builtin(instance_index) instance: u32) -> LitBladeOut {
  let point = bladePoint(index, instance);
  let blade = bladeOut(point);
  var out: LitBladeOut;
  out.clip = blade.clip;
  var seen = bladeVertexOut(blade);
  // The pixel it's at, as a fragment has it.
  let ndc = blade.clip.xy / max(blade.clip.w, 1e-4);
  seen.clip = vec4f((vec2f(ndc.x, -ndc.y) * 0.5 + 0.5) * frame.rainVeil.yz, blade.clip.zw);
  // The side the rasterizer finds facing the camera (see bladeOut()'s sun).
  let toEye = frame.cameraPosition.xyz - blade.worldPosition;
  let normal = blade.normal * select(1.0, -1.0, dot(cross(point.b.across, point.along), toEye) < 0.0);
  seen.normal = normal;

  var here: SurfaceIn;
  here.uv = seen.uv;
  here.position = seen.worldPosition;
  here.normal = normal;
  here.tangent = normalize(point.b.across - normal * dot(normal, point.b.across));
  here.bitangent = cross(normal, here.tangent);
  here.toView = normalize(toEye);
  here.vertexColor = seen.vertexColor;
  here.time = frame.time.x;
  here.grass = seen.grass;
  here.grassData = seen.grassData;
  let s = surface(here);
  let bumped = normalize(here.tangent * s.normal.x + here.bitangent * s.normal.y + normal * s.normal.z);
  let found = bladeFound(blade, normal);
  // (Under a flat sky the sun's isn't told apart: all of it's found here.)
  let share = bladeSunShare(blade);
  let apart = frame.skyMode.x > 0.5;
  let light = Found(found.air, found.clouds, found.sun * select(share, 1.0, apart), false);
  let lit = shadeSurface(seen, s, normal, bumped, seen.tint.a, light);
  let crossed = bladesOverRoot(point.b.height) * (1.0 - bladeShadowsAt(length(toEye)));
  out.color = vec4f((lit.color - lit.sunlit) * found.air.through + found.air.added, blade.along.x);
  out.sunlit = vec4f(lit.sunlit * found.air.through, select(0.0, crossed, apart));
  return out;
}

@fragment
fn fs_lit(in: LitBladeOut) -> @location(0) vec4f {
  return vec4f(in.color.rgb + in.sunlit.rgb * exp(-in.sunlit.w * bladesAbove(in.color.a)), 1.0);
}
