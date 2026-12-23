#include "../../testHarness.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/reflection/enumSet.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <typeinfo>
#include <vector>

using namespace sfs;

namespace
{
struct EmptyMark
{
};

struct OnlyHidden
{
  [[sfs::hide]] int count = 0;
};

enum class Small : int8_t
{
  Low = -2,
  High = 100,
};

enum class Byte : uint8_t
{
  Zero,
  Max = 255,
};

enum class Wide : int32_t
{
  Below = -100000,
  Above = 100000,
  // An alias, after the name it stands for.
  Up = Above,
};

enum class Count : uint32_t
{
  Many = 4000000000u,
};

struct Wave
{
  std::string name;
  float delay = 5.0f;
};

struct Item : ScriptableObject
{
  int value = 10;
  std::vector<float> weights;
};

const reflect::FieldInfo* findField(const reflect::TypeInfo& type,
                                    std::string_view name)
{
  const auto it =
      std::find_if(type.fields.begin(),
                   type.fields.end(),
                   [&](const reflect::FieldInfo& f) { return f.name == name; });
  return it != type.fields.end() ? &*it : nullptr;
}
} // namespace

int main()
{
  TEST("the engine's components should be registered with their fields")
  {
    const reflect::TypeInfo* transform =
        reflect::types().find("sfs::TransformComponent");
    CHECK(transform != nullptr);
    CHECK(transform->kind == reflect::TypeKind::Component);
    CHECK(transform->displayName == std::string("Transform"));
    CHECK(transform->module == std::string("engine"));
    CHECK(transform->fields.size() == 3u);
    CHECK(findField(*transform, "rotation")->kind == reflect::FieldKind::Quat);

    CHECK(reflect::types().find("sfs::NameComponent") != nullptr);
    CHECK(reflect::types().find("sfs::PointLightComponent") != nullptr);
  }

  TEST("attributes should carry through from the headers")
  {
    const reflect::TypeInfo* renderer =
        reflect::types().find("sfs::MeshRendererComponent");
    CHECK(findField(*renderer, "tint")->attributes.color);
    CHECK(findField(*renderer, "mesh")->kind == reflect::FieldKind::Mesh);

    const reflect::TypeInfo* light =
        reflect::types().find("sfs::PointLightComponent");
    const reflect::FieldInfo* intensity = findField(*light, "intensity");
    CHECK(intensity->attributes.hasRange);
    CHECK(testing::approx(intensity->attributes.max, 10.0f));
  }

  TEST("component ops should add, find, edit and remove on an entity")
  {
    Registry registry;
    Entity entity = registry.createEntity();
    const reflect::TypeInfo* transform =
        reflect::types().find("sfs::TransformComponent");

    CHECK(!transform->component.has(entity));
    CHECK(transform->component.get(entity) == nullptr);

    transform->component.add(entity);
    CHECK(transform->component.has(entity));

    void* object = transform->component.get(entity);
    CHECK(object == entity.getComponent<TransformComponent>());
    findField(*transform, "position")->in<glm::vec3>(object) = {
        1.0f, 2.0f, 3.0f};
    CHECK(testing::approx(
        entity.getComponent<TransformComponent>()->position.y, 2.0f));

    transform->component.remove(entity);
    CHECK(!entity.hasComponent<TransformComponent>());
    CHECK(transform->component.get(entity) == nullptr);
    CHECK(transform->component.get(Entity()) == nullptr);
  }

  TEST("a module's types should be removable as a unit")
  {
    reflect::TypeRegistry registry;
    reflect::TypeInfo a;
    a.key = "A";
    a.module = "game";
    reflect::TypeInfo b;
    b.key = "B";
    b.module = "other";
    registry.add(a);
    registry.add(b);

    registry.removeModule("game");
    CHECK(registry.find("A") == nullptr);
    CHECK(registry.find("B") != nullptr);
  }

  TEST("registering a type again should replace it")
  {
    reflect::TypeRegistry registry;
    reflect::TypeInfo first;
    first.key = "A";
    first.displayName = "Old";
    registry.add(first);
    reflect::TypeInfo second;
    second.key = "A";
    second.displayName = "New";
    registry.add(second);

    CHECK(registry.types().size() == 1u);
    CHECK(registry.find("A")->displayName == std::string("New"));
  }

  TEST("types of one name in different namespaces should be kept apart")
  {
    reflect::TypeRegistry registry;
    reflect::TypeInfo engine;
    engine.key = "engine::Door";
    engine.module = "engine";
    registry.add(engine);
    reflect::TypeInfo game;
    game.key = "Door";
    game.module = "game";
    registry.add(game);

    CHECK(registry.types().size() == 2u);
    CHECK(registry.find("engine::Door")->module == "engine");
    CHECK(registry.find("Door")->module == "game");
  }

  TEST("a type's key should be its qualified name, through any alias")
  {
    using Placed = TransformComponent;
    CHECK(reflect::keyOf<Placed>() == "sfs::TransformComponent");
    CHECK(reflect::types().find(reflect::keyOf<Placed>()) != nullptr);
  }

  TEST("an empty component should be a tag; one with hidden data should not")
  {
    CHECK(reflect::componentType<EmptyMark>("EmptyMark", "Empty Mark", "test")
              .tag);
    CHECK(
        !reflect::componentType<OnlyHidden>("OnlyHidden", "Only Hidden", "test")
             .tag);
    const reflect::TypeInfo* solid = reflect::types().find("sfs::SolidObject");
    CHECK(solid != nullptr && solid->tag);
    CHECK(!reflect::types().find("sfs::TransformComponent")->tag);
  }

  TEST("an EnumInfo should read and write enums of every width and sign")
  {
    const reflect::EnumInfo small = reflect::enumInfo<Small>(
        "Small", {{"Low", "Low", Small::Low}, {"High", "High", Small::High}});
    Small s = Small::High;
    CHECK(small.read(&s) == 100);
    small.write(&s, -2);
    CHECK(s == Small::Low);
    CHECK(small.byName("Low")->value == -2);
    CHECK(small.byName("low") == nullptr);

    const reflect::EnumInfo byte =
        reflect::enumInfo<Byte>("Byte", {{"Max", "Max", Byte::Max}});
    Byte b = Byte::Max;
    CHECK(byte.read(&b) == 255);
    byte.write(&b, 0);
    CHECK(b == Byte::Zero);

    const reflect::EnumInfo wide =
        reflect::enumInfo<Wide>("Wide",
                                {{"Below", "Below", Wide::Below},
                                 {"Above", "Above", Wide::Above},
                                 {"Up", "Up", Wide::Up}});
    Wide w = Wide::Below;
    CHECK(wide.read(&w) == -100000);
    wide.write(&w, 100000);
    CHECK(w == Wide::Above);
    // A value's first name is the one byValue gives, an alias's too.
    CHECK(wide.byValue(100000)->name == "Above");
    CHECK(wide.byName("Up")->value == 100000);
    CHECK(wide.byValue(7) == nullptr);

    const reflect::EnumInfo count =
        reflect::enumInfo<Count>("Count", {{"Many", "Many", Count::Many}});
    Count c = Count::Many;
    CHECK(count.read(&c) == 4000000000);
    count.write(&c, 1);
    CHECK(static_cast<uint32_t>(c) == 1u);
  }

  TEST("an EnumSet should hold values 0..63 and ignore others")
  {
    EnumSet<Wide> none;
    CHECK(none.empty());
    EnumSet<Small> set{Small::High};
    CHECK(set.empty()); // 100 is past 63

    enum class Flag : uint8_t
    {
      A,
      B,
      C = 63,
    };
    EnumSet<Flag> flags{Flag::A, Flag::C};
    CHECK(flags.contains(Flag::A) && flags.contains(Flag::C));
    CHECK(!flags.contains(Flag::B));
    CHECK(flags.bits == ((uint64_t{1} << 63) | 1u));
    flags.erase(Flag::A);
    flags.insert(Flag::B);
    CHECK(flags == EnumSet<Flag>{Flag::B, Flag::C});
    flags.erase(Flag::B);
    flags.erase(Flag::C);
    CHECK(flags.empty());
  }

  TEST("ListOps should resize, insert, duplicate, erase and move items, and "
       "ignore indexes out of range")
  {
    const reflect::ListOps& ops = reflect::listOps<std::vector<Wave>>();
    CHECK(&ops == &reflect::listOps<std::vector<Wave>>());
    std::vector<Wave> waves;
    ops.resize(&waves, 3);
    CHECK(ops.size(&waves) == 3u);

    for (std::size_t i = 0; i < 3; ++i)
      static_cast<Wave*>(ops.item(&waves, i))->name =
          std::string(1, static_cast<char>('a' + i));

    ops.duplicate(&waves, 1); // a b b c
    ops.insert(&waves, 0);    // _ a b b c
    ops.erase(&waves, 2);     // _ a b c
    ops.move(&waves, 3, 0);   // c _ a b
    ops.move(&waves, 1, 3);   // c a b _
    std::string order;

    for (const Wave& wave : waves)
      order += wave.name.empty() ? "_" : wave.name;

    CHECK(order == "cab_");
    CHECK(waves[3].delay == 5.0f);

    ops.insert(&waves, 9);
    ops.duplicate(&waves, 9);
    ops.erase(&waves, 9);
    ops.move(&waves, 0, 9);
    CHECK(ops.size(&waves) == 4u);
  }

  TEST("a scriptable object type should know its C++ type and reset in place")
  {
    const reflect::TypeInfo type =
        reflect::scriptableObjectType<Item>("Item", "Item", "tests");
    CHECK(type.scriptable.cppType == &typeid(Item));
    Item item;
    item.value = 3;
    item.weights = {1.0f};
    const Item* before = &item;
    type.scriptable.reset(static_cast<ScriptableObject*>(&item));
    CHECK(&item == before);
    CHECK(item.value == 10);
    CHECK(item.weights.empty());

    const reflect::TypeInfo wave =
        reflect::structType<Wave>("Wave", "Wave", "tests");
    CHECK(wave.kind == reflect::TypeKind::Struct);
  }

  return testing::report("reflectionTests");
}
