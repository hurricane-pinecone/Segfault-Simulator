#pragma once

#include "engine/core/ecs/entity.h"

#include <cstddef>
#include <functional>
#include <string>

namespace sfs::reflect
{
struct FieldInfo;
struct TypeInfo;
} // namespace sfs::reflect

// Filling [[sfs::part]] reference fields from the model nodes of their
// entity's prefab, as the editor does it: the Inspector's Fill Parts, a
// component just added, a prefab opened or applied (refilling what a renamed
// node left stale), a model file changed, and `SfsEditor --fill-parts`. Never
// at runtime: what's filled is saved, and loads as an authored reference.
//
// A field's part is a node named as its pattern says
// ([[sfs::part("blade-*")]]), a node carrying its component
// ([[sfs::part(WheelComponent)]]), or both. Parts are looked for below the
// field's entity first; if nothing there is one, in the whole prefab its
// references are named from (references::contextRoot()), so a component on
// one node can name parts elsewhere in the model.
namespace parts
{

/** What a fill or a heal did. */
struct Filled
{
  /** How many part fields changed. */
  std::size_t changed = 0;
  /**
   * How many part fields hold a reference that isn't their part, with nothing
   * to fill them from: left as they were (each logged).
   */
  std::size_t lost = 0;
};

/**
 * Whether an entity is a part field's part: named as its pattern says, when it
 * has one, and carrying its component, when it names one. A component that
 * isn't registered as one fits nothing.
 *
 * @param entity the entity
 * @param field  the part field
 * @return true if it fits
 */
bool fits(const sfs::Entity& entity, const sfs::reflect::FieldInfo& field);

/**
 * Whether a component type has [[sfs::part]] fields.
 *
 * @param type the component's type
 * @return true if any of its fields is a part field (isPart())
 */
bool hasParts(const sfs::reflect::TypeInfo& type);

/**
 * Whether a field is a part field: an Entity or EntityList field marked
 * [[sfs::part]], by a name, a component, or both.
 *
 * @param field the field
 * @return true if it is
 */
bool isPart(const sfs::reflect::FieldInfo& field);

/**
 * Fill a component's [[sfs::part]] fields with their parts (fits()), each
 * looked for in preorder below the entity, else in the rest of its prefab: an
 * Entity field takes the first (logged when there are several), an EntityList
 * every one, in order. A field with no part keeps its value (logged). Each
 * field filled is logged.
 *
 * @param entity        the entity with the component
 * @param type          the component's type
 * @param prefabContent the scene is a prefab's content (a prefab's tab): an
 *                      entity that's no instance's part is in the prefab
 *                      from its root; in a scene, its search isn't widened
 * @param onlyEmpty     fill only the fields that are empty (a component just
 *                      added), not ones already set
 * @return what changed, and the fields left holding what isn't their part
 */
Filled fill(const sfs::Entity& entity,
            const sfs::reflect::TypeInfo& type,
            bool prefabContent,
            bool onlyEmpty = false);

/**
 * fill() every component with part fields on an entity and everything below
 * it.
 *
 * @param root the top entity (a prefab's root)
 * @param skip when given, an entity it returns true for is passed over, with
 *             everything below it (e.g. a nested prefab's instance, whose own
 *             file holds its parts)
 * @return what changed, and the fields left holding what isn't their part
 */
Filled fillAll(const sfs::Entity& root,
               const std::function<bool(const sfs::Entity&)>& skip = {});

/**
 * Check the part fields on an entity and everything below it, as a prefab is
 * opened or applied, or its model changes: one whose target is no longer its
 * part (fits()), or whose saved target didn't resolve (its node renamed in
 * the source model), is filled again, and logged. One whose part is no longer
 * there keeps its value (logged). Empty fields are left empty.
 *
 * @param root   the top entity (a prefab's root)
 * @param source what is checked, for messages (e.g. the prefab's path)
 * @param skip   when given, an entity it returns true for is passed over, with
 *               everything below it
 * @return what changed, and the fields left holding what isn't their part
 */
Filled heal(const sfs::Entity& root,
            const std::string& source,
            const std::function<bool(const sfs::Entity&)>& skip = {});

} // namespace parts
