#pragma once

#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace sfs
{

class AssetStore;
struct DeformerComponent;
class MeshLibrary;
struct TextureData;

/**
 * Presses deformable surfaces in where things go over them, each step: the
 * ground's gameplay side of tyre tracks, ruts and furrows, which a game reads
 * (to settle a vehicle into its ruts, to find puddles) and which
 * DeformationModule draws.
 *
 * Each entity drawn with a terrain material that's TerrainMaterial::deformable
 * gets a DeformableSurfaceComponent (looked for once a frame): its
 * DeformationMap, how far its ground is pressed in or pushed up, a few
 * centimetres a texel. Each step, every DeformerComponent's meshes (with their
 * children's) that moved far enough since they last pressed (a few
 * centimetres, so a high frame rate or step rate costs no more) press their
 * undersides near the ground (what's seen of them from below, lugs, blades and
 * all) down to their sink depth below them, deeper on softer ground, and the
 * soil they push out rises alongside. One sliding rather than rolling (a
 * blade's edge) is pressed all along the way it went since it last pressed, so
 * its groove's unbroken; so is one rolling that went further in a step than it
 * presses at. Where each of a deformer's meshes last pressed is kept on its
 * DeformerComponent.
 *
 * Game code reaches it through the `deformation()` facility: a surface's map
 * to read or change, its height pressed in as it is, stamps, weathering,
 * softness and contacts. StandardScene adds it, after the RenderSystem (whose
 * meshes it reads) and before any game system, so what it presses at the start
 * of a step is what moved up to the end of the last (the first step presses
 * nothing: nothing has moved yet).
 *
 * Memory: each surface's map (on its component), each deformer mesh's last
 * press (on its deformer), the underside shapes of deformer meshes by mesh
 * (made once), and scratch reused from press to press. Cost: a pass over the
 * meshes with a parent or a deformer a step, and a press for each deformer
 * mesh that moved its stride.
 */
class DeformationSystem : public System
{
public:
  /**
   * A system over a scene's meshes and assets.
   * @param meshes the RenderSystem's mesh library (bounds, poses, vertices)
   * @param assets the scene's asset store (tread and stamp images)
   */
  DeformationSystem(MeshLibrary& meshes, AssetStore& assets);

  /**
   * Flattens a surface inside a world XY polygon.
   * @param ground the surface's entity
   * @param polygon the polygon
   */
  void clearRegion(const Entity& ground, std::span<const glm::vec2> polygon);
  /**
   * Flattens a surface inside a world XY rectangle.
   * @param ground the surface's entity
   * @param low the rectangle's low corner
   * @param high its high corner
   */
  void clearRegion(const Entity& ground, glm::vec2 low, glm::vec2 high);
  /**
   * The height of a surface at a world XY point, pressed in as it is.
   * @param ground the surface's entity
   * @param point the point
   * @return its height; nothing off it, or before its mesh has loaded
   */
  std::optional<float> heightAt(const Entity& ground, glm::vec2 point) const;
  /**
   * Gives a surface a map saved with save().
   * @param ground the surface's entity
   * @param bytes the saved map
   * @return whether it was a map
   */
  bool load(const Entity& ground, std::span<const uint8_t> bytes);
  /**
   * A surface's map, to read or change directly; made for any valid entity the
   * first time it's asked for, so a game can load one before it's drawn.
   * @param ground the surface's entity
   * @return its map; null for an entity that isn't valid
   */
  DeformationMap* map(const Entity& ground);
  /**
   * How far a surface is pressed in (negative) or pushed up at a world XY
   * point.
   * @param ground the surface's entity
   * @param point the point
   * @return metres; 0 where it has no map
   */
  float offsetAt(const Entity& ground, glm::vec2 point) const;
  /**
   * Weathers a surface's tracks (DeformationMap::relax()).
   * @param ground the surface's entity
   * @param smooth how much they're smoothed
   * @param fade how much they fade back to flat
   */
  void relax(const Entity& ground, float smooth, float fade);
  /**
   * Weathers some of a surface's tiles (DeformationMap::relax()).
   * @param ground the surface's entity
   * @param tiles the tiles
   * @param corners each tile's corners' weathering
   */
  void relax(const Entity& ground,
             std::span<const glm::ivec2> tiles,
             std::span<const glm::vec4> corners);
  /**
   * A surface's map packed small, to save.
   * @param ground the surface's entity
   * @return the packed map (an empty map's where it has none)
   */
  std::vector<uint8_t> save(const Entity& ground) const;
  /**
   * Has a surface tell of each deformer's contact with it as it's pressed.
   * @param ground the surface's entity
   * @param contacts what's told (empty: nothing)
   */
  void setContacts(const Entity& ground, DeformerContacts contacts);
  /**
   * How soft a surface is everywhere.
   * @param ground the surface's entity
   * @param softness 0 (hard) to 1 (the softest)
   */
  void setSoftness(const Entity& ground, float softness);
  /**
   * How soft a surface is at each point, asked where a deformer presses (at
   * the corners of blocks of 4 x 4 texels, blended between).
   * @param ground the surface's entity
   * @param softness the softness at a world XY point, 0 to 1
   */
  void setSoftness(const Entity& ground, SurfaceSoftness softness);
  /**
   * Presses a shape into a surface (DeformationMap::stamp()).
   * @param ground the surface's entity
   * @param center where (world XY)
   * @param heading its heading (radians from the world's +x)
   * @param size its size along its heading and across it
   * @param depth how deep
   * @param shape an image asset whose red is the imprint (1 deepest); empty:
   *        a rounded oval
   */
  void stamp(const Entity& ground,
             glm::vec2 center,
             float heading,
             glm::vec2 size,
             float depth,
             const std::string& shape);

protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // How far a mesh moved between two placings: its origin over the ground and
  // up or down, and the most any point `radius` from its origin moved by its
  // turning (a wheel's rim as it rolls).
  struct Moved
  {
    float along = 0.0f;
    float rise = 0.0f;
    float turned = 0.0f;
  };

  // A corner of a block of texels under a press: whether it's been looked up,
  // whether it's on the surface, which of its triangles, and its softness.
  struct Corner
  {
    bool asked = false;
    bool on = false;
    float softness = 0.0f;
    uint32_t triangle = 0;
  };

  // What a deformer's mesh pressed into a surface along the way it went: how
  // much (DeformationMap::press()'s), its deepest target below the surface,
  // and the softness summed over the texels it went over.
  struct Pressed
  {
    float lowest = 0.0f;
    float pressed = 0.0f;
    float softness = 0.0f;
    int texels = 0;
  };

  // A mesh a deformer presses with, and the entity its deformer's on.
  struct Pressing
  {
    Entity mesh;
    Entity owner;
  };

  // A deformer mesh made ready to find its underside, and what from (made
  // again if that changes).
  struct Ready
  {
    std::size_t corners = 0;
    const uint32_t* indices = nullptr;
    std::unique_ptr<const UndersideMesh> mesh;
    const glm::vec3* positions = nullptr;
    std::size_t vertices = 0;
  };

  // A corner of groundUnder()'s blocks (x, y of `across` a row), looked up
  // the first time it's asked for.
  const Corner& cornerAt(const DeformableSurfaceComponent& surface,
                         const Underside& bottom,
                         int x,
                         int y,
                         int across);
  // Presses each deformer mesh that's gone its stride since it last pressed
  // into the surfaces it's over; `seconds` the step's game time.
  void deform(float seconds);
  // m_footprint: `piece` (from `from`) pressed down to its sink below it,
  // over the ground under `over` (groundUnder()), `forward` the deformer's
  // heading, with its tread; its texels' softness added to `pressed`. Its
  // deepest target.
  float footprintOf(const DeformableSurfaceComponent& surface,
                    const Underside& piece,
                    glm::ivec2 from,
                    const Underside& over,
                    const DeformerComponent& deformer,
                    glm::vec2 forward,
                    const TextureData* tread,
                    Pressed& pressed);
  // groundUnder() for one block's texels (`first` to `last`), from its four
  // corners.
  void groundInBlock(const DeformableSurfaceComponent& surface,
                     const Underside& bottom,
                     glm::ivec2 first,
                     glm::ivec2 last,
                     const Corner* const (&corners)[4]);
  // The surface's height and softness under each texel of `bottom`
  // (m_groundHeight, NaN off it; m_groundSoftness).
  void groundUnder(const DeformableSurfaceComponent& surface,
                   const Underside& bottom);
  // Lays a surface's mesh (its renderer's) as placed, to press into and ask
  // the height of, when it's loaded and has changed or moved.
  void laySurface(const Entity& entity,
                  MeshHandle mesh,
                  DeformableSurfaceComponent& surface);
  // The height a deformer mesh (its world bounds `world`) is looked at
  // below over a surface: just above the ground under it, or above its
  // lowest point where it's rolled down into it; none off the surface.
  std::optional<float> lookedAtBelow(const GroundSurface& lay,
                                     const Entity& mesh,
                                     MeshHandle handle,
                                     const glm::mat4& model,
                                     const Aabb& world,
                                     bool rolled);
  // Which entities are deformable surfaces now (drawn with a deformable
  // terrain material): those get their component, and are laid.
  void lookForSurfaces();
  // Copies of `here` moved back by each of `shifts` (texels), as one: the
  // lowest of them over each texel.
  static void lowestOf(const Underside& here,
                       std::span<const glm::ivec2> shifts,
                       Underside& out);
  // How low a deformer mesh reaches as placed (world Z): its lowest point
  // (a turning wheel's tyre's, wherever it's turned to; its bounds' corners
  // swing up to 1.4 x its radius below its axle), or `bound` where that
  // isn't known (posed by an animator).
  float lowestPointOf(const Entity& mesh,
                      MeshHandle handle,
                      const glm::mat4& model,
                      float bound);
  // The meshes the deformers press with (m_pressing), in id order.
  void meshesToPress();
  // How far a mesh moved from `was` to `now`, `radius` its reach from its
  // origin.
  static Moved
  movedFrom(const glm::mat4& was, const glm::mat4& now, float radius);
  // The places along `motion` a mesh is pressed at, as shifts back from
  // where it is (texels): m_shifts.
  void placesAlong(glm::vec2 motion,
                   bool rolled,
                   float stride,
                   float farthest,
                   float texel);
  // Presses m_bottom into a surface at each of m_shifts, `over` all it goes
  // over (with the ground under it found).
  Pressed pressAlong(DeformableSurfaceComponent& surface,
                     const Underside& over,
                     const DeformerComponent& deformer,
                     const glm::mat4& model,
                     glm::vec2 motion,
                     bool rolled,
                     const TextureData* tread);
  // Presses a deformer's mesh into the surfaces it's over once it's gone its
  // stride since it last pressed (each the first time); `farthest` the
  // farthest it's pressed along.
  void pressIfMoved(const Pressing& pressing, float farthest);
  // The meshes below `entity` pressed with `owner`'s deformer (those with no
  // deformer of their own, nor one between), onto m_pressing.
  void pressingBelow(const Entity& entity, const Entity& owner);
  // Presses `mesh` (its renderer's `handle`) into the surfaces it's over.
  void pressMesh(const Entity& mesh,
                 MeshHandle handle,
                 const glm::mat4& model,
                 const Entity& owner,
                 const DeformerComponent& deformer,
                 glm::vec2 motion,
                 bool rolled,
                 float stride,
                 float farthest);
  // A mesh made ready for undersideOf() (again if it's changed).
  const UndersideMesh& readyMesh(MeshHandle handle);
  // Rolling rather than sliding: gone a way, and turned about as far as it
  // went (a wheel, a disc), so what's under it stays where it is as it goes.
  static bool rolling(const Moved& moved, float texel);
  // An entity's surface, made the first time it's asked for; null for an
  // entity that isn't valid.
  DeformableSurfaceComponent* surfaceOf(const Entity& ground);
  // A deformer mesh's underside as placed, into m_bottom.
  void undersideOf(const Entity& mesh,
                   MeshHandle handle,
                   const glm::mat4& model,
                   float below,
                   float texel);

  AssetStore& m_assets;
  // Scratch: a press's underside, all of it along the way it went, a press's
  // share of that, the places along it (texels back), the footprint, the
  // corners of its blocks, and the ground's height and softness under it.
  Underside m_bottom;
  std::vector<Corner> m_corners;
  Footprint m_footprint;
  // Scratch: surfaces found that have no component yet.
  std::vector<Entity> m_found;
  std::vector<float> m_groundHeight;
  std::vector<float> m_groundSoftness;
  // The frame the surfaces were last looked for in.
  std::optional<uint64_t> m_lookedIn;
  MeshLibrary& m_meshes;
  // The SFS_DEFORMATION_NO_PRESS measuring switch: nothing pressed.
  bool m_noPress = false;
  Underside m_piece;
  // Scratch: the meshes the deformers press with this step.
  std::vector<Pressing> m_pressing;
  // Each deformer mesh made ready to find its underside, by its mesh's id.
  std::unordered_map<uint32_t, Ready> m_ready;
  std::vector<glm::ivec2> m_shifts;
  // Whether a step has run: a step presses where the deformers went in the
  // one before it.
  bool m_stepped = false;
  Underside m_swept;
};

} // namespace sfs
