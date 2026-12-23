#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/markPresser.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/underside.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sfs
{

class AssetStore;
class GroundSurface;
class MeshLibrary;
class Registry;
struct Aabb;
struct DeformerPress;
struct GroundComponent;
struct WheelComponent;

/**
 * Finds what a scene's deformers (DeformerComponent) have pressed into its
 * grounds since it last looked, as MarkPress steps for a worker: each of their
 * meshes that's gone its stride, all it takes to press it copied. One with
 * MOST_WAITING presses still waiting for the worker isn't pressed again till
 * they've gone, and then along all the way it went meanwhile, so however far
 * behind the worker falls there's never more than that to catch up on.
 */
class MarkGatherer
{
public:
  /** A ground that takes marks. */
  struct Ground
  {
    /** Its cells, for how soft it is; null: as soft as can be. */
    const GroundComponent* cells = nullptr;
    /** Its entity. */
    Entity entity;
    /** Where its presses go. */
    std::vector<MarkStep>* steps = nullptr;
    /** Its own surface. */
    const GroundSurface* surface = nullptr;
    /** Which job `steps` is for: one more each time a worker takes them. */
    uint64_t taken = 0;
  };

  /**
   * Looks at every deformer.
   * @param registry the scene's registry
   * @param meshes the meshes it draws
   * @param assets its images, for treads; null: no treads
   * @param grounds the grounds that take marks
   * @param now the game time (seconds)
   */
  void gather(Registry& registry,
              MeshLibrary& meshes,
              AssetStore* assets,
              std::span<const Ground> grounds,
              double now);

  /** The most presses of a mesh waiting for a worker. */
  static constexpr uint32_t MOST_WAITING = 4;

private:
  // A mesh and the entity whose DeformerComponent it presses by.
  struct Pressing
  {
    Entity mesh;
    Entity owner;
  };

  // A mesh made ready to press, and what it was made from.
  struct Ready
  {
    std::size_t corners = 0;
    const uint32_t* indices = nullptr;
    std::shared_ptr<const UndersideMesh> mesh;
    const glm::vec3* positions = nullptr;
    std::size_t vertices = 0;
  };

  // A mesh as it's looked at.
  struct Seen
  {
    MeshHandle handle;
    const Entity& mesh;
    glm::mat4 model{1.0f};
    const Entity& owner;
  };

  // How far it's looked at below, over a ground: none when it's nowhere near.
  std::optional<float> below(const GroundSurface& surface,
                             const Seen& seen,
                             const Aabb& world,
                             bool rolled);
  // Below `mesh`, those of its children that press by `owner`.
  void childrenOf(const Entity& mesh, const Entity& owner);
  // A press's settings from its deformer, and its wheel's rest.
  void describe(const Seen& seen, MarkPress& press) const;
  void look(const Pressing& pressing, std::span<const Ground> grounds);
  float lowestOf(const Seen& seen, float bound);
  // A press added to each ground it's over; whether there was one.
  bool pressed(const Seen& seen,
               const MarkPress& press,
               std::span<const Ground> grounds);
  std::shared_ptr<const UndersideMesh> readyMesh(MeshHandle handle);
  // How soft a ground is round a press.
  static SoftnessPatch
  softnessOver(const GroundComponent& cells, glm::vec2 low, glm::vec2 high);
  // The loaded wheel a mesh is, or is a part of, up to its deformer.
  static const WheelComponent* wheelOf(const Seen& seen);

  AssetStore* m_assets = nullptr;
  MeshLibrary* m_meshes = nullptr;
  double m_now = 0.0;
  std::vector<Pressing> m_pressing;
  std::unordered_map<uint32_t, Ready> m_ready;
};

} // namespace sfs
