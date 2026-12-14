#pragma once

#include "engine/core/animation/animationName.h"

namespace sfs
{

/**
 * News from AnimationSystem that an animator's clip passed one of its
 * markers (a foot landing, a swing connecting: see ClipMarker), sent with
 * the animator's entity during the system's update. It comes on game time,
 * whether or not the animator is on screen, once each time the marker is
 * passed: not on a seek, nor while its time is held, nor from a clip fading
 * out or one counting less in a blend space. Consumers read it with `read()`
 * (every one, in order):
 *
 *   constexpr sfs::AnimationName HIT = sfs::animationName("hit");
 *   for (const auto& [rig, marker] : m_markers.read())
 *     if (marker.marker == HIT) ...
 */
struct [[sfs::event_entity_news]] AnimationMarkerEvent
{
  /** The marker passed, by its name's hash (compare with animationName()). */
  AnimationName marker;
};

} // namespace sfs
