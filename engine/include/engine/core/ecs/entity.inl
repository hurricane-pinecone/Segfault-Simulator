#pragma once

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/relationRange.h"

#include <source_location>

namespace sfs
{

namespace detail
{
inline Entity EntityAccess::entityAt(Registry& registry, Entity::EntityId id)
{
  return registry.getEntity(id);
}
} // namespace detail

inline bool Entity::isValid() const
{
  return registry && registry->isValid(*this);
}

template <typename TComponent, typename... TArgs>
const Entity& Entity::addComponent(TArgs&&... args) const
{
  if (!registry)
    Registry::refuseAdd(
        *this, "addComponent", detail::componentTypeKey<TComponent>());
  else
    registry->add<TComponent>(
        "addComponent", *this, std::forward<TArgs>(args)...);

  return *this;
}

template <typename TComponent, typename... TArgs>
const Entity& Entity::addTag(TArgs&&... args) const
{
  if (!registry)
    Registry::refuseAdd(
        *this, "addTag", detail::componentTypeKey<TComponent>());
  else
    registry->add<TComponent>("addTag", *this, std::forward<TArgs>(args)...);

  return *this;
}

template <typename R, typename... TArgs>
bool Entity::addRelation(const EntityView& target, TArgs&&... args) const
{
  if (!registry)
  {
    Registry::refuseAdd(*this, "addRelation", detail::componentTypeKey<R>());
    return false;
  }

  return registry->addRelation<R>(*this, target, std::forward<TArgs>(args)...);
}

template <typename TComponent>
void Entity::removeComponent() const
{
  if (registry)
    registry->removeComponent<TComponent>(*this);
};

template <typename R>
void Entity::removeRelation() const
{
  if (registry)
    registry->removeRelation<R>(*this);
}

template <typename R>
EntityView Entity::relation(std::source_location where) const
{
  return registry ? EntityView(registry->relationEnd<R>(
                        *this, Registry::RelationRead::Other, where))
                  : EntityView();
}

template <typename R>
RelationRange Entity::relations() const
{
  return registry ? registry->relationRange<R>(*this) : RelationRange();
}

template <typename R>
EntityView Entity::source(std::source_location where) const
{
  return registry ? EntityView(registry->relationEnd<R>(
                        *this, Registry::RelationRead::Source, where))
                  : EntityView();
}

template <typename R>
EntityView Entity::target() const
{
  return registry ? EntityView(registry->relationEnd<R>(
                        *this,
                        Registry::RelationRead::Target,
                        std::source_location::current()))
                  : EntityView();
}

template <typename R>
bool Entity::hasRelation() const
{
  return registry && registry->inRelation<R>(*this);
}

template <typename R>
bool Entity::hasRelation(const EntityView& other) const
{
  return other.isValid() &&
         (target<R>() == other || other.target<R>() == EntityView(*this));
}

template <typename R>
bool EntityView::hasRelation() const
{
  return m_entity.hasRelation<R>();
}

template <typename R>
bool EntityView::hasRelation(const EntityView& other) const
{
  return m_entity.hasRelation<R>(other);
}

template <typename R>
EntityView EntityView::relation(std::source_location where) const
{
  return m_entity.relation<R>(where);
}

template <typename R>
RelationRange EntityView::relations() const
{
  return m_entity.relations<R>();
}

template <typename R>
EntityView EntityView::source(std::source_location where) const
{
  return m_entity.source<R>(where);
}

template <typename R>
EntityView EntityView::target() const
{
  return m_entity.target<R>();
}

template <typename TComponent>
bool Entity::hasComponent() const
{
  return registry && registry->hasComponent<TComponent>(*this);
};

template <typename... TTerms>
bool Entity::matches() const
{
  return isValid() &&
         registry->matches(id, detail::querySignature<TTerms...>());
}

template <typename TComponent>
TComponent* Entity::getComponent() const
{
  return registry ? registry->getComponent<TComponent>(*this) : nullptr;
}

} // namespace sfs
