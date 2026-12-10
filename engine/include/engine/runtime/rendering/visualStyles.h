#pragma once

#include <string>
#include <utility>
#include <vector>

namespace sfs
{

class AssetDatabase;

namespace facility
{
class Graphics;
} // namespace facility

/**
 * A project's visual styles (.style assets), sorted by path.
 * @param assets the project's catalogue
 * @return (name, path) each, the name ("asset:<id>") as
 *         facility::Graphics::setVisualStyle() takes it
 */
std::vector<std::pair<std::string, std::string>>
visualStyleAssets(const AssetDatabase& assets);

/**
 * Switches a scene to the project's next visual style, wrapping around; from
 * none (or one that isn't the project's), the first (or the last, going
 * back). What the development key F8 does (see DevTools).
 * @param graphics the scene's graphics
 * @param assets the project's catalogue
 * @param step 1: the next style; -1: the one before
 * @return the path of the style now active; empty if the project has none
 */
std::string cycleVisualStyle(const facility::Graphics& graphics,
                             const AssetDatabase& assets,
                             int step = 1);

} // namespace sfs
