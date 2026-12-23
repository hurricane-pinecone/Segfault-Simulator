#pragma once

#include "engine/core/components/groundComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/ground/groundGrid.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <optional>
#include <span>
#include <vector>

namespace sfs
{

struct GroundMaterial;

/**
 * Keeps the scene's ground (GroundComponent): makes each one's cells to cover
 * its terrain's mesh once that has loaded, and answers and presses for the
 * `ground()` facility and the wheels. It runs before the systems that press.
 */
class GroundSystem : public System
{
public:
  /** One ground under a point, with its materials read. */
  struct Under
  {
    /** The ground's entity. */
    Entity entity;
    /** Its cells. */
    GroundGrid* grid = nullptr;
    /** What its cells' materials are, in its list's order. */
    std::span<const GroundMaterial* const> materials;
  };

  /**
   * The ground whose cells a point is over.
   * @param point the point (world XY)
   * @return it, valid until the next update; none where there's no ground
   */
  std::optional<Under> at(glm::vec2 point);

  /**
   * The furthest anything can sink into the scene's ground.
   * @return its softest material's maxSink (metres); 0 without ground
   */
  float mostSink();

  /**
   * Presses the ground under a patch once and sends the news of it
   * (GroundPressedEvent); nothing where there's no ground.
   * @param patch the patch
   * @param pressure its pressure on the ground (kPa)
   * @param by what presses it (may be none)
   */
  void press(const GroundPatch& patch, float pressure, const Entity& by);

protected:
  void create() override;
  void update(double deltaTime) override;

private:
  using Entities = Query<GroundComponent, With<TransformComponent>>;

  // A ground as last read: its materials are m_materials from `first`.
  struct Read
  {
    Entity entity;
    GroundGrid* grid = nullptr;
    std::size_t first = 0;
    std::size_t count = 0;
  };

  // Makes a ground's cells to cover its mesh, once that has loaded.
  void makeCells(const Entity& entity, GroundComponent& ground) const;
  // Reads each ground's cells and materials for this step.
  void read();

  std::vector<Read> m_grounds;
  std::vector<const GroundMaterial*> m_materials;
};

} // namespace sfs
