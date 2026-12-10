#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// Relationships (docs/core/relationships): adding and removing on the
// source, reading either end from Entity and EntityView, the query term R at
// either end, hooks, and the cleanup a target's destruction brings.

using namespace sfs;

namespace
{

// A rider on a mount: one each way.
struct [[sfs::relationship(one_to_one)]] MountedOn
{
};

// A team member and their rank. Many members a team.
struct [[sfs::relationship]] MemberOf
{
  int rank = 0;
};

// What a turret fired goes with it.
struct [[sfs::relationship(on_delete_target = delete)]] FiredBy
{
};

struct Health
{
  int value = 0;
};

struct Captain
{
};

// Collects the errors logged while it lives.
struct ErrorLog
{
  std::vector<std::string> errors;
  Logger::SinkId sink;

  ErrorLog()
  {
    Logger::flush();
    sink = Logger::addSink(
        [this](Logger::Level level, const std::string& message)
        {
          if (level == Logger::Level::Error)
            errors.push_back(message);
        });
  }
  ~ErrorLog()
  {
    Logger::removeSink(sink);
    Logger::flush();
  }
  ErrorLog(const ErrorLog&) = delete;
  ErrorLog& operator=(const ErrorLog&) = delete;

  // Whether the last error says `part`.
  bool says(std::string_view part) const
  {
    return !errors.empty() && errors.back().find(part) != std::string::npos;
  }
};

// Records riders and mounts joining and leaving MountedOn's list (either
// end), and each rider's mount as it left. A source holds the pair's data.
class RiderSystem : public System
{
public:
  std::vector<std::string> log;
  // As each rider left: its mount (invalid when the mount was destroyed).
  std::vector<EntityView> leftFrom;

protected:
  void create() override { registerComponent<MountedOn>(); }
  void onEntityAdded(const Entity& entity) override
  {
    if (!entity.getComponent<const MountedOn>())
    {
      log.push_back("ridden+" + std::to_string(entity.getId()));
      return;
    }

    log.push_back("rider+" + std::to_string(entity.getId()) + ">" +
                  std::to_string(entity.target<MountedOn>().getId()));
  }
  void onEntityRemoved(const Entity& entity) override
  {
    if (!entity.getComponent<const MountedOn>())
    {
      log.push_back("ridden-" + std::to_string(entity.getId()));
      return;
    }

    log.push_back("rider-" + std::to_string(entity.getId()));
    leftFrom.push_back(entity.target<MountedOn>());
  }
};

// Records members (sources) leaving, with the rank they had as they left.
class MemberSystem : public System
{
public:
  std::vector<int> ranksLeaving;
  std::vector<bool> teamGone;

protected:
  void create() override { registerComponent<MemberOf>(); }
  void onEntityRemoved(const Entity& member) override
  {
    // A team leaving holds no data.
    if (const MemberOf* membership = member.getComponent<const MemberOf>())
    {
      ranksLeaving.push_back(membership->rank);
      teamGone.push_back(!member.target<MemberOf>().isValid());
    }
  }
};

// Undoes its riders' mounting as it happens (dropOnAdd), or mounts them again
// as they get off (remountTo): hooks that change what's being changed.
class UnmountSystem : public System
{
public:
  bool dropOnAdd = false;
  Entity remountTo;

protected:
  void create() override { registerComponent<MountedOn>(); }
  void onEntityAdded(const Entity& rider) override
  {
    // It changes what's being changed, on purpose: the hook rules' edge.
    if (dropOnAdd && rider.getComponent<const MountedOn>())
      // sfs-ignore-next-line(hook-mutates)
      rider.removeRelation<MountedOn>();
  }
  void onEntityRemoved(const Entity& rider) override
  {
    if (remountTo && rider.getComponent<const MountedOn>())
      // sfs-ignore-next-line(hook-mutates)
      rider.addRelation<MountedOn>(remountTo);
  }
};

// Records entities joining and leaving MountedOn at either end, with the
// other end each one reads as it joins or leaves, and lists MemberOf's
// entities at either end.
class EndsSystem : public System
{
public:
  std::vector<std::string> log;

protected:
  void create() override
  {
    registerComponent<MemberOf>();
    observe<MountedOn>(
        [this](const Entity& entity)
        {
          log.push_back("+" + std::to_string(entity.getId()) + ">" +
                        std::to_string(otherEnd(entity)));
        },
        [this](const Entity& entity)
        {
          log.push_back("-" + std::to_string(entity.getId()) + ">" +
                        std::to_string(otherEnd(entity)));
        });
  }

private:
  // The id at the other end of its MountedOn; -1 when none is valid.
  static long otherEnd(const Entity& entity)
  {
    const EntityView other = entity.relation<MountedOn>();
    return other.isValid() ? static_cast<long>(other.getId()) : -1;
  }
};

// The ids of the entities at the other end of an entity's R, in walk order.
template <typename R>
std::vector<Entity::EntityId> otherIds(const EntityView& entity)
{
  std::vector<Entity::EntityId> ids;

  for (const EntityView& other : entity.relations<R>())
    ids.push_back(other.getId());

  return ids;
}

} // namespace

