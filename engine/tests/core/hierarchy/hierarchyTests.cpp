#include "../../testHarness.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/restPoseComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_geometric.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/trigonometric.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

using namespace sfs;

namespace
{
constexpr float HALF_TURN = 1.5707964f; // 90 degrees

struct Tagged
{
};
struct Marked
{
  int value = 0;
};
// No entity has one.
struct Unheld
{
};

Entity placed(Registry& registry, glm::vec3 position)
{
  Entity entity = registry.createEntity();
  entity.addComponent<TransformComponent>(position);
  return entity;
}

bool approxVec(const glm::vec3& a, const glm::vec3& b)
{
  return testing::approx(a.x, b.x) && testing::approx(a.y, b.y) &&
         testing::approx(a.z, b.z);
}

// A transform with an awkward position, turn and uneven scale, different for
// each seed, so composing several leaves rounding in every bit.
TransformComponent oddTransform(int seed)
{
  std::mt19937 random(static_cast<uint32_t>(seed) * 7919u + 1u);
  std::uniform_real_distribution<float> spread(-3.0f, 3.0f);
  const glm::vec3 position(spread(random), spread(random), spread(random));
  const glm::quat rotation = glm::normalize(glm::quat(
      spread(random), spread(random), spread(random), spread(random)));
  const glm::vec3 scale(1.0f + spread(random) * 0.2f,
                        0.5f + spread(random) * 0.1f,
                        1.0f - spread(random) * 0.1f);
  return TransformComponent(position, rotation, scale);
}

std::vector<Entity> children(const Entity& entity)
{
  std::vector<Entity> out;

  for (const Entity& child : hierarchy::childrenOf(entity))
    out.push_back(child);

  return out;
}

std::vector<Entity> below(const Entity& root)
{
  std::vector<Entity> out;

  for (const Entity& entity : hierarchy::descendants(root))
    out.push_back(entity);

  return out;
}

// The preorder worked out from parentOf alone, recursively, as a reference.
void appendReference(Registry& registry,
                     const std::vector<Entity>& all,
                     const Entity& entity,
                     uint32_t parentPos,
                     std::vector<HierarchyLinks::Placed>& out)
{
  const uint32_t pos = static_cast<uint32_t>(out.size());
  out.push_back({entity.getId(), parentPos});

  for (const Entity& other : all)
    if (hierarchy::parentOf(other) == entity)
      appendReference(registry, all, other, pos, out);
}

bool samePlaced(const std::vector<HierarchyLinks::Placed>& a,
                const std::vector<HierarchyLinks::Placed>& b)
{
  if (a.size() != b.size())
    return false;

  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i].id != b[i].id || a[i].parentPos != b[i].parentPos)
      return false;

  return true;
}
} // namespace

