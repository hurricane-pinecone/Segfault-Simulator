#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace sfs
{

/**
 * Grass growing on the entity's mesh (its MeshRendererComponent's): real
 * blades, each a curved, tapering strip, on every part of the mesh that faces
 * up (no steeper than 60 degrees). The GPU grows them around the camera each
 * frame, densest near it. They sway in the scene's wind (the Wind scene
 * data), and flatten where things move through
 * them (rigid bodies that bend grass, and GrassBenderComponent entities),
 * springing back afterwards.
 *
 * How it grows is painted (the editor's grass brush) into maps over the mesh
 * (see GrassMaps): where it grows, how long it is, and data for its material.
 * `paint` holds them as the scene starts; with none it grows everywhere, full
 * length. A game changes them as it plays through GrassModule.
 *
 * @param std::string material - what the blades look like ("asset:<id>" of a
 *        material asset; a node graph sees the blade's UV, across it and up
 *        it, v 1 at the root); empty: a plain green
 * @param float density - blades per square world unit
 * @param float height - a blade's height, in world units
 * @param float heightVariation - how much heights vary (0: all the same)
 * @param float heightPatches - how much of that is by patches of the ground,
 *        taller here and shorter there (0: all of it blade by blade): light
 *        and shade in soft patches
 * @param float heightPatchSize - about how big those patches are, in world
 *        units
 * @param float heightShading - how much darker shorter blades are, down among
 *        the others (0: shaded as if each stood alone)
 * @param float width - a blade's width at its root
 * @param int bladesPerTuft - 1: each blade grows by itself; more (up to 8):
 *        blades grow in tufts of that many, side by side, standing and
 *        bending together: fuller and clumpier
 * @param float stiffness - how little it sways in the wind (1: hardly)
 * @param float recovery - seconds flattened grass takes to stand back up
 * @param float drawDistance - how far from the camera grass is drawn; it
 *        thins out towards it
 * @param bool castsShadows - whether blades near the camera cast the sun's
 *        shadow (into its nearest cascade, where a blade's shadow is more
 *        than a speck; with one shadow map, the first few metres)
 * @param float selfShadow - how much darker the grass is down toward its
 *        roots, where the blades around it shut out the sky (and some of the
 *        sun): what makes a field look deep at any distance (0: none)
 * @param nlohmann::json paint - the painted maps (GrassMaps::toJson());
 *        edited by the brush, not shown
 */
struct [[sfs::component]] GrassComponent
{
  [[sfs::material]] std::string material;
  [[sfs::range(0, 2000)]] float density = 250.0f;
  [[sfs::range(0.02, 3)]] float height = 0.35f;
  [[sfs::range(0, 1)]] float heightVariation = 0.4f;
  [[sfs::range(0, 1)]] float heightPatches = 0.0f;
  [[sfs::range(0.05, 10)]] float heightPatchSize = 0.5f;
  [[sfs::range(0, 1)]] float heightShading = 0.5f;
  [[sfs::range(0.002, 0.2)]] float width = 0.03f;
  [[sfs::range(1, 8)]] int bladesPerTuft = 1;
  [[sfs::range(0, 1)]] float stiffness = 0.4f;
  [[sfs::range(0.1, 20)]] float recovery = 3.0f;
  [[sfs::range(5, 200)]] float drawDistance = 40.0f;
  bool castsShadows = true;
  [[sfs::range(0, 1)]] float selfShadow = 0.5f;
  nlohmann::json paint = nlohmann::json::object();
};

} // namespace sfs
