#pragma once

#include <initializer_list>
#include <string_view>

struct EditorContext;

/**
 * Draws a reflected object's fields with the Inspector's widgets (label on
 * the left, widget on the right), for a panel editing plain data of its own
 * (an animator controller's state, say).
 *
 * @param context the editor's context (its meshes, catalogue and scriptable
 *        objects, which some fields pick from)
 * @param typeName the object's reflected type's name
 * @param object the object
 * @param skip fields (by name) not drawn, which the panel shows its own way
 * @return whether it was found: false (and nothing drawn) for a type that
 *         isn't registered
 */
bool drawReflectedFields(EditorContext& context,
                         std::string_view typeName,
                         void* object,
                         std::initializer_list<std::string_view> skip = {});
