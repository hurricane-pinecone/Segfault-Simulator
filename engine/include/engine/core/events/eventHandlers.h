#pragma once

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/events/eventConsumer.h"
#include "engine/core/events/eventOwner.h"
#include "engine/core/events/eventQueue.h"
#include "engine/core/events/eventRows.h"
#include "engine/core/events/eventRules.h"
#include "engine/core/events/events.h"
#include "engine/core/events/keyed.h"

#include <concepts>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>

// The handlers an owner registers with Events::on<E>() and its siblings
// (docs/core/events).
namespace sfs
{

namespace detail
{

/**
 * Logs, once per event type, a handler registered outside its owner's set-up
 * (a system's or service's create(), an object's onCreate), which is
 * refused.
 * @param type the event type's name
 * @param owner the owner's type
 */
void handlerOutsideSetUp(std::string_view type, const std::type_info& owner);

/**
 * Logs a handler its owner already registered for the event type, which is
 * refused so it never runs twice.
 * @param type the event type's name
 * @param owner the owner's type
 */
void handlerTwice(std::string_view type, const std::type_info& owner);

/** What a registered handler is given. */
enum class HandlerKind : uint8_t
{
  /** Each new event, unpacked (on()). */
  Each,
  /** The update's new events at once (onRange()). */
  Range,
  /** Each key's newest current event among the new ones (onLatest()). */
  Latest,
  /** The update's newest current events per key at once (onLatestRange()). */
  LatestRange,
};

// Calls a per-event handler with a row, unpacked: (event), (entity, event)
// or (entity, request, responder).
template <typename TEvent, typename TFunction, typename TRow>
void callWithRow(TFunction& function, TRow&& row)
{
  if constexpr (kRequest<TEvent>)
    function(row.entity, row.request, row.responder);
  else if constexpr (kKeyed<TEvent>)
    function(row.entity, row.event);
  else
    function(row);
}

// Whether a per-event handler takes a TEvent row, unpacked.
template <typename TEvent, typename TFunction>
concept RowHandler =
    (kRequest<TEvent> && std::invocable<TFunction&,
                                        const Entity&,
                                        const TEvent&,
                                        Responder<TEvent>&>) ||
    (!kRequest<TEvent> && kKeyed<TEvent> &&
     std::invocable<TFunction&, const Entity&, const TEvent&>) ||
    (!kKeyed<TEvent> && std::invocable<TFunction&, const TEvent&>);

/**
 * Whether a callable may be a registered handler: a function (a static member
 * function, or a free one), or, as near as C++20 can tell, a lambda that
 * captures nothing but `this`. Captures can't be listed, so it takes a
 * closure that is empty or one pointer in size and trivially copyable: one
 * holding a string, a container or more than one capture is refused, but a
 * lone pointer-sized capture other than `this` can't be told from it.
 */
template <typename TFunction>
concept OnlyThisCaptured =
    (std::is_pointer_v<TFunction> &&
     std::is_function_v<std::remove_pointer_t<TFunction>>) ||
    (std::is_class_v<TFunction> && std::is_trivially_copyable_v<TFunction> &&
     (std::is_empty_v<TFunction> || sizeof(TFunction) == sizeof(void*)));

/**
 * A registered handler's body, run by its owner over its slot's span. A
 * named type, so a registration of the same handler can be found among the
 * owner's (holdsHandler()).
 */
template <typename TEvent, HandlerKind kKind, typename TFunction>
struct HandlerRun
{
  /**
   * Runs the handler over the slot's span: per row, or once with them all
   * when there are some.
   * @param base the event type's queue
   * @param slot the handler's slot there
   */
  void operator()(EventQueueBase& base, uint32_t slot)
  {
    constexpr bool LATEST =
        kKind == HandlerKind::Latest || kKind == HandlerKind::LatestRange;
    auto& queue = static_cast<EventQueue<TEvent>&>(base);

    if constexpr (kKind == HandlerKind::Each || kKind == HandlerKind::Latest)
    {
      for (auto&& row : spanRange<TEvent, LATEST>(queue, slot))
        callWithRow<TEvent>(fn, row);
    }
    else
    {
      auto events = spanRange<TEvent, LATEST>(queue, slot);

      if (!events.empty())
        fn(events);
    }
  }

