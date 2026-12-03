#pragma once

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "registry.h"

namespace sfs
{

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
EntityView Entity::target() const
{
  return registry ? EntityView(registry->target<R>(*this)) : EntityView();
}

template <typename R>
bool Entity::hasRelation(const EntityView& target) const
{
  return target.isValid() && this->target<R>() == target;
}

template <typename R>
bool EntityView::hasRelation(const EntityView& target) const
{
  return m_entity.hasRelation<R>(target);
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
