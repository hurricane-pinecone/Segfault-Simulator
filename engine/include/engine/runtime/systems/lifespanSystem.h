#pragma once

#include "engine/core/ecs/system.h"

namespace sfs
{

class Scene;

/**
 * Counts down every LifespanComponent as the scene plays, once a frame on
 * game time (slowed or sped up with the game, and stopped while it's
 * paused), and destroys each entity
 * whose time has run out, with everything below it, at the scene's next flush.
 *
 * Every scene has one once it plays (startScripts() adds it, before the
 * game's systems), so an edited scene's entities are never destroyed. A test
 * scene that doesn't play adds its own. Memory: none of its own; it walks its
 * entities once an update, a subtraction each.
 */
class LifespanSystem : public System
{
public:
  /** @param scene the scene whose entities it destroys */
  explicit LifespanSystem(Scene& scene);

protected:
  void create() override;
  void update(double deltaTime) override;

private:
  Scene& m_scene;
};

} // namespace sfs
