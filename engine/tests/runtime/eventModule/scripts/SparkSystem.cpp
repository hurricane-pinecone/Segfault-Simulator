#include "SparkSystem.h"

#include "engine/core/events/events.h"

// Declared here, not in the header: the module's build scans its sources for
// event types too.
struct [[sfs::event_news]] SparkEvent
{
  int size = 0;
};

void SparkSystem::create()
{
  events().on<SparkEvent>(
      this, [this](const SparkEvent& spark) { m_count += spark.size; });
}

void SparkSystem::update(double) { send(SparkEvent{1}); }
