#pragma once

// Entity, ready to use: its class, its read-only view (EntityView), and the
// definitions of their member templates (getComponent<T>() and the rest),
// which need the Registry.
// IWYU pragma: begin_exports
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/registry.h"
// IWYU pragma: end_exports
