#pragma once

// How the engine's mesh shaders are put together, for every GPU backend: the
// WGSL each pass compiles, whichever API then runs it.

#include "engine/core/rendering/material.h"
#include "engine/core/rendering/materialGraphCompiler.h"
#include "engine/generated/embeddedWgsl.h"

#include <string>
#include <string_view>

namespace sfs::shaders
{

/**
 * A mesh pass's whole shader: the shared declarations (and the sky's
 * helpers), the surface interface, a material's surface, then the pass
 * itself.
 */
inline std::string meshPass(std::string_view surface, std::string_view pass)
{
  std::string source(meshCommonWgsl);
  source += skyCommonWgsl;
  source += meshSurfaceWgsl;
  source += surface;

  // Vertices where they are, unless the surface places them itself; back
  // faces' normals turned round, unless it keeps them; how solid it is from
  // the surface, unless it says more cheaply; projected decals laid on it,
  // unless it takes none.
  if (surface.find("fn surfaceVertex(") == std::string_view::npos)
    source += "\nfn surfaceVertex(v: SurfaceVertex) -> SurfaceVertex {\n"
              "  return v;\n}\n";

  if (surface.find("fn surfaceFlipsBackFaces(") == std::string_view::npos)
    source += "\nfn surfaceFlipsBackFaces() -> bool {\n"
              "  return true;\n}\n";

  if (surface.find("fn surfaceReceivesDecals(") == std::string_view::npos)
    source += "\nfn surfaceReceivesDecals() -> bool {\n"
              "  return true;\n}\n";

  if (surface.find("fn surfaceAlpha(") == std::string_view::npos)
    source += "\nfn surfaceAlpha(in: SurfaceIn) -> vec2f {\n"
              "  let s = surface(in);\n"
              "  return vec2f(s.alpha, s.alphaClip);\n}\n";

  source += pass;
  return source;
}

/** A physical sky's reflection passes (sky.wgsl). */
inline std::string skyPasses()
{
  return std::string(skyCommonWgsl) + std::string(skyWgsl);
}

/** A physical sky's background, drawn in the lit pass. */
inline std::string skyBackground()
{
  return std::string(meshCommonWgsl) + std::string(skyCommonWgsl) +
         std::string(airWgsl) + std::string(airSeenWgsl) +
         std::string(skyBackgroundWgsl);
}

/**
 * The lit pass's lighting (meshLit.wgsl, with what light reaches a point and
 * the air it's seen through), then its vertex stage: meshLitVertex.wgsl's for
 * meshes, meshGrass.wgsl's for grass.
 */
inline std::string litPass(std::string_view vertex)
{
  return std::string(airWgsl) + std::string(airSeenWgsl) +
         std::string(lightReachWgsl) + std::string(meshLitWgsl) +
         std::string(vertex);
}

/**
 * Whether a surface can be found at a vertex as well as at a fragment: it
 * samples no textures by their derivatives and cuts nothing out.
 * @param surface the surface's WGSL
 */
inline bool surfaceFitsVertices(std::string_view surface)
{
  for (const std::string_view needsFragment : {"textureSample(",
                                               "textureSampleBias(",
                                               "textureSampleCompare(",
                                               "dpdx",
                                               "dpdy",
                                               "fwidth",
                                               "discard"})
    if (surface.find(needsFragment) != std::string_view::npos)
      return false;

  return true;
}

/**
 * Grass's lit vertex stage (for litPass()): its blades, and its ground; and
 * its blades lit at their vertices, for a surface that can be.
 * @param surface the surface's WGSL
 */
inline std::string grassPass(std::string_view surface)
{
  std::string source = std::string(grassBladeWgsl) + std::string(meshGrassWgsl);

  if (surfaceFitsVertices(surface))
    source += meshGrassVertexLitWgsl;

  return source;
}

/**
 * Grass's blades into the sun's shadow map (no surface: depth only; the
 * sky's helpers, which the shared declarations use).
 */
inline std::string grassShadowPass()
{
  return std::string(meshCommonWgsl) + std::string(skyCommonWgsl) +
         std::string(grassBladeWgsl) + std::string(meshGrassShadowWgsl);
}

/**
 * The passes working out ambient occlusion (ambientOcclusion.wgsl): the
 * depth and normals of what's drawn (a mesh pass), then the occlusion and
 * its blur (full-screen passes).
 */
inline std::string occlusionPasses()
{
  return std::string(ambientOcclusionWgsl);
}

/**
 * Rain's streaks, splashes and drips (rain.wgsl), drawn in the lit pass and lit
 * as its surfaces are: the lit pass's lighting with the standard surface (its
 * fragment stage unused), then rain's own stages.
 */
inline std::string rainPass()
{
  return meshPass(meshStandardSurfaceWgsl, litPass(rainWgsl));
}

/**
 * Debug lines (debugLines.wgsl), drawn in the lit pass: the shared
 * declarations (the frame's view) and the sky's helpers they use, then the
 * lines' own stages.
 */
inline std::string debugLinePass()
{
  return std::string(meshCommonWgsl) + std::string(skyCommonWgsl) +
         std::string(debugLinesWgsl);
}

/** The passes lighting the air near the camera (airVolume.wgsl). */
inline std::string airVolumePasses()
{
  return std::string(meshCommonWgsl) + std::string(skyCommonWgsl) +
         std::string(airWgsl) + std::string(lightReachWgsl) +
         std::string(airVolumeWgsl);
}

/** The standard surface's WGSL (for materials without a graph). */
inline std::string standardSurface()
{
  return std::string(meshStandardSurfaceWgsl);
}

/**
 * A material graph's surface for an alpha mode. The mode is baked in, so the
 * passes' branches on it fold away.
 */
inline std::string graphSurface(const materialGraph::MaterialShader& shader,
                                AlphaMode mode)
{
  const char* constant = mode == AlphaMode::Mask       ? "ALPHA_MASK"
                         : mode == AlphaMode::Blend    ? "ALPHA_BLEND"
                         : mode == AlphaMode::Additive ? "ALPHA_ADDITIVE"
                                                       : "ALPHA_OPAQUE";
  return shader.wgsl() + "\nfn surfaceAlphaMode() -> u32 {\n  return " +
         constant + ";\n}\n";
}

} // namespace sfs::shaders