  /**
   * The handler: a lambda, a function, or a member function bound to its
   * owner.
   */
  TFunction fn;
};

/**
 * Checks a handler's signature against its kind as it compiles, each with
 * the message that names what it takes.
 * @return whether it fits
 */
template <typename TEvent, HandlerKind kKind, typename TFunction>
constexpr bool checkHandler()
{
  if constexpr (kKind == HandlerKind::Each)
  {
    static_assert(RowHandler<TEvent, TFunction>,
                  "on<E>() takes fn(const E&), fn(const Entity&, const E&) "
                  "for entity news, or fn(const Entity&, const R&, "
                  "const Responder<R>&) for a request");
    return RowHandler<TEvent, TFunction>;
  }
  else if constexpr (kKind == HandlerKind::Range)
  {
    static_assert(std::invocable<TFunction&, EventRange<TEvent>>,
                  "onRange<E>() takes fn(sfs::EventRange<E>)");
    return std::invocable<TFunction&, EventRange<TEvent>>;
  }
  else if constexpr (kKind == HandlerKind::Latest)
  {
    static_assert(kOwnChannel<TEvent>,
                  "onLatest<E>() takes [[sfs::event_entity_news]] or a "
                  "request");
    static_assert(RowHandler<TEvent, TFunction>,
                  "onLatest<E>() takes fn(const Entity&, const E&), or "
                  "fn(const Entity&, const R&, const Responder<R>&) for a "
                  "request");
    return kOwnChannel<TEvent> && RowHandler<TEvent, TFunction>;
  }
  else
  {
    static_assert(kOwnChannel<TEvent>,
                  "onLatestRange<E>() takes [[sfs::event_entity_news]] or a "
                  "request");
    static_assert(std::invocable<TFunction&, LatestEventRange<TEvent>>,
                  "onLatestRange<E>() takes fn(sfs::LatestEventRange<E>)");
    return kOwnChannel<TEvent> &&
           std::invocable<TFunction&, LatestEventRange<TEvent>>;
  }
}

/**
 * A member function handler, bound to its owner as it's registered: it must
 * be a member function of the owner's class or one of its bases, checked as
 * it compiles.
 * @param owner the owner
 * @param member the member function
 * @return the handler
 */
template <typename TOwner, typename TClass, typename TMember>
MemberHandler<TClass, TMember> heldHandler(TOwner* owner,
                                           TMember TClass::*member)
{
  static_assert(std::derived_from<TOwner, TClass>,
                "A handler given to on<E>() as a member function must be a "
                "member of the owner it's registered with");
  return {owner, member};
}

/**
 * A lambda or function handler, as it's registered: a lambda may capture
 * nothing but `this` (OnlyThisCaptured), checked as it compiles.
 * @param owner the owner
 * @param fn the lambda or function
 * @return the handler
 */
template <typename TOwner, typename TFunction>
  requires(!std::is_member_pointer_v<TFunction>)
TFunction heldHandler([[maybe_unused]] TOwner* owner, TFunction fn)
{
  static_assert(OnlyThisCaptured<TFunction>,
                "A handler given to on<E>() is a member function of its "
                "owner, a function, or a lambda that captures nothing but "
                "`this`");
  return fn;
}

/**
 * Whether two registrations of one handler type are the same handler: the
 * same member function or function, or the same lambda (its type is its
 * own).
 * @return whether they are
 */
template <typename TFunction>
constexpr bool sameHandler([[maybe_unused]] const TFunction& a,
                           [[maybe_unused]] const TFunction& b)
{
  if constexpr (std::is_pointer_v<TFunction>)
    return a == b;
  else
    return true;
}

/** @copydoc sameHandler(const TFunction&, const TFunction&) */
template <typename TClass, typename TMember>
bool sameHandler(const MemberHandler<TClass, TMember>& a,
                 const MemberHandler<TClass, TMember>& b)
{
  return a.member == b.member;
}

// Whether a handler of the owner's runs `fn` for TEvent as kKind.
template <typename TEvent, HandlerKind kKind, typename TFunction>
bool heldAs(const EventHandler& handler, const TFunction& fn)
{
  const auto* run =
      handler.run.template target<HandlerRun<TEvent, kKind, TFunction>>();
  return run && sameHandler(run->fn, fn);
}

/**
 * Whether the owner already registered `fn` for TEvent, as any kind.
 * @param owner the owner
 * @param fn the handler
 * @return whether it did
 */
template <typename TEvent, typename TFunction>
bool holdsHandler(const EventOwner& owner, const TFunction& fn)
{
  for (const EventHandler& handler : owner.handlers)
    if (heldAs<TEvent, HandlerKind::Each>(handler, fn) ||
        heldAs<TEvent, HandlerKind::Range>(handler, fn) ||
        heldAs<TEvent, HandlerKind::Latest>(handler, fn) ||
        heldAs<TEvent, HandlerKind::LatestRange>(handler, fn))
      return true;

  return false;
}

} // namespace detail

template <typename TEvent, typename TOwner, typename THandler>
void Events::on(TOwner* owner, THandler handler)
{
  hold<TEvent, detail::HandlerKind::Each>(owner, std::move(handler));
}

template <typename TEvent, typename TOwner, typename THandler>
void Events::onLatest(TOwner* owner, THandler handler)
{
  hold<TEvent, detail::HandlerKind::Latest>(owner, std::move(handler));
}

template <typename TEvent, typename TOwner, typename THandler>
void Events::onLatestRange(TOwner* owner, THandler handler)
{
  hold<TEvent, detail::HandlerKind::LatestRange>(owner, std::move(handler));
}

template <typename TEvent, typename TOwner, typename THandler>
void Events::onRange(TOwner* owner, THandler handler)
{
  hold<TEvent, detail::HandlerKind::Range>(owner, std::move(handler));
}

template <typename TEvent,
          detail::HandlerKind kKind,
          typename TOwner,
          typename THandler>
void Events::hold(TOwner* owner, THandler handler)
{
  static_assert(detail::checkEvent<TEvent>());
  static_assert(EventHandlerOwner<TOwner>,
                "on<E>() and its siblings take their owner's `this`: a "
                "System, Service or GameObject");

  if constexpr (EventHandlerOwner<TOwner>)
  {
    using Function =
        decltype(detail::heldHandler(owner, std::declval<THandler>()));

    if constexpr (detail::checkHandler<TEvent, kKind, Function>())
    {
      if (!onOwnerThread()) [[unlikely]]
      {
        refuseOffThread<TEvent>("on");
        return;
      }

      if (!owner) [[unlikely]]
        return;

      detail::EventUser& user = *owner;
      detail::EventOwner& held = user.m_eventOwner;
      detail::EventQueue<TEvent>& queue = this->queue<TEvent>();

      if (!held.settingUp) [[unlikely]]
      {
        detail::handlerOutsideSetUp(queue.name(), typeid(user));
        return;
      }

      Function fn = detail::heldHandler(owner, std::move(handler));

      if (detail::holdsHandler<TEvent>(held, fn)) [[unlikely]]
      {
        detail::handlerTwice(queue.name(), typeid(user));
        return;
      }

      const uint32_t slot = queue.addConsumer(&held, &typeid(user));
      held.hold(queue.link(),
                slot,
                detail::HandlerRun<TEvent, kKind, Function>{std::move(fn)});
    }
  }
}

} // namespace sfs
