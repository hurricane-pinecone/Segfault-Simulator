#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

// What owns event handles and handlers: a system, a service or a game
// object.
namespace sfs
{
class Events;
}

namespace sfs::detail
{

class EventQueueBase;
struct EventQueueLink;

struct EventHost;
class EventUser;

/** A consumer an owner made: its queue's link and its slot there. */
struct ConsumerRef
{
  /** Its queue's link (null once the queue is gone). */
  std::shared_ptr<EventQueueLink> link;
  /** Its slot on the queue. */
  uint32_t slot = 0;
  /** The slot's generation when the owner took it (EventOwner::add()). */
  uint32_t generation = 0;
  /**
   * Whether the owner holds the slot itself (a handler registered with
   * Events::on<E>() and its siblings), so it frees the slot as it goes.
   */
  bool held = false;
};

/**
 * A handler the owner runs in its slot with its consumer's span, when that
 * has something new: one registered with Events::on<E>() and its siblings,
 * or a requester's response handler.
 */
struct EventHandler
{
  /** The consumer's queue link. */
  std::shared_ptr<EventQueueLink> link;
  /** The consumer's slot. */
  uint32_t slot = 0;
  /** Runs the handler over the slot's span of the queue. */
  std::function<void(EventQueueBase&, uint32_t)> run;
  /** The slot's generation when it was given (EventOwner::addHandler()). */
  uint32_t generation = 0;
};

/**
 * What an owner of event handles and handlers keeps for them (a system, a
 * service, a game object): its update stamp, so each of its updates is one
 * span for all its consumers; whether it's in one; its consumers, which are
 * what wakes it; and their handlers, which its host runs in its slot
 * (dispatch()). Its handles point at it through their slots, so it outlives
 * them: they're its members. The slots of the handlers registered with
 * Events::on<E>() and its siblings are its own, freed as it goes.
 */
struct EventOwner
{
  EventOwner() = default;
  /**
   * An owner part of `user`, whose member functions its handles' handlers
   * may be.
   * @param user the system, service or game object it's part of
   */
  explicit EventOwner(EventUser* user) : user(user) {}
  EventOwner(const EventOwner&) = delete;
  /**
   * Frees the slots it holds, and lets go of its handles' slots, so a
   * handle that outlives it (moved into longer-lived storage) finds no owner
   * to tell when it goes.
   */
  ~EventOwner();
  EventOwner& operator=(const EventOwner&) = delete;
  /**
   * Adds a consumer it made.
   * @param link the consumer's queue link
   * @param slot its slot
   */
  void add(const std::shared_ptr<EventQueueLink>& link, uint32_t slot);
  /**
   * Adds a handler, unless dispatch() is running (logged once, refused: it
   * would move the handler being run).
   * @param handler the handler
   */
  void addHandler(EventHandler handler);
  /**
   * Starts an update: a new span for every consumer, and `updating` set.
   */
  void begin();
  /**
   * Logs, once, a consuming call outside an update (builds without NDEBUG).
   * @param type the event type's name
   * @param who the consumer's name
   */
  void consumedOutside(std::string_view type, std::string_view who);
  /**
   * Runs each handler whose consumer has something new, in the order given,
   * with the update's span. Called by the host between begin() and the
   * owner's update.
   */
  void dispatch();
  /** Ends it: a call between updates gets a span of its own. */
  void end();
  /**
   * Notes that one of its consumers went, its slot freed already: from then
   * on its entry and handlers are skipped, and the gone ones are cleared out
   * once they're half of `consumers` (after dispatch(), if it's running), so
   * letting go of many consumers costs each the same.
   */
  void forget();
  /**
   * Whether any of its consumers' queues holds events past the consumer's
   * place: what a host can check before running an owner that only
   * consumes.
   * @return whether it has unconsumed events
   */
  bool hasUnconsumed() const;
  /**
   * Adds a slot it holds itself, with its handler: a handler registered with
   * Events::on<E>() and its siblings, freed as the owner goes.
   * @param link the slot's queue link
   * @param slot the slot
   * @param run the handler's body
   */
  void hold(const std::shared_ptr<EventQueueLink>& link,
            uint32_t slot,
            std::function<void(EventQueueBase&, uint32_t)> run);

  /** Goes up as each update begins and ends. */
  uint32_t stamp = 0;
  /** Whether an update (its handlers' dispatch included) is running. */
  bool updating = false;
  /**
   * Whether its set-up is running (a system's or a service's create(), an
   * object's onCreate): the only time it may make handles and register
   * handlers.
   */
  bool settingUp = false;
  /** Whether the owner was disabled since its last update. */
  bool wasDisabled = false;
  /** Whether a consuming call outside an update was logged. */
  bool warnedOutside = false;
  /** Whether dispatch() is running its handlers. */
  bool dispatching = false;
  /** Whether a handler given during dispatch() was logged. */
  bool warnedLateHandler = false;
  /**
   * How many of its consumers went since `consumers` and `handlers` were
   * last cleared of them.
   */
  uint32_t forgotten = 0;
  /**
   * The consumers it made, in the order made: those gone since (their slot
   * freed or given to another) are skipped until they're cleared out.
   */
  std::vector<ConsumerRef> consumers;
  /** Their handlers, in the order given, kept as `consumers` is. */
  std::vector<EventHandler> handlers;
  /**
   * The system, service or game object it's part of, which handlers given as
   * member functions are called on (null: none).
   */
  EventUser* user = nullptr;
};

/**
 * What owns event handles and handlers: a system or a service (through
 * EventVerbs) or a game object. It carries its EventOwner, which its host
 * runs and the engine reaches through EventHost; a handler given as a member
 * function is called on it.
 */
class EventUser
{
public:
  EventUser() = default;
  EventUser(const EventUser&) = delete;
  // Defined out of line, so its vtable and type info live once, in the
  // engine, rather than in every module.
  virtual ~EventUser();
  EventUser& operator=(const EventUser&) = delete;

private:
  friend struct EventHost;
  friend class sfs::Events;

  EventOwner m_eventOwner{this};
};

} // namespace sfs::detail
