#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/relations.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"

#include <algorithm>
#include <cstddef>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// Relationships (docs/core/relationships): the source side on Entity, the
// target side in sfs::relations, query terms, hooks, and the cleanup a
// target's destruction brings.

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
          if (level == Logger::Level::ERROR)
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

// Records its riders joining and leaving, what each one's mount and data
// were as it left, and the mounts becoming and ceasing to be ridden.
class RiderSystem : public System
{
public:
  std::vector<std::string> log;
  // As each rider left: its mount (invalid when the mount was destroyed).
  std::vector<EntityView> leftFrom;

protected:
  void create() override
  {
    registerComponent<MountedOn>();
    observe<Targeted<MountedOn>>(
        [this](const Entity& mount)
        { log.push_back("ridden+" + std::to_string(mount.getId())); },
        [this](const Entity& mount)
        { log.push_back("ridden-" + std::to_string(mount.getId())); });
  }
  void onEntityAdded(const Entity& rider) override
  {
    log.push_back("rider+" + std::to_string(rider.getId()) + ">" +
                  std::to_string(rider.target<MountedOn>().getId()));
  }
  void onEntityRemoved(const Entity& rider) override
  {
    log.push_back("rider-" + std::to_string(rider.getId()));
    leftFrom.push_back(rider.target<MountedOn>());
  }
};

// Records members leaving, with the rank they had as they left.
class MemberSystem : public System
{
public:
  std::vector<int> ranksLeaving;
  std::vector<bool> teamGone;

protected:
  void create() override { registerComponent<Target<MemberOf>>(); }
  void onEntityRemoved(const Entity& member) override
  {
    const MemberOf* membership = member.getComponent<const MemberOf>();
    ranksLeaving.push_back(membership ? membership->rank : -1);
    teamGone.push_back(!member.target<MemberOf>().isValid());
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
    if (dropOnAdd)
      // sfs-ignore-next-line(hook-mutates)
      rider.removeRelation<MountedOn>();
  }
  void onEntityRemoved(const Entity& rider) override
  {
    if (remountTo)
      // sfs-ignore-next-line(hook-mutates)
      rider.addRelation<MountedOn>(remountTo);
  }
};

