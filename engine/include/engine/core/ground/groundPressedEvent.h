#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ground/groundGrid.h"

namespace sfs
{

/**
 * Ground (GroundComponent) was pressed: a stretch a wheel has just left, sent
 * by WheelSystem, or a press asked for with `ground().press()`. The cells
 * under it are already rutted and packed.
 */
struct [[sfs::event_news]] GroundPressedEvent
{
  /** What pressed it: the wheel, or what `press()` was given (may be none). */
  Entity by;
  /** The ground pressed: for a wheel, the stretch along the way it went. */
  GroundPatch patch;
  /** The pressure on it (kPa). */
  float pressure = 0.0f;
};

} // namespace sfs
