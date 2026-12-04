#pragma once

#include "engine/core/assets/assetDatabase.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

/** What fillProjectParts() or healModelPrefabs() found and did. */
struct FillPartsReport
{
  /** One prefab whose part fields changed. */
  struct ChangedPrefab
  {
    /** Its path, relative to the project. */
    std::string path;
    /** How many of its fields changed. */
    std::size_t fields = 0;
  };

  /**
   * Every prefab asked for could be read, and each changed one edited (and,
   * when writing, written).
   */
  bool ok = false;
  /** How many prefabs were read. */
  std::size_t prefabs = 0;
  /**
   * How many part fields hold a reference that isn't their part, with nothing
   * in their prefab to fill them from (parts::Filled::lost).
   */
  std::size_t lost = 0;
  /** The prefabs whose part fields changed, in path order. */
  std::vector<ChangedPrefab> changed;
};

/**
 * Writes a prefab's edited text: true if it was written.
 *
 * @param prefab the prefab's record
 * @param text   its file's new text
 */
using PrefabWriter = std::function<bool(const sfs::AssetRecord& prefab,
                                        const std::string& text)>;

/**
 * Fill the [[sfs::part]] fields of a project's prefabs, as the Inspector's
 * Fill Parts does (parts::fillAll()), with the component types registered now
 * (a game's with its module loaded). Each prefab is opened as the editor's
 * prefab tab opens it. A nested instance of another .prefab is left to that
 * prefab's own file.
 *
 * A prefab whose fields change is edited in place: only the changed part
 * values' text is replaced (or inserted, in key order, where the file lacks
 * them), in the editor's style, so its diff is just those values. Every other
 * byte stays as it was: key order, defaults left out, and old component names
 * (renamed when the editor next saves the file). Meshes aren't loaded, but
 * each mesh field keeps its name. Before anything is written, every change
 * must be a part field's, the edited file must read as the file did with just
 * those values changed, and it must open to exactly what was filled; a prefab
 * that fails a check, or whose file doesn't hold a changed value where the
 * editor saves it, is left as it was (logged). What's filled, and what can't
 * be, is logged.
 *
 * With `heal`, only the fields opening the prefab would fill again are
 * (parts::heal()): one whose target is no longer its part, or didn't
 * resolve. A hand-picked part that still fits is kept, so a dry run of it is
 * the check to gate on.
 *
 * @param project the project's folder
 * @param which   "all", or one prefab's path relative to the project
 *                ("prefabs/Door.prefab")
 * @param write   false: a dry run that writes nothing
 * @param heal    heal the fields rather than fill every one again
 * @return what was found and done
 */
FillPartsReport fillProjectParts(const std::filesystem::path& project,
                                 std::string_view which,
                                 bool write,
                                 bool heal = false);

/**
 * The exit code of `SfsEditor --fill-parts` for what it found and did.
 *
 * @param report what fillProjectParts() found and did
 * @param dryRun whether it was a dry run
 * @return 1 if a prefab couldn't be read, edited or (unless dry) written; in
 *         a dry run, 2 if any prefab's part fields would change, or any holds
 *         a reference that isn't its part with nothing to fill it from (so a
 *         check can gate on it); else 0
 */
int fillPartsExitCode(const FillPartsReport& report, bool dryRun);

/**
 * Heal the [[sfs::part]] fields of every prefab that places one of some
 * models (whose file holds a model's "asset:<id>"), as opening the prefab
 * does (parts::heal()), with the models read from their files as they are
 * now: a model file changed. Each changed prefab is edited in place and
 * checked as fillProjectParts() does, then handed to `write`. A nested
 * instance of another .prefab is left to that prefab's own file.
 *
 * @param database the project's catalogue
 * @param models   the models whose files changed
 * @param write    writes an edited prefab
 * @return what was found and done
 */
FillPartsReport healModelPrefabs(const sfs::AssetDatabase& database,
                                 const std::vector<sfs::AssetId>& models,
                                 const PrefabWriter& write);