int main()
{
  TEST("a relation should be added, read, retargeted and removed")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();

    CHECK(!rider.target<MountedOn>().isValid());
    CHECK(rider.addRelation<MountedOn>(horse));
    CHECK(rider.target<MountedOn>() == horse);
    CHECK(rider.hasRelation<MountedOn>(horse));
    CHECK(horse.hasRelation<MountedOn>(rider));
    CHECK(!rider.hasRelation<MountedOn>(pony));
    CHECK(rider.hasRelation<MountedOn>());
    CHECK(horse.hasRelation<MountedOn>());
    CHECK(horse.source<MountedOn>() == rider);

    CHECK(rider.addRelation<MountedOn>(pony));
    CHECK(rider.target<MountedOn>() == pony);
    CHECK(!horse.hasRelation<MountedOn>());
    CHECK(pony.hasRelation<MountedOn>());
    CHECK(!horse.source<MountedOn>().isValid());

    rider.removeRelation<MountedOn>();
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(!rider.target<MountedOn>().isValid());
    CHECK(!pony.hasRelation<MountedOn>());
    CHECK(pony.relations<MountedOn>().empty());

    // Removing what it doesn't have does nothing.
    rider.removeRelation<MountedOn>();
    CHECK(!rider.hasRelation<MountedOn>());
  }

  TEST("a relation's data should be its component's, replaced on a re-add")
  {
    Registry reg;
    const Entity guard = reg.createEntity();
    const Entity red = reg.createEntity();

    CHECK(guard.addRelation<MemberOf>(red, MemberOf{2}));
    CHECK(guard.getComponent<const MemberOf>()->rank == 2);
    guard.getComponent<MemberOf>()->rank += 1;
    CHECK(guard.getComponent<const MemberOf>()->rank == 3);
    CHECK(guard.addRelation<MemberOf>(red, MemberOf{7}));
    CHECK(guard.getComponent<const MemberOf>()->rank == 7);
    CHECK(otherIds<MemberOf>(red) ==
          std::vector<Entity::EntityId>{guard.getId()});
  }

  TEST("each refusal should be logged and change nothing")
  {
    Registry reg;
    Registry other;
    const Entity rider = reg.createEntity();
    const Entity second = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity elsewhere = other.createEntity();
    const Entity gone = reg.createEntity();
    reg.destroyEntity(gone);
    reg.flushEntities();
    ErrorLog log;

    CHECK(!rider.addRelation<MountedOn>(Entity{}));
    CHECK(log.says("isn't an entity"));
    CHECK(!rider.addRelation<MountedOn>(gone));
    CHECK(log.says("destroyed"));
    CHECK(!rider.addRelation<MountedOn>(elsewhere));
    CHECK(log.says("another registry"));
    CHECK(!rider.addRelation<MountedOn>(rider));
    CHECK(log.says("its own target"));
    CHECK(!gone.addRelation<MountedOn>(horse));
    CHECK(log.says("destroyed"));
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(!horse.hasRelation<MountedOn>());

    CHECK(rider.addRelation<MountedOn>(horse));
    const std::size_t before = log.errors.size();
    CHECK(!second.addRelation<MountedOn>(horse));
    CHECK(log.errors.size() == before + 1);
    CHECK(log.says("already has"));
    CHECK(!second.hasRelation<MountedOn>());
    CHECK(horse.source<MountedOn>() == rider);

    // Refused before anything changes: the rider keeps its mount.
    const Entity pony = reg.createEntity();
    CHECK(second.addRelation<MountedOn>(pony));
    CHECK(!rider.addRelation<MountedOn>(pony));
    CHECK(rider.target<MountedOn>() == horse);
  }

  TEST("sources should walk in id order through random adds and reused ids")
  {
    Registry reg;
    const Entity team = reg.createEntity();
    std::vector<Entity> members;

    for (int i = 0; i < 40; ++i)
      members.push_back(reg.createEntity());

    std::mt19937 random(7u);
    std::vector<Entity> shuffled = members;
    std::shuffle(shuffled.begin(), shuffled.end(), random);

    for (const Entity& member : shuffled)
      CHECK(member.addRelation<MemberOf>(team));

    // Every third destroyed, then their ids reused by new members.
    for (std::size_t i = 0; i < members.size(); i += 3)
      reg.destroyEntity(members[i]);

    reg.flushEntities();

    for (int i = 0; i < 14; ++i)
      CHECK(reg.createEntity().addRelation<MemberOf>(team));

    std::vector<Entity::EntityId> ids = otherIds<MemberOf>(team);
    CHECK(ids.size() == 40u);
    CHECK(std::is_sorted(ids.begin(), ids.end()));
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
  }

  TEST("relations should walk sources to filter and read their data")
  {
    Registry reg;
    const Entity team = reg.createEntity();
    const Entity a = reg.createEntity();
    const Entity b = reg.createEntity();
    const Entity c = reg.createEntity();
    a.addRelation<MemberOf>(team, MemberOf{1});
    b.addRelation<MemberOf>(team, MemberOf{2});
    c.addRelation<MemberOf>(team, MemberOf{3});
    b.addComponent<Health>(Health{10});
    c.addComponent<Health>(Health{20});
    c.addTag<Captain>();

    int ranks = 0;
    int health = 0;
    EntityView captain;

    for (const EntityView& member : team.relations<MemberOf>())
    {
      ranks += member.getComponent<MemberOf>()->rank;

      if (const Health* life = member.getComponent<Health>())
        health += life->value;

      if (member.matches<Captain>())
        captain = member;
    }

    CHECK(ranks == 6);
    CHECK(health == 30);
    CHECK(captain == c);
  }

  TEST("clearRelations should take R from every source, with its hooks")
  {
    Registry reg;
    MemberSystem& members = reg.addSystem<MemberSystem>();
    const Entity team = reg.createEntity();
    std::vector<Entity> guards;

    for (int i = 0; i < 5; ++i)
    {
      guards.push_back(reg.createEntity());
      guards.back().addRelation<MemberOf>(team, MemberOf{i});
    }

    reg.flushEntities();
    reg.clearRelations<MemberOf>(team);

    CHECK(members.ranksLeaving.size() == 5u);
    CHECK(members.ranksLeaving[4] == 4);
    CHECK(!team.hasRelation<MemberOf>());
    CHECK(team.relations<MemberOf>().empty());

    for (const Entity& guard : guards)
      CHECK(!guard.hasRelation<MemberOf>());
  }

  TEST("hooks should fire on add, remove and retarget, old and new targets")
  {
    Registry reg;
    RiderSystem& riders = reg.addSystem<RiderSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    reg.flushEntities();
    const std::string r = std::to_string(rider.getId());
    const std::string h = std::to_string(horse.getId());
    const std::string p = std::to_string(pony.getId());

    rider.addRelation<MountedOn>(horse);
    CHECK((riders.log ==
           std::vector<std::string>{"rider+" + r + ">" + h, "ridden+" + h}));
    riders.log.clear();

    // A retarget is a removal and an addition: both hooks fire.
    rider.addRelation<MountedOn>(pony);
    CHECK((riders.log == std::vector<std::string>{"rider-" + r,
                                                  "ridden-" + h,
                                                  "rider+" + r + ">" + p,
                                                  "ridden+" + p}));
    CHECK(riders.leftFrom.back() == horse);
    riders.log.clear();

    // The same target again changes nothing the hooks see.
    rider.addRelation<MountedOn>(pony);
    CHECK(riders.log.empty());

    rider.removeRelation<MountedOn>();
    CHECK(
        (riders.log == std::vector<std::string>{"rider-" + r, "ridden-" + p}));
    CHECK(riders.leftFrom.back() == pony);
  }

  TEST("a removal hook should see the data and the old target, or none")
  {
    Registry reg;
    MemberSystem& members = reg.addSystem<MemberSystem>();
    const Entity team = reg.createEntity();
    const Entity guard = reg.createEntity();
    const Entity other = reg.createEntity();
    guard.addRelation<MemberOf>(team, MemberOf{4});
    other.addRelation<MemberOf>(team, MemberOf{5});
    reg.flushEntities();

    guard.removeRelation<MemberOf>();
    CHECK(members.ranksLeaving.back() == 4);
    CHECK(!members.teamGone.back());

    reg.destroyEntity(team);
    reg.flushEntities();
    CHECK(members.ranksLeaving.back() == 5);
    CHECK(members.teamGone.back());
    CHECK(other.isValid());
    CHECK(!other.hasRelation<MemberOf>());
  }

  TEST("the remove policy should clean up at the target's flush")
  {
    Registry reg;
    RiderSystem& riders = reg.addSystem<RiderSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    reg.flushEntities();

    // Destroyed but not flushed: still a valid target.
    reg.destroyEntity(horse);
    CHECK(rider.target<MountedOn>() == horse);
    reg.flushEntities();

    CHECK(rider.isValid());
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(!riders.leftFrom.back().isValid());
    CHECK(reg.query<MountedOn>().empty());

    // The id is reused clean.
    const Entity again = reg.createEntity();
    CHECK(again.getId() == horse.getId());
    CHECK(!again.hasRelation<MountedOn>());
    CHECK(again.relations<MountedOn>().empty());
    CHECK(rider.addRelation<MountedOn>(again));
  }

  TEST("a destroyed source should leave its target's list")
  {
    Registry reg;
    RiderSystem& riders = reg.addSystem<RiderSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    reg.flushEntities();
    riders.log.clear();

    reg.destroyEntity(rider);
    reg.flushEntities();
    CHECK(!horse.hasRelation<MountedOn>());
    CHECK(horse.relations<MountedOn>().empty());
    CHECK(riders.log.back() == "ridden-" + std::to_string(horse.getId()));
  }

  TEST("the delete policy should destroy sources, transitively and in cycles")
  {
    Registry reg;
    const Entity turret = reg.createEntity();
    const Entity shell = reg.createEntity();
    const Entity spark = reg.createEntity();
    const Entity bystander = reg.createEntity();
    shell.addRelation<FiredBy>(turret);
    spark.addRelation<FiredBy>(shell);
    reg.flushEntities();

    reg.destroyEntity(turret);
    reg.flushEntities();
    CHECK(!shell.isValid());
    CHECK(!spark.isValid());
    CHECK(bystander.isValid());

    // A cycle: each fired by the other.
    const Entity a = reg.createEntity();
    const Entity b = reg.createEntity();
    a.addRelation<FiredBy>(b);
    b.addRelation<FiredBy>(a);
    reg.flushEntities();
    reg.destroyEntity(a);
    reg.flushEntities();
    CHECK(!a.isValid());
    CHECK(!b.isValid());

    // Pending sources go too, and both ends in one flush are safe.
    const Entity gun = reg.createEntity();
    const Entity round = reg.createEntity();
    round.addRelation<FiredBy>(gun);
    reg.destroyEntity(gun);
    reg.destroyEntity(round);
    reg.flushEntities();
    CHECK(!gun.isValid());
    CHECK(!round.isValid());
    CHECK(reg.query<FiredBy>().empty());
  }

  TEST("both ends destroyed in one flush should leave nothing behind")
  {
    Registry reg;
    RiderSystem& riders = reg.addSystem<RiderSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity guard = reg.createEntity();
    const Entity team = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    guard.addRelation<MemberOf>(team);
    reg.flushEntities();

    reg.destroyEntity(horse);
    reg.destroyEntity(rider);
    reg.destroyEntity(team);
    reg.destroyEntity(guard);
    reg.flushEntities();
    CHECK(reg.query<MountedOn>().empty());
    CHECK(reg.query<MemberOf>().empty());
    CHECK(riders.log.back().starts_with("ridden-") ||
          riders.log.back().starts_with("rider-"));

    // Every id comes back clean.
    for (int i = 0; i < 4; ++i)
    {
      const Entity made = reg.createEntity();
      CHECK(!made.target<MountedOn>().isValid());
      CHECK(!made.target<MemberOf>().isValid());
      CHECK(made.relations<MemberOf>().empty());
    }
  }

  TEST("relationChanges should count every link change")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    const uint64_t start = reg.relationChanges<MountedOn>();

    rider.addRelation<MountedOn>(horse);
    CHECK(reg.relationChanges<MountedOn>() == start + 1);
    rider.addRelation<MountedOn>(horse);
    CHECK(reg.relationChanges<MountedOn>() == start + 1);
    rider.addRelation<MountedOn>(pony);
    CHECK(reg.relationChanges<MountedOn>() == start + 3);
    reg.destroyEntity(pony);
    reg.flushEntities();
    CHECK(reg.relationChanges<MountedOn>() == start + 4);
  }

  TEST("a view should read and never write, and the registry give a handle")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    horse.addComponent<Health>(Health{9});
    rider.addRelation<MountedOn>(horse);

    const EntityView view = rider.target<MountedOn>();
    CHECK(view.getComponent<const Health>()->value == 9);
    CHECK(view.hasComponent<Health>());
    CHECK(view.matches<Health, MountedOn>());
    CHECK(view == horse);
    CHECK(horse == view);
    CHECK(view.relation<MountedOn>().relation<MountedOn>() == view);

    const Entity handle = reg.getEntity(view);
    CHECK(handle == horse);
    handle.getComponent<Health>()->value = 3;
    CHECK(view.getComponent<const Health>()->value == 3);

    reg.destroyEntity(horse);
    reg.flushEntities();
    CHECK(!view.isValid());
    CHECK(!reg.getEntity(view).isValid());
  }

  TEST("a target that's a part should lead to its owner, read-only")
  {
    Registry reg;
    const Entity ship = reg.createEntity();
    const Entity mount = reg.createEntity();
    const Entity turret = reg.createEntity();
    const Entity barrel = reg.createEntity();
    hierarchy::setParent(mount, ship);
    hierarchy::setParent(barrel, turret);
    turret.addRelation<MountedOn>(mount);
    mount.addComponent<Health>(Health{4});

    const EntityView point = turret.target<MountedOn>();
    CHECK(hierarchy::parentOf(point) == ship);
    CHECK(hierarchy::rootOf(point) == ship);
    CHECK(hierarchy::isAncestor(EntityView(ship), point));
    CHECK(!hierarchy::parentOf(EntityView()).isValid());

    // A reached entity's parts and pose read as views.
    const EntityView rider = EntityView(mount).relation<MountedOn>();
    CHECK(hierarchy::findChild<Health>(EntityView(ship)) == mount);
    CHECK(hierarchy::hasChildren(rider));
    int below = 0;

    for (const EntityView& part : hierarchy::childrenOf(rider))
      below += part == barrel ? 1 : 0;

    for (const EntityView& part : hierarchy::descendants(EntityView(ship)))
      below += part == mount ? 1 : 0;

    for (const Health& health : hierarchy::childrenOf<Health>(EntityView(ship)))
      below += health.value;

    CHECK(below == 6);
  }

  TEST("a delete policy should take a destroyed target related afterwards")
  {
    Registry reg;
    const Entity turret = reg.createEntity();
    const Entity shell = reg.createEntity();
    reg.destroyEntity(turret);
    shell.addRelation<FiredBy>(turret);
    reg.flushEntities();
    CHECK(!shell.isValid());

    // A table made after the destroy, and a queued source's own sources.
    Registry fresh;
    const Entity gun = fresh.createEntity();
    const Entity round = fresh.createEntity();
    const Entity spark = fresh.createEntity();
    fresh.destroyEntity(gun);
    fresh.destroyEntity(round);
    round.addRelation<FiredBy>(gun);
    spark.addRelation<FiredBy>(round);
    fresh.flushEntities();
    CHECK(!spark.isValid());
  }

  TEST("a delete policy should take each source's branch, counted beforehand")
  {
    Registry reg;
    const Entity turret = reg.createEntity();
    const Entity shell = reg.createEntity();
    const Entity casing = reg.createEntity();
    const Entity trail = reg.createEntity();
    const Entity bystander = reg.createEntity();
    hierarchy::setParent(casing, shell);
    hierarchy::setParent(trail, casing);
    shell.addRelation<FiredBy>(turret);
    reg.flushEntities();

    std::vector<Entity> going;
    reg.deletedWith({turret}, going);
    CHECK(going.size() == 3u);

    reg.destroyEntity(turret);
    reg.flushEntities();
    CHECK(!shell.isValid());
    CHECK(!casing.isValid());
    CHECK(!trail.isValid());
    CHECK(bystander.isValid());
  }

  TEST("a system should promote what it reads to handles it writes")
  {
    Registry reg;
    const Entity team = reg.createEntity();
    const Entity guard = reg.createEntity();
    const Entity other = reg.createEntity();
    guard.addRelation<MemberOf>(team, MemberOf{1});
    other.addRelation<MemberOf>(team, MemberOf{2});
    other.addComponent<Health>(Health{5});

    const Entity handle = reg.getEntity(guard.relation<MemberOf>());
    handle.addComponent<Health>(Health{9});
    CHECK(team.getComponent<const Health>()->value == 9);

    for (const EntityView& member : team.relations<MemberOf>())
      reg.getEntity(member).getComponent<MemberOf>()->rank += 10;

    CHECK(guard.getComponent<const MemberOf>()->rank == 11);

    // A copy to walk while changing R.
    std::vector<Entity> healthy;

    for (const EntityView& member : team.relations<MemberOf>())
      if (member.matches<Health>())
        healthy.push_back(reg.getEntity(member));

    CHECK(healthy.size() == 1u);
    healthy.front().removeRelation<MemberOf>();
    CHECK(!other.hasRelation<MemberOf>());

    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    reg.getEntity(horse.relation<MountedOn>()).addComponent<Health>(Health{4});
    CHECK(rider.getComponent<const Health>()->value == 4);
  }

  TEST("hooks that change the relationship mid-change should leave it whole")
  {
    Registry reg;
    UnmountSystem& unmount = reg.addSystem<UnmountSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    reg.flushEntities();

    // An add hook that takes R away again: the target isn't left targeted.
    unmount.dropOnAdd = true;
    rider.addRelation<MountedOn>(horse);
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(!horse.hasRelation<MountedOn>());
    unmount.dropOnAdd = false;

    // A removal hook that gives R again is refused, logged.
    rider.addRelation<MountedOn>(horse);
    unmount.remountTo = pony;
    {
      ErrorLog log;
      rider.removeRelation<MountedOn>();
      CHECK(log.says("is losing the relationship"));
    }
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(horse.relations<MountedOn>().empty());
    CHECK(pony.relations<MountedOn>().empty());
  }

  TEST("relation should read the other end of a one_to_one from either side")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    static_assert(
        std::is_same_v<decltype(rider.relation<MountedOn>()), EntityView>);
    static_assert(
        std::is_same_v<decltype(*rider.relations<MountedOn>().begin()),
                       EntityView>);

    CHECK(!rider.relation<MountedOn>().isValid());
    CHECK(rider.relations<MountedOn>().empty());
    CHECK(!rider.hasRelation<MountedOn>());
    rider.addRelation<MountedOn>(horse);

    CHECK(rider.relation<MountedOn>() == horse);
    CHECK(horse.relation<MountedOn>() == rider);
    CHECK(horse.source<MountedOn>() == rider);
    CHECK(!rider.source<MountedOn>().isValid());
    CHECK(!horse.target<MountedOn>().isValid());
    CHECK(otherIds<MountedOn>(rider) ==
          std::vector<Entity::EntityId>{horse.getId()});
    CHECK(otherIds<MountedOn>(horse) ==
          std::vector<Entity::EntityId>{rider.getId()});
    CHECK(rider.hasRelation<MountedOn>());
    CHECK(horse.hasRelation<MountedOn>());
    CHECK(!pony.hasRelation<MountedOn>());
    CHECK(EntityView(horse).relation<MountedOn>() == rider);
    CHECK(EntityView(horse).hasRelation<MountedOn>());

    rider.removeRelation<MountedOn>();
    CHECK(!horse.relation<MountedOn>().isValid());
    CHECK(!horse.hasRelation<MountedOn>());
    CHECK(horse.relations<MountedOn>().empty());
  }

  TEST("relation should read a many-to-one's target, and log on its target")
  {
    Registry reg;
    const Entity team = reg.createEntity();
    const Entity a = reg.createEntity();
    const Entity b = reg.createEntity();
    const Entity loner = reg.createEntity();
    b.addRelation<MemberOf>(team);
    a.addRelation<MemberOf>(team);

    CHECK(a.relation<MemberOf>() == team);
    CHECK(otherIds<MemberOf>(a) == std::vector<Entity::EntityId>{team.getId()});
    CHECK(otherIds<MemberOf>(team) ==
          (std::vector<Entity::EntityId>{a.getId(), b.getId()}));
    CHECK(team.hasRelation<MemberOf>());
    CHECK(!loner.relation<MemberOf>().isValid());
    CHECK(loner.relations<MemberOf>().empty());

    // The target has many: one error per call site, an invalid view each
    // time.
    ErrorLog log;

    for (int i = 0; i < 3; ++i)
      CHECK(!team.relation<MemberOf>().isValid());

    CHECK(log.errors.size() == 1u);
    CHECK(log.says("takes many sources: walk relations<"));
    CHECK(!team.source<MemberOf>().isValid());
    CHECK(log.errors.size() == 2u);
    CHECK(log.says("source<"));

    // An entity at neither end reads nothing, quietly.
    CHECK(!loner.source<MemberOf>().isValid());
    CHECK(log.errors.size() == 2u);
  }

  TEST("relation should log for an entity at both ends; relations walk both")
  {
    Registry reg;
    const Entity top = reg.createEntity();
    const Entity middle = reg.createEntity();
    const Entity low = reg.createEntity();
    const Entity lower = reg.createEntity();
    middle.addRelation<MemberOf>(top);
    lower.addRelation<MemberOf>(middle);
    low.addRelation<MemberOf>(middle);

    ErrorLog log;
    CHECK(!middle.relation<MemberOf>().isValid());
    CHECK(log.says("is at both ends of"));
    CHECK(log.says("walk relations<"));
    CHECK(middle.target<MemberOf>() == top);
    CHECK(otherIds<MemberOf>(middle) ==
          (std::vector<Entity::EntityId>{
              top.getId(), low.getId(), lower.getId()}));

    // A one_to_one chain names both precise reads.
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity flea = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    flea.addRelation<MountedOn>(rider);
    CHECK(!rider.relation<MountedOn>().isValid());
    CHECK(log.says("read target<"));
    CHECK(log.says(">() or source<"));
    CHECK(rider.target<MountedOn>() == horse);
    CHECK(rider.source<MountedOn>() == flea);
    CHECK(otherIds<MountedOn>(rider) ==
          (std::vector<Entity::EntityId>{horse.getId(), flea.getId()}));
  }

  TEST("the R term should list both ends, filter in groups and bind nothing")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    horse.addComponent<Health>(Health{5});
    pony.addComponent<Health>(Health{7});
    rider.addRelation<MountedOn>(horse);
    reg.flushEntities();

    const auto both = reg.query<MountedOn>();
    CHECK(both.size() == 2u);
    CHECK(both.front() == rider);
    CHECK(reg.query<Health, MountedOn>().size() == 1u);
    CHECK(reg.query<Health, With<MountedOn>>().front() == horse);
    CHECK(reg.query<Excluding<MountedOn>>().front() == pony);
    CHECK(horse.matches<MountedOn>());
    CHECK(!pony.matches<MountedOn>());

    // It binds nothing, in an Any group too: rows unpack the rest.
    int health = 0;

    for (auto [entity, life] : reg.query<Health, MountedOn>())
      health += life.value;

    CHECK(health == 5);
    int found = 0;

    for (auto [entity, life] : reg.query<Any<const Health, MountedOn>>())
      found += life ? life->value : 100;

    CHECK(found == 112);

    rider.removeRelation<MountedOn>();
    CHECK(reg.query<MountedOn>().empty());
    CHECK(!horse.matches<MountedOn>());
  }

  TEST("R's observers should hear each end join and leave, reading it")
  {
    Registry reg;
    EndsSystem& ends = reg.addSystem<EndsSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    reg.flushEntities();
    const std::string r = std::to_string(rider.getId());
    const std::string h = std::to_string(horse.getId());
    const std::string p = std::to_string(pony.getId());

    // Each end joins with the other end readable.
    rider.addRelation<MountedOn>(horse);
    CHECK((ends.log ==
           std::vector<std::string>{"+" + r + ">" + h, "+" + h + ">" + r}));
    ends.log.clear();

    // A retarget: both leave (still reading each other), then both join.
    rider.addRelation<MountedOn>(pony);
    CHECK((ends.log == std::vector<std::string>{"-" + r + ">" + h,
                                                "-" + h + ">" + r,
                                                "+" + r + ">" + p,
                                                "+" + p + ">" + r}));
    ends.log.clear();

    // A destroyed target: the source leaves, its target already gone.
    reg.destroyEntity(pony);
    reg.flushEntities();
    CHECK((ends.log ==
           std::vector<std::string>{"-" + p + ">" + r, "-" + r + ">-1"}));
    ends.log.clear();

    // A destroyed source: its target leaves.
    rider.addRelation<MountedOn>(horse);
    ends.log.clear();
    reg.destroyEntity(rider);
    reg.flushEntities();
    CHECK((ends.log ==
           std::vector<std::string>{"-" + r + ">" + h, "-" + h + ">-1"}));
  }

  TEST("an entity in the middle of a chain should stay at either end")
  {
    Registry reg;
    EndsSystem& ends = reg.addSystem<EndsSystem>();
    const Entity top = reg.createEntity();
    const Entity middle = reg.createEntity();
    const Entity low = reg.createEntity();
    reg.flushEntities();
    middle.addRelation<MemberOf>(top);
    low.addRelation<MemberOf>(middle);
    reg.flushEntities();
    CHECK(ends.getEntities().size() == 3u);

    // It leaves as a source and stays as a target; the top leaves.
    middle.removeRelation<MemberOf>();
    CHECK(ends.getEntities().size() == 2u);
    CHECK(middle.hasRelation<MemberOf>());
    CHECK(!top.hasRelation<MemberOf>());
    CHECK(otherIds<MemberOf>(middle) ==
          std::vector<Entity::EntityId>{low.getId()});

    // Its last source gone, it leaves too.
    low.removeRelation<MemberOf>();
    CHECK(ends.getEntities().empty());
    CHECK(!middle.hasRelation<MemberOf>());
  }

  TEST("clearRelations should take an entity out of R at both ends")
  {
    Registry reg;
    MemberSystem& members = reg.addSystem<MemberSystem>();
    const Entity top = reg.createEntity();
    const Entity middle = reg.createEntity();
    const Entity a = reg.createEntity();
    const Entity b = reg.createEntity();
    middle.addRelation<MemberOf>(top, MemberOf{1});
    a.addRelation<MemberOf>(middle, MemberOf{2});
    b.addRelation<MemberOf>(middle, MemberOf{3});
    reg.flushEntities();

    // The middle stays in R's list while it's a target, so it leaves it only
    // after its sources, its own data already gone.
    reg.clearRelations<MemberOf>(middle);
    CHECK((members.ranksLeaving == std::vector<int>{2, 3}));
    CHECK(!middle.getComponent<const MemberOf>());
    CHECK(!middle.hasRelation<MemberOf>());
    CHECK(!top.hasRelation<MemberOf>());
    CHECK(!a.hasRelation<MemberOf>());
    CHECK(middle.relations<MemberOf>().empty());

    // Nothing for a handle that isn't valid.
    reg.clearRelations<MemberOf>(Entity{});
  }

  TEST("hooks that end the relationship as an end leaves should leave it whole")
  {
    Registry reg;
    UnmountSystem& unmount = reg.addSystem<UnmountSystem>();
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    reg.flushEntities();

    // An add hook that takes R away: neither end is left in R's lists.
    unmount.dropOnAdd = true;
    rider.addRelation<MountedOn>(horse);
    CHECK(!rider.hasRelation<MountedOn>());
    CHECK(!horse.hasRelation<MountedOn>());
    CHECK(!rider.matches<MountedOn>());
    CHECK(!horse.matches<MountedOn>());
    CHECK(reg.query<MountedOn>().empty());
  }

  return testing::report("relationTests");
}