// The ids of a target's sources of R, in walk order.
template <typename R>
std::vector<Entity::EntityId> sourceIds(const EntityView& target)
{
  std::vector<Entity::EntityId> ids;

  for (const EntityView& source : relations::sourcesOf<R>(target))
    ids.push_back(source.getId());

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
    CHECK(!rider.hasRelation<MountedOn>(pony));
    CHECK(rider.hasComponent<MountedOn>());
    CHECK(relations::isTargeted<MountedOn>(horse));
    CHECK(relations::sourceOf<MountedOn>(horse) == rider);

    CHECK(rider.addRelation<MountedOn>(pony));
    CHECK(rider.target<MountedOn>() == pony);
    CHECK(!relations::isTargeted<MountedOn>(horse));
    CHECK(relations::isTargeted<MountedOn>(pony));
    CHECK(!relations::sourceOf<MountedOn>(horse).isValid());

    rider.removeRelation<MountedOn>();
    CHECK(!rider.hasComponent<MountedOn>());
    CHECK(!rider.target<MountedOn>().isValid());
    CHECK(!relations::isTargeted<MountedOn>(pony));
    CHECK(relations::sourcesOf<MountedOn>(pony).empty());

    // Removing what it doesn't have does nothing.
    rider.removeRelation<MountedOn>();
    CHECK(!rider.hasComponent<MountedOn>());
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
    CHECK(sourceIds<MemberOf>(red) ==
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
    CHECK(!rider.hasComponent<MountedOn>());
    CHECK(!relations::isTargeted<MountedOn>(horse));

    CHECK(rider.addRelation<MountedOn>(horse));
    const std::size_t before = log.errors.size();
    CHECK(!second.addRelation<MountedOn>(horse));
    CHECK(log.errors.size() == before + 1);
    CHECK(log.says("already has"));
    CHECK(!second.hasComponent<MountedOn>());
    CHECK(relations::sourceOf<MountedOn>(horse) == rider);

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

    std::vector<Entity::EntityId> ids = sourceIds<MemberOf>(team);
    CHECK(ids.size() == 40u);
    CHECK(std::is_sorted(ids.begin(), ids.end()));
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
  }

  TEST("typed walks should bind data and filter, findSource and findSources")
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

    for (auto [member, membership, life] :
         relations::sourcesOf<MemberOf, MemberOf, Health>(team))
    {
      ranks += membership.rank;
      health += life.value;
      CHECK(member.isValid());
    }

    CHECK(ranks == 5);
    CHECK(health == 30);
    CHECK((relations::findSource<MemberOf, Captain>(team) == c));
    CHECK((!relations::findSource<MemberOf, Excluding<MemberOf>>(team)));

    std::vector<EntityView> found;
    relations::findSources<MemberOf, Health>(team, found);
    CHECK(found.size() == 2u);
    CHECK(found[0] == b);
    relations::findSources<MemberOf>(team, found);
    CHECK(found.size() == 3u);
  }

  TEST("clearSources should take R from every source, with its hooks")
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
    relations::clearSources<MemberOf>(team);

    CHECK(members.ranksLeaving.size() == 5u);
    CHECK(members.ranksLeaving[4] == 4);
    CHECK(!relations::isTargeted<MemberOf>(team));
    CHECK(relations::sourcesOf<MemberOf>(team).empty());

    for (const Entity& guard : guards)
      CHECK(!guard.hasComponent<MemberOf>());
  }

  TEST("queries should list sources, bind targets and list targets")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity pony = reg.createEntity();
    rider.addRelation<MountedOn>(horse);
    reg.flushEntities();

    CHECK(reg.query<MountedOn>().size() == 1u);
    int rows = 0;

    for (auto [source, mount] : reg.query<Target<MountedOn>>())
    {
      CHECK(source == rider);
      CHECK(mount == horse);
      ++rows;
    }

    CHECK(rows == 1);
    CHECK(reg.query<Targeted<MountedOn>>().size() == 1u);
    CHECK(reg.query<Targeted<MountedOn>>().front() == horse);

    const auto free = reg.query<Excluding<Targeted<MountedOn>, MountedOn>>();
    CHECK(free.size() == 1u);
    CHECK(free.front() == pony);

    int targets = 0;

    for (auto [entity, mounted, ridden] :
         reg.query<Any<const MountedOn, const Targeted<MountedOn>>>())
    {
      targets += ridden ? 1 : 0;
      CHECK((mounted != nullptr) == (entity == rider));
    }

    CHECK(targets == 1);
    CHECK(horse.matches<Targeted<MountedOn>>());
    CHECK(!pony.matches<Targeted<MountedOn>>());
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
    CHECK(!other.hasComponent<MemberOf>());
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
    CHECK(!rider.hasComponent<MountedOn>());
    CHECK(!riders.leftFrom.back().isValid());
    CHECK(reg.query<MountedOn>().empty());

    // The id is reused clean.
    const Entity again = reg.createEntity();
    CHECK(again.getId() == horse.getId());
    CHECK(!relations::isTargeted<MountedOn>(again));
    CHECK(relations::sourcesOf<MountedOn>(again).empty());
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
    CHECK(!relations::isTargeted<MountedOn>(horse));
    CHECK(relations::sourcesOf<MountedOn>(horse).empty());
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
    CHECK(reg.query<Targeted<FiredBy>>().empty());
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
    CHECK(reg.query<Targeted<MountedOn>>().empty());
    CHECK(reg.query<Targeted<MemberOf>>().empty());
    CHECK(riders.log.back().starts_with("ridden-") ||
          riders.log.back().starts_with("rider-"));

    // Every id comes back clean.
    for (int i = 0; i < 4; ++i)
    {
      const Entity made = reg.createEntity();
      CHECK(!made.target<MountedOn>().isValid());
      CHECK(!made.target<MemberOf>().isValid());
      CHECK(relations::sourcesOf<MemberOf>(made).empty());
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
    CHECK(view.matches<Health, Targeted<MountedOn>>());
    CHECK(view == horse);
    CHECK(horse == view);
    CHECK(relations::sourceOf<MountedOn>(view).target<MountedOn>() == view);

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
    const EntityView rider = relations::sourceOf<MountedOn>(mount);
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

  TEST("the registry should give systems handles and writable rows")
  {
    Registry reg;
    const Entity team = reg.createEntity();
    const Entity guard = reg.createEntity();
    const Entity other = reg.createEntity();
    guard.addRelation<MemberOf>(team, MemberOf{1});
    other.addRelation<MemberOf>(team, MemberOf{2});
    other.addComponent<Health>(Health{5});

    const Entity handle = reg.target<MemberOf>(guard);
    handle.addComponent<Health>(Health{9});
    CHECK(team.getComponent<const Health>()->value == 9);

    for (auto [member, membership] : reg.sourcesOf<MemberOf, MemberOf>(team))
      membership.rank += 10;

    CHECK(guard.getComponent<const MemberOf>()->rank == 11);

    for (const Entity& member : reg.sourcesOf<MemberOf>(team))
      member.addTag<Captain>();

    CHECK(other.hasComponent<Captain>());
    std::vector<Entity> healthy;
    reg.findSources<MemberOf, Health>(team, healthy);
    CHECK(healthy.size() == 1u);
    healthy.front().removeRelation<MemberOf>();
    CHECK(!other.hasComponent<MemberOf>());
  }

  TEST("the registry should give a system the one source as a handle")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    const Entity stray = reg.createEntity();
    rider.addRelation<MountedOn>(horse);

    const Entity mounted = reg.sourceOf<MountedOn>(horse);
    CHECK(mounted.getId() == rider.getId());
    mounted.addComponent<Health>(Health{4});
    CHECK(rider.getComponent<const Health>()->value == 4);
    CHECK(!reg.sourceOf<MountedOn>(stray).isValid());
  }

  TEST("rows should bind the target in term order")
  {
    Registry reg;
    const Entity rider = reg.createEntity();
    const Entity horse = reg.createEntity();
    rider.addComponent<Health>(Health{3});
    rider.addRelation<MountedOn>(horse);
    reg.flushEntities();
    int rows = 0;

    for (auto [health, mount] :
         reg.query<const Health, Target<MountedOn>>().components())
    {
      CHECK(health.value == 3);
      CHECK(mount == horse);
      ++rows;
    }

    CHECK(rows == 1);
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
    CHECK(!rider.hasComponent<MountedOn>());
    CHECK(!relations::isTargeted<MountedOn>(horse));
    unmount.dropOnAdd = false;

    // A removal hook that gives R again is refused, logged.
    rider.addRelation<MountedOn>(horse);
    unmount.remountTo = pony;
    {
      ErrorLog log;
      rider.removeRelation<MountedOn>();
      CHECK(log.says("is losing the relationship"));
    }
    CHECK(!rider.hasComponent<MountedOn>());
    CHECK(relations::sourcesOf<MountedOn>(horse).empty());
    CHECK(relations::sourcesOf<MountedOn>(pony).empty());
  }

  return testing::report("relationTests");
}