int main()
{
  TEST("a child's world matrix should be its parent's times its own")
  {
    Registry registry;
    Entity parent = placed(registry, {10.0f, 0.0f, 0.0f});
    parent.getComponent<TransformComponent>()->setYaw(HALF_TURN);
    parent.getComponent<TransformComponent>()->scale = glm::vec3(2.0f);
    Entity child = placed(registry, {1.0f, 0.0f, 0.0f});
    CHECK(hierarchy::setParent(child, parent));

    // +X turned a quarter about Z is +Y, doubled by the parent's scale.
    CHECK(approxVec(hierarchy::worldPosition(child), {10.0f, 2.0f, 0.0f}));
    CHECK(hierarchy::parentOf(child) == parent);
    CHECK(!hierarchy::parentOf(parent).isValid());
  }

  TEST("an ancestor without a transform should only group")
  {
    Registry registry;
    Entity group = registry.createEntity();
    Entity child = placed(registry, {1.0f, 2.0f, 3.0f});
    hierarchy::setParent(child, group);
    CHECK(approxVec(hierarchy::worldPosition(child), {1.0f, 2.0f, 3.0f}));
  }

  TEST("worldMatrix should equal composeWorld applied from the top, bitwise")
  {
    Registry registry;
    std::vector<Entity> chain;
    glm::mat4x3 expected;
    const glm::mat4x3* above = nullptr;
    Entity parent;

    // Seventy levels (more than a walk keeps on its stack), with a group
    // without a transform every tenth level.
    for (int level = 0; level < 70; ++level)
    {
      Entity entity = registry.createEntity();

      if (level % 10 != 5)
      {
        entity.addComponent<TransformComponent>(oddTransform(level));
        expected = hierarchy::composeWorld(
            above, *entity.getComponent<TransformComponent>());
        above = &expected;
      }

      hierarchy::setParent(entity, parent);
      parent = entity;
      chain.push_back(entity);
      const glm::mat4 read = hierarchy::worldMatrix(entity);
      const glm::mat4 wanted(expected);
      CHECK(std::memcmp(&read, &wanted, sizeof(read)) == 0);
    }

    CHECK(hierarchy::worldPosition(chain.back()) == glm::vec3(expected[3]));

    // A root's is its own matrix.
    const Entity root = chain.front();
    CHECK(hierarchy::worldMatrix(root) ==
          root.getComponent<TransformComponent>()->matrix());
  }

  TEST("setParent should refuse loops and leave the hierarchy unchanged")
  {
    Registry registry;
    Entity a = placed(registry, {});
    Entity b = placed(registry, {});
    Entity c = placed(registry, {});
    hierarchy::setParent(b, a);
    hierarchy::setParent(c, b);

    CHECK(!hierarchy::setParent(a, c)); // a would be its own grandchild
    CHECK(!hierarchy::setParent(a, a));
    CHECK(!hierarchy::parentOf(a).isValid());
    CHECK(hierarchy::isAncestor(a, c));
    CHECK(!hierarchy::isAncestor(c, a));
  }

  TEST("rootOf should give the top of an entity's branch")
  {
    Registry registry;
    Entity a = placed(registry, {});
    Entity b = placed(registry, {});
    Entity c = placed(registry, {});
    hierarchy::setParent(b, a);
    hierarchy::setParent(c, b);
    CHECK(hierarchy::rootOf(c) == a);
    CHECK(hierarchy::rootOf(b) == a);
    CHECK(hierarchy::rootOf(a) == a);
    CHECK(!hierarchy::rootOf(Entity()).isValid());
    registry.destroyEntity(c);
    registry.flushEntities();
    CHECK(!hierarchy::rootOf(c).isValid());
  }

  TEST("making an entity a root should take it out of its parent's children")
  {
    Registry registry;
    Entity parent = placed(registry, {});
    Entity child = placed(registry, {});
    hierarchy::setParent(child, parent);
    CHECK(hierarchy::setParent(child, {}));
    CHECK(!hierarchy::parentOf(child).isValid());
    CHECK(!hierarchy::hasChildren(parent));
    CHECK(hierarchy::childrenOf(parent).empty());
  }

  TEST("setParent should update both sides at once, before any flush")
  {
    Registry registry;
    Entity parent = placed(registry, {});
    Entity child = placed(registry, {});
    CHECK(hierarchy::setParent(child, parent));
    CHECK(hierarchy::parentOf(child) == parent);
    CHECK(children(parent) == std::vector<Entity>{child});
    CHECK(hierarchy::hasChildren(parent));
    CHECK(!hierarchy::hasChildren(child));
  }

  TEST("siblings should be in id order, whatever order they were added in")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    std::vector<Entity> made;

    for (int i = 0; i < 6; ++i)
      made.push_back(registry.createEntity());

    // Out of order: the middle, the ends, then the rest.
    for (int i : {3, 0, 5, 1, 4, 2})
      hierarchy::setParent(made[static_cast<std::size_t>(i)], parent);

    CHECK(children(parent) == made);

    // A freed low id, reused, goes back in its place.
    registry.destroyEntity(made[1]);
    registry.flushEntities();
    CHECK((children(parent) ==
           std::vector<Entity>{made[0], made[2], made[3], made[4], made[5]}));
    Entity reused = registry.createEntity();
    CHECK(reused.getId() == made[1].getId());
    CHECK(!hierarchy::parentOf(reused).isValid()); // a new id starts unlinked
    CHECK(!hierarchy::hasChildren(reused));
    hierarchy::setParent(reused, parent);
    CHECK((children(parent) ==
           std::vector<Entity>{
               made[0], reused, made[2], made[3], made[4], made[5]}));
  }

  TEST("reparenting should move a child from one parent's list to another's")
  {
    Registry registry;
    Entity a = registry.createEntity();
    Entity b = registry.createEntity();
    Entity x = registry.createEntity();
    Entity y = registry.createEntity();
    Entity z = registry.createEntity();
    hierarchy::setParent(x, a);
    hierarchy::setParent(y, a);
    hierarchy::setParent(z, a);
    hierarchy::setParent(y, b); // the middle one
    CHECK((children(a) == std::vector<Entity>{x, z}));
    CHECK(children(b) == std::vector<Entity>{y});
    hierarchy::setParent(z, b); // the last one
    hierarchy::setParent(x, b); // the first one, now the only one
    CHECK(children(a).empty());
    CHECK((children(b) == std::vector<Entity>{x, y, z}));
    CHECK(hierarchy::parentOf(x) == b);
  }

  TEST("destroying should unlink at the flush, its children becoming roots")
  {
    Registry registry;
    Entity top = registry.createEntity();
    Entity middle = registry.createEntity();
    Entity left = registry.createEntity();
    Entity right = registry.createEntity();
    hierarchy::setParent(middle, top);
    hierarchy::setParent(left, middle);
    hierarchy::setParent(right, middle);
    registry.flushEntities();

    registry.destroyEntity(middle);
    // Still alive until the flush, and still linked.
    CHECK(hierarchy::parentOf(left) == middle);
    CHECK(children(top) == std::vector<Entity>{middle});
    registry.flushEntities();
    CHECK(children(top).empty());
    CHECK(!hierarchy::parentOf(left).isValid());
    CHECK(!hierarchy::parentOf(right).isValid());
    // The roots now, in id order.
    std::vector<Entity::EntityId> roots;

    for (const HierarchyLinks::Placed& placed : hierarchy::preorder(registry))
      if (placed.parentPos == HierarchyLinks::kNone)
        roots.push_back(placed.id);

    CHECK((roots == std::vector<Entity::EntityId>{
                        top.getId(), left.getId(), right.getId()}));
  }

  TEST("a destroyed or stale handle should have no parent and no children")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    Entity child = registry.createEntity();
    hierarchy::setParent(child, parent);
    registry.destroyEntity(parent);
    registry.destroyEntity(child);
    registry.flushEntities();
    Entity newParent = registry.createEntity(); // the old ids again
    Entity newChild = registry.createEntity();
    hierarchy::setParent(newChild, newParent);

    CHECK(!hierarchy::parentOf(child).isValid());
    CHECK(hierarchy::childrenOf(parent).empty());
    CHECK(!hierarchy::hasChildren(parent));
    CHECK(below(parent).empty());
    CHECK(!hierarchy::isAncestor(parent, newChild));
    CHECK(hierarchy::childrenOf(Entity()).empty());
    CHECK(!hierarchy::parentOf(Entity()).isValid());
    // Putting a destroyed entity under a parent is refused (logged).
    CHECK(!hierarchy::setParent(child, newParent));
    CHECK(children(newParent) == std::vector<Entity>{newChild});
  }

  TEST("findChild and findChildren should pick children by a tag")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    Entity plain = registry.createEntity();
    Entity first = registry.createEntity();
    Entity second = registry.createEntity();
    Entity grandchild = registry.createEntity();

    for (Entity child : {plain, first, second})
      hierarchy::setParent(child, parent);

    hierarchy::setParent(grandchild, plain);
    first.addComponent<Tagged>();
    second.addComponent<Tagged>();
    grandchild.addComponent<Tagged>();

    CHECK(hierarchy::findChild<Tagged>(parent) == first);
    CHECK(!hierarchy::findChild<Tagged>(first).isValid());
    std::vector<Entity> found{plain}; // cleared first
    hierarchy::findChildren<Tagged>(parent, found);
    CHECK((found == std::vector<Entity>{first, second}));
    CHECK(hierarchy::findDescendant<Tagged>(parent) == grandchild);
    CHECK(!hierarchy::findDescendant<NameComponent>(parent).isValid());
  }

  TEST("typed childrenOf should give the matching children as rows")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    Entity plain = registry.createEntity();
    Entity tagged = registry.createEntity();
    Entity both = registry.createEntity();
    Entity named = registry.createEntity();

    for (Entity child : {plain, tagged, both, named})
      hierarchy::setParent(child, parent);

    tagged.addComponent<Tagged>();
    both.addComponent<Tagged>();
    both.addComponent<Marked>(Marked{7});
    named.addComponent<NameComponent>();
    named.addComponent<Marked>(Marked{3});
    // Not flushed: pending children are walked too.

    std::vector<Entity> walked;

    for (auto [child, tag] : hierarchy::childrenOf<Tagged>(parent))
    {
      static_assert(std::is_same_v<decltype(tag), Tagged&>);
      walked.push_back(child);
    }

    CHECK((walked == std::vector<Entity>{tagged, both}));

    // Rows bind required components by reference, Any members by pointer.
    int sum = 0;

    for (auto [child, mark] : hierarchy::childrenOf<Marked>(parent))
    {
      CHECK(hierarchy::parentOf(child) == parent);
      sum += mark.value;
    }

    CHECK(sum == 10);
    walked.clear();

    for (auto [child, tag, name] :
         hierarchy::childrenOf<Any<Tagged, NameComponent>>(parent))
    {
      static_assert(std::is_same_v<decltype(name), NameComponent*>);
      walked.push_back(child);
      CHECK((tag != nullptr) != (name != nullptr));
    }

    CHECK((walked == std::vector<Entity>{tagged, both, named}));
    walked.clear();

    for (const Entity& child :
         hierarchy::childrenOf<Tagged, Excluding<Marked>>(parent))
      walked.push_back(child);

    CHECK((walked == std::vector<Entity>{tagged}));

    // A With group requires its components and binds none of them.
    sum = 0;

    for (auto [child, mark] :
         hierarchy::childrenOf<Marked, With<Tagged>>(parent))
    {
      static_assert(std::is_same_v<decltype(mark), Marked&>);
      sum += child == both ? mark.value : 1000;
    }

    for (const Marked& mark :
         hierarchy::childrenOf<With<Tagged>, const Marked>(parent))
      sum += mark.value * 10;

    CHECK(sum == 77);
    walked.clear();

    for (const Entity& child :
         hierarchy::childrenOf<With<Tagged>, Excluding<Marked>>(parent))
      walked.push_back(child);

    CHECK((walked == std::vector<Entity>{tagged}));

    // Without the entity: one component converts, components() unpacks.
    sum = 0;

    for (auto [child, mark] : hierarchy::childrenOf<Marked>(parent))
    {
      CHECK(hierarchy::parentOf(child) == parent);
      sum += mark.value;
    }

    for (const Marked& mark :
         hierarchy::childrenOf<const Marked, Excluding<Tagged>>(parent))
      sum += mark.value * 100;

    CHECK(sum == 310);
    int rows = 0;

    for (auto [tag, mark] :
         hierarchy::childrenOf<Tagged, Marked>(parent).components())
    {
      static_assert(std::is_same_v<decltype(tag), Tagged&>);
      rows += mark.value;
    }

    CHECK(rows == 7);
    rows = 0;

    for (auto [tag, name] :
         hierarchy::childrenOf<Any<Tagged, NameComponent>>(parent).components())
    {
      static_assert(std::is_same_v<decltype(name), NameComponent*>);
      ++rows;
    }

    CHECK(rows == 3);

    for (Unheld& unheld : hierarchy::childrenOf<Unheld>(parent))
      ++rows;

    for (auto [unheld] : hierarchy::childrenOf<Unheld>(parent).components())
      ++rows;

    for (auto [tag] : hierarchy::childrenOf<Tagged>(Entity()).components())
      ++rows;

    CHECK(rows == 3);

    CHECK(hierarchy::childrenOf<Unheld>(parent).empty());
    CHECK(hierarchy::childrenOf<Tagged>(Entity()).empty());
    CHECK(hierarchy::childrenOf<Tagged>(tagged).empty());
    registry.destroyEntity(parent);
    registry.flushEntities();
    CHECK(hierarchy::childrenOf<Tagged>(parent).empty());
  }

  TEST("typed descendants should give the matching entities in preorder, "
       "skipping below a row when asked")
  {
    Registry registry;
    Entity root = registry.createEntity();
    Entity a = registry.createEntity();
    Entity a1 = registry.createEntity();
    Entity a1x = registry.createEntity();
    Entity b = registry.createEntity();
    Entity b1 = registry.createEntity();
    hierarchy::setParent(a, root);
    hierarchy::setParent(b, root);
    hierarchy::setParent(a1, a);
    hierarchy::setParent(a1x, a1);
    hierarchy::setParent(b1, b);

    for (Entity tagged : {a1, a1x, b, b1})
      tagged.addComponent<Tagged>();

    registry.flushEntities();

    std::vector<Entity> walked;

    for (auto [entity, tag] : hierarchy::descendants<Tagged>(root))
      walked.push_back(entity);

    CHECK((walked == std::vector<Entity>{a1, a1x, b, b1}));
    walked.clear();

    for (const Entity& entity : hierarchy::descendants<With<Tagged>>(root))
      walked.push_back(entity);

    CHECK((walked == std::vector<Entity>{a1, a1x, b, b1}));
    int found = 0;

    for (Tagged& tag : hierarchy::descendants<Tagged>(root))
      found += &tag == a1x.getComponent<const Tagged>() ? 10 : 1;

    for (auto [tag] : hierarchy::descendants<Tagged>(root).components())
      found += &tag == b1.getComponent<const Tagged>() ? 100 : 0;

    for (auto [tag] : hierarchy::descendants<Tagged>(Entity()).components())
      ++found;

    CHECK(found == 113);

    // Skipping below a1 leaves out a1x; a, which doesn't match, is walked
    // through.
    walked.clear();
    const hierarchy::DescendantRows<Tagged> rows =
        hierarchy::descendants<Tagged>(root);

    for (auto it = rows.begin(); it != rows.end(); ++it)
    {
      walked.push_back((*it).entity());

      if ((*it).entity() == a1)
        it.skipChildren();
    }

    CHECK((walked == std::vector<Entity>{a1, b, b1}));
    CHECK(hierarchy::descendants<Tagged>(Entity()).begin() ==
          hierarchy::descendants<Tagged>(Entity()).end());
  }

  TEST("findChild, findChildren and findDescendant should take several terms")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    Entity tagged = registry.createEntity();
    Entity both = registry.createEntity();
    Entity deep = registry.createEntity();
    hierarchy::setParent(tagged, parent);
    hierarchy::setParent(both, parent);
    hierarchy::setParent(deep, tagged);
    tagged.addComponent<Tagged>();
    both.addComponent<Tagged>();
    both.addComponent<Marked>();
    deep.addComponent<Marked>();
    deep.addComponent<NameComponent>();

    CHECK(hierarchy::findChild<Tagged, Marked>(parent) == both);
    CHECK(hierarchy::findChild<Tagged, Excluding<Marked>>(parent) == tagged);
    CHECK(hierarchy::findChild<With<Tagged>, Excluding<Marked>>(parent) ==
          tagged);
    CHECK(!hierarchy::findChild<Marked, NameComponent>(parent).isValid());
    std::vector<Entity> found;
    hierarchy::findChildren<Any<Marked, NameComponent>>(parent, found);
    CHECK((found == std::vector<Entity>{both}));
    CHECK(hierarchy::findDescendant<Marked, NameComponent>(parent) == deep);
    CHECK(hierarchy::findDescendant<Marked>(parent) == deep); // preorder
    CHECK(!hierarchy::findDescendant<Tagged>(Entity()).isValid());
  }

  TEST("findAncestor should find the entity itself or its nearest match above")
  {
    Registry registry;
    Entity top = registry.createEntity();
    Entity middle = registry.createEntity();
    Entity bottom = registry.createEntity();
    Entity apart = registry.createEntity();
    hierarchy::setParent(middle, top);
    hierarchy::setParent(bottom, middle);
    top.addComponent<Tagged>();
    middle.addComponent<Tagged>();
    middle.addComponent<Marked>();
    bottom.addComponent<Marked>();

    CHECK(hierarchy::findAncestor<Marked>(bottom) == bottom);
    CHECK(hierarchy::findAncestor<Tagged>(bottom) == middle);
    CHECK(hierarchy::findAncestor<Tagged, Excluding<Marked>>(bottom) == top);
    CHECK(!hierarchy::findAncestor<NameComponent>(bottom).isValid());
    CHECK(!hierarchy::findAncestor<Tagged>(apart).isValid());
    CHECK(!hierarchy::findAncestor<Tagged>(Entity()).isValid());
    CHECK(hierarchy::findAncestor<Tagged>(EntityView(bottom)) ==
          EntityView(middle));

    registry.destroyEntity(bottom);
    registry.flushEntities();
    CHECK(!hierarchy::findAncestor<Tagged>(bottom).isValid());
  }

  TEST("descendants should walk in preorder, skipping subtrees when asked")
  {
    Registry registry;
    Entity root = registry.createEntity();
    Entity a = registry.createEntity();
    Entity a1 = registry.createEntity();
    Entity a1x = registry.createEntity();
    Entity a2 = registry.createEntity();
    Entity b = registry.createEntity();
    Entity b1 = registry.createEntity();
    Entity outside = registry.createEntity();
    hierarchy::setParent(a, root);
    hierarchy::setParent(b, root);
    hierarchy::setParent(a1, a);
    hierarchy::setParent(a2, a);
    hierarchy::setParent(a1x, a1);
    hierarchy::setParent(b1, b);
    (void)outside;

    CHECK((below(root) == std::vector<Entity>{a, a1, a1x, a2, b, b1}));
    CHECK((below(a) == std::vector<Entity>{a1, a1x, a2}));
    CHECK(below(a1x).empty()); // a leaf has none

    std::vector<Entity> walked;
    const hierarchy::DescendantRange range = hierarchy::descendants(root);

    for (auto it = range.begin(); it != range.end(); ++it)
    {
      walked.push_back(*it);

      if (*it == a1 || *it == b)
        it.skipChildren();
    }

    CHECK((walked == std::vector<Entity>{a, a1, a2, b}));
  }

  TEST("preorder should match one built from parentOf, on a random tree")
  {
    Registry registry;
    std::mt19937 random(7);
    std::vector<Entity> all;

    for (int i = 0; i < 2000; ++i)
    {
      Entity entity = registry.createEntity();

      if (!all.empty() && random() % 5 != 0)
        hierarchy::setParent(entity, all[random() % all.size()]);

      all.push_back(entity);
    }

    // Some moved about, and some destroyed (their children become roots).
    for (int i = 0; i < 300; ++i)
      hierarchy::setParent(
          all[random() % all.size()], all[random() % all.size()]);

    for (int i = 0; i < 100; ++i)
      registry.destroyEntity(all[random() % all.size()]);

    registry.flushEntities();

    std::vector<Entity> living;

    for (const Entity& entity : all)
      if (entity.isValid())
        living.push_back(entity);

    std::vector<HierarchyLinks::Placed> reference;

    for (const Entity& entity : living)
      if (!hierarchy::parentOf(entity).isValid())
        appendReference(
            registry, living, entity, HierarchyLinks::kNone, reference);

    CHECK(samePlaced(hierarchy::preorder(registry), reference));
    // Asked again with nothing changed: the same list, not rebuilt.
    const std::vector<HierarchyLinks::Placed>* first =
        &hierarchy::preorder(registry);
    const uint64_t builtAt = registry.links().preorderBuiltAt;
    CHECK(&hierarchy::preorder(registry) == first);
    CHECK(registry.links().preorderBuiltAt == builtAt);
    // A new entity (a freed id, reused) is listed at once, as a root.
    Entity late = registry.createEntity();
    bool listed = false;

    for (const HierarchyLinks::Placed& placed : hierarchy::preorder(registry))
      listed = listed || (placed.id == late.getId() &&
                          placed.parentPos == HierarchyLinks::kNone);

    CHECK(listed);
    CHECK(hierarchy::preorder(registry).size() == reference.size() + 1);
  }

  TEST("preorder should drop a removed top-level leaf")
  {
    Registry registry;
    Entity first = registry.createEntity();
    Entity leaf = registry.createEntity();
    Entity last = registry.createEntity();
    registry.flushEntities();
    CHECK(hierarchy::preorder(registry).size() == 3u); // built before
    registry.destroyEntity(leaf); // no parent, no children: no link moves
    registry.flushEntities();
    const std::vector<HierarchyLinks::Placed>& order =
        hierarchy::preorder(registry);
    CHECK(order.size() == 2u);
    CHECK(order.size() == 2u && order[0].id == first.getId() &&
          order[1].id == last.getId());
  }

  TEST("roots should list the entities with no parent, in id order")
  {
    Registry registry;
    Entity a = registry.createEntity();
    Entity child = registry.createEntity();
    Entity gone = registry.createEntity();
    Entity b = registry.createEntity();
    hierarchy::setParent(child, a);
    registry.destroyEntity(gone);
    registry.flushEntities();
    std::vector<Entity> roots;

    for (const Entity& root : hierarchy::roots(registry))
      roots.push_back(root);

    CHECK((roots == std::vector<Entity>{a, b}));
    Registry empty;
    CHECK(hierarchy::roots(empty).begin() == hierarchy::roots(empty).end());
  }

  TEST("a walk should end, not crash, when its entity is moved out mid-walk")
  {
    Registry registry;
    Entity root = registry.createEntity();
    Entity elsewhere = registry.createEntity();
    Entity cargo = registry.createEntity();
    Entity part = registry.createEntity();
    hierarchy::setParent(cargo, root);
    hierarchy::setParent(part, cargo);

    // Unloaded while it's the current one: made a root.
    int steps = 0;

    for (const Entity& entity : hierarchy::descendants(root))
    {
      ++steps;

      if (entity == part)
        hierarchy::setParent(part, {});

      CHECK(steps < 10);

      if (steps >= 10)
        break;
    }

    CHECK(steps == 2);

    // Moved under another root while it's the current one.
    hierarchy::setParent(part, cargo);
    steps = 0;

    for (const Entity& entity : hierarchy::descendants(root))
    {
      ++steps;

      if (entity == part)
        hierarchy::setParent(part, elsewhere);

      if (steps >= 10)
        break;
    }

    CHECK(steps == 2);

    // Destroyed and flushed while it's the current one.
    hierarchy::setParent(part, cargo);
    steps = 0;

    for (const Entity& entity : hierarchy::descendants(root))
    {
      ++steps;

      if (entity == part)
      {
        registry.destroyEntity(part);
        registry.flushEntities();
      }

      if (steps >= 10)
        break;
    }

    CHECK(steps == 2);
  }

  TEST("canParent should accept exactly what setParent does")
  {
    Registry registry;
    Registry other;
    Entity parent = registry.createEntity();
    Entity child = registry.createEntity();
    Entity stranger = other.createEntity();
    CHECK(hierarchy::canParent(child, parent));
    CHECK(!hierarchy::canParent(stranger, parent)); // another registry
    CHECK(!hierarchy::setParent(stranger, parent));
    registry.destroyEntity(child);
    registry.flushEntities();
    CHECK(!hierarchy::canParent(child, parent)); // destroyed
    CHECK(!hierarchy::setParent(child, parent));
    CHECK(hierarchy::canParent(child, {})); // a root: a no-op
    CHECK(hierarchy::setParent(child, {}));
  }

  TEST("a destroyed parent should make a living child of its registry a root, "
       "and be refused, logged, otherwise")
  {
    Registry registry;
    Registry other;
    Entity parent = registry.createEntity();
    Entity child = registry.createEntity();
    Entity gone = registry.createEntity();
    Entity strangerGone = other.createEntity();
    hierarchy::setParent(child, parent);
    registry.destroyEntity(gone);
    registry.flushEntities();
    other.destroyEntity(strangerGone);
    other.flushEntities();
    std::vector<std::string> errors;
    Logger::flush();
    const Logger::SinkId sink = Logger::addSink(
        [&errors](Logger::Level level, const std::string& message)
        {
          if (level == Logger::Level::Error)
            errors.push_back(message);
        });

    CHECK(hierarchy::setParent(child, gone)); // made a root
    CHECK(!hierarchy::parentOf(child).isValid());
    CHECK(errors.empty());

    // A destroyed child given a destroyed parent: refused, logged.
    CHECK(!hierarchy::canParent(gone, gone));
    CHECK(!hierarchy::setParent(gone, gone));
    CHECK(errors.size() == 1u);
    CHECK((!errors.empty() &&
           errors.back().find("was destroyed") != std::string::npos));

    // A destroyed parent from another registry: refused, logged.
    hierarchy::setParent(child, parent);
    CHECK(!hierarchy::canParent(child, strangerGone));
    CHECK(!hierarchy::setParent(child, strangerGone));
    CHECK(errors.size() == 2u);
    CHECK((!errors.empty() &&
           errors.back().find("different registries") != std::string::npos));
    CHECK(hierarchy::parentOf(child) == parent); // unchanged
    Logger::removeSink(sink);
    Logger::flush();
  }

  TEST("linkVersion should move only when a link changes")
  {
    Registry registry;
    Entity parent = registry.createEntity();
    Entity child = registry.createEntity();
    registry.flushEntities();
    uint64_t version = registry.links().linkVersion;

    registry.createEntity(); // a new root
    CHECK(registry.links().linkVersion == version);
    hierarchy::setParent(child, parent);
    CHECK(registry.links().linkVersion > version);
    version = registry.links().linkVersion;
    hierarchy::setParent(child, parent); // where it already is
    CHECK(registry.links().linkVersion == version);
    Entity loner = registry.createEntity();
    registry.flushEntities();
    version = registry.links().linkVersion;
    registry.destroyEntity(loner); // a root with no children
    registry.flushEntities();
    CHECK(registry.links().linkVersion == version);
    registry.destroyEntity(parent); // a parent
    registry.flushEntities();
    CHECK(registry.links().linkVersion > version);
  }

  TEST("setParentKeepWorld should leave the child where it was in the world")
  {
    Registry registry;
    Entity parent = placed(registry, {5.0f, 5.0f, 0.0f});
    parent.getComponent<TransformComponent>()->setYaw(HALF_TURN);
    Entity child = placed(registry, {6.0f, 5.0f, 1.0f});
    child.getComponent<TransformComponent>()->scale = glm::vec3(3.0f);

    CHECK(hierarchy::setParentKeepWorld(child, parent));
    CHECK(approxVec(hierarchy::worldPosition(child), {6.0f, 5.0f, 1.0f}));
    // Local now: 1 unit along the parent's turned axis (world +X is its -Y).
    CHECK(approxVec(child.getComponent<TransformComponent>()->position,
                    {0.0f, -1.0f, 1.0f}));
    CHECK(approxVec(
        child.getComponent<TransformComponent>()->scale, glm::vec3(3.0f)));

    CHECK(hierarchy::setParentKeepWorld(child, {}));
    CHECK(approxVec(child.getComponent<TransformComponent>()->position,
                    {6.0f, 5.0f, 1.0f}));
  }

  TEST("setWorldMatrix should place a child at a world position")
  {
    Registry registry;
    Entity parent = placed(registry, {0.0f, 0.0f, 4.0f});
    Entity child = placed(registry, {});
    hierarchy::setParent(child, parent);
    hierarchy::setWorldMatrix(
        child, TransformComponent({1.0f, 1.0f, 1.0f}).matrix());
    CHECK(approxVec(child.getComponent<TransformComponent>()->position,
                    {1.0f, 1.0f, -3.0f}));
  }

  TEST("worldTransform should be a root's own, and a child's in the world")
  {
    Registry reg;
    Entity parent = reg.createEntity();
    parent.addComponent<TransformComponent>(TransformComponent{
        glm::vec2(10.0f, 0.0f), glm::vec2(-2.0f, 2.0f), glm::radians(90.0f)});
    Entity child = reg.createEntity();
    child.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(3.0f, 0.0f, 1.0f)});
    hierarchy::setParent(child, parent);

    // A root's comes back as it is, mirrored scale and all.
    const TransformComponent root = hierarchy::worldTransform(parent);
    CHECK(testing::approx(root.scale.x, -2.0f));

    // The child: 3 along the parent's mirrored, turned x is 6 down -y.
    const TransformComponent world = hierarchy::worldTransform(child);
    CHECK(testing::approx(world.position2D().x, 10.0f));
    CHECK(testing::approx(world.position2D().y, -6.0f));
    CHECK(testing::approx(world.position.z, 1.0f)); // its height kept
    CHECK(glm::abs(world.scale2D().x) > 1.99f);
    // It's mirrored, as its parent is: its matrix is the same.
    const glm::mat4 a = world.matrix();
    const glm::mat4 b = hierarchy::worldMatrix(child);

    for (int column = 0; column < 4; ++column)
      for (int row = 0; row < 3; ++row)
        CHECK(testing::approx(a[column][row], b[column][row]));
  }

  TEST("setWorldTransform should move a child to a world placement")
  {
    Registry reg;
    Entity parent = reg.createEntity();
    parent.addComponent<TransformComponent>(
        TransformComponent{glm::vec2(5.0f, 5.0f)});
    Entity child = reg.createEntity();
    child.addComponent<TransformComponent>();
    hierarchy::setParent(child, parent);

    TransformComponent world;
    world.setPosition2D({7.0f, 1.0f});
    world.scale = glm::vec3(-1.0f, 1.0f, 1.0f);
    hierarchy::setWorldTransform(child, world);

    const TransformComponent& local =
        *child.getComponent<const TransformComponent>();
    CHECK(testing::approx(local.position.x, 2.0f));
    CHECK(testing::approx(local.position.y, -4.0f));
    CHECK(testing::approx(local.scale.x, -1.0f)); // still mirrored
  }

  TEST("a pose read and set again under a grouping parent should not drift")
  {
    // As a driver writes its agent back each frame: the world transform read,
    // turned to a new heading and moved, and set again, many times over.
    Registry reg;
    Entity group = placed(reg, {});
    Entity child = placed(reg, {3.5f, -2.25f, 0.13f});
    hierarchy::setParent(child, group);
    const glm::quat tilt =
        glm::normalize(glm::quat(0.99f, 0.01f, -0.02f, 0.0f));
    glm::quat last{1.0f, 0.0f, 0.0f, 0.0f};

    for (int i = 0; i < 5000; ++i)
    {
      TransformComponent world = hierarchy::worldTransform(child);
      last = glm::angleAxis(
                 0.001f * static_cast<float>(i), glm::vec3(0.0f, 0.0f, 1.0f)) *
             tilt;
      world.rotation = last;
      world.position.x += 0.01f;
      hierarchy::setWorldTransform(child, world);
    }

    const TransformComponent& local =
        *child.getComponent<const TransformComponent>();
    const glm::vec3 one(1.0f);
    CHECK(std::memcmp(&local.scale, &one, sizeof(one)) == 0);
    CHECK(std::memcmp(&local.rotation, &last, sizeof(last)) == 0);
    CHECK(local.position.z == 0.13f);
  }

  TEST("worldTransform should compose rotations and scales, and "
       "setWorldTransform undo it")
  {
    Registry reg;
    Entity parent = placed(reg, {1.0f, 2.0f, 0.0f});
    Entity group = reg.createEntity(); // no transform: it only groups
    hierarchy::setParent(group, parent);
    Entity child = placed(reg, {0.5f, 0.0f, 0.25f});
    hierarchy::setParent(child, group);
    TransformComponent& turned = *parent.getComponent<TransformComponent>();
    turned.setYaw(HALF_TURN);
    turned.scale = glm::vec3(2.0f);
    TransformComponent& own = *child.getComponent<TransformComponent>();
    own.rotation = glm::angleAxis(0.3f, glm::vec3(0.0f, 1.0f, 0.0f));
    own.scale = glm::vec3(1.5f);
    const TransformComponent before = own;

    const TransformComponent world = hierarchy::worldTransform(child);
    const glm::quat composed = turned.rotation * before.rotation;
    CHECK(std::memcmp(&world.rotation, &composed, sizeof(composed)) == 0);
    CHECK(world.scale == glm::vec3(3.0f));
    CHECK(world.position == glm::vec3(hierarchy::worldMatrix(child)[3]));

    hierarchy::setWorldTransform(child, world);
    const TransformComponent& after =
        *child.getComponent<const TransformComponent>();
    CHECK(approxVec(after.position, before.position));
    CHECK(testing::approx(
        std::abs(glm::dot(after.rotation, before.rotation)), 1.0f));
    CHECK(after.scale == before.scale);
  }

  TEST("a destroyed parent should leave its children as roots")
  {
    Registry registry;
    Entity parent = placed(registry, {9.0f, 0.0f, 0.0f});
    Entity child = placed(registry, {1.0f, 0.0f, 0.0f});
    hierarchy::setParent(child, parent);
    registry.flushEntities();
    registry.destroyEntity(parent);
    registry.flushEntities();
    // The id is reused, but the generation tells the new entity apart.
    Entity newcomer = placed(registry, {50.0f, 0.0f, 0.0f});
    registry.flushEntities();
    CHECK(newcomer.getId() == parent.getId());

    CHECK(!hierarchy::parentOf(child).isValid());
    CHECK(approxVec(hierarchy::worldPosition(child), {1.0f, 0.0f, 0.0f}));
  }

  TEST("preorder should list parents before children, siblings in id order")
  {
    Registry registry;
    Entity a = placed(registry, {});
    Entity b = placed(registry, {});
    Entity a1 = placed(registry, {});
    Entity b1 = placed(registry, {});
    Entity a2 = placed(registry, {});
    Entity a1x = placed(registry, {});
    hierarchy::setParent(a1, a);
    hierarchy::setParent(a2, a);
    hierarchy::setParent(b1, b);
    hierarchy::setParent(a1x, a1);
    registry.flushEntities();

    std::vector<Entity::EntityId> ids;
    std::vector<uint32_t> parents;

    for (const HierarchyLinks::Placed& placed : hierarchy::preorder(registry))
    {
      ids.push_back(placed.id);
      parents.push_back(placed.parentPos);
    }

    constexpr uint32_t ROOT = HierarchyLinks::kNone;
    CHECK((ids == std::vector<Entity::EntityId>{a.getId(),
                                                a1.getId(),
                                                a1x.getId(),
                                                a2.getId(),
                                                b.getId(),
                                                b1.getId()}));
    CHECK((parents == std::vector<uint32_t>{ROOT, 0, 1, 0, ROOT, 4}));
  }

  TEST("recordRestPose should add or refresh the rest pose, given a transform")
  {
    Registry registry;
    Entity part = placed(registry, {1.0f, 2.0f, 3.0f});
    TransformComponent& transform = *part.getComponent<TransformComponent>();
    transform.setYaw(HALF_TURN);
    transform.scale = glm::vec3(2.0f);
    hierarchy::recordRestPose(part);
    CHECK(part.hasComponent<RestPoseComponent>());
    const RestPoseComponent& rest =
        *part.getComponent<const RestPoseComponent>();
    CHECK(approxVec(rest.position, {1.0f, 2.0f, 3.0f}));
    const glm::quat turned =
        part.getComponent<const TransformComponent>()->rotation;
    CHECK(testing::approx(glm::dot(rest.rotation, turned), 1.0f));
    CHECK(approxVec(rest.scale, glm::vec3(2.0f)));

    part.getComponent<TransformComponent>()->position = {5.0f, 0.0f, 0.0f};
    CHECK(approxVec(
        part.getComponent<RestPoseComponent>()->position, {1.0f, 2.0f, 3.0f}));
    hierarchy::recordRestPose(part);
    CHECK(approxVec(
        part.getComponent<RestPoseComponent>()->position, {5.0f, 0.0f, 0.0f}));

    Entity bare = registry.createEntity();
    hierarchy::recordRestPose(bare);
    CHECK(!bare.hasComponent<RestPoseComponent>());
  }

  return testing::report("hierarchyTests");
}
