#pragma once

#include "engine/core/ecs/system.h"

// Sends a spark each update and counts them with a handler.
class SparkSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  int m_count = 0;
};
