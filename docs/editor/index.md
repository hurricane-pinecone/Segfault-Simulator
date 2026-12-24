# Editor

SfsEditor is the engine's editor application. It opens a project folder, and
edits scenes in a docking UI. Any panel can be docked, tabbed, or dragged out
into its own OS window. It edits games of every style, flat 2D, isometric 2D
and 3D (see [Styles: 2D and 3D](#styles-2d-and-3d)), and draws them with the
engine's own renderer, so the viewport looks like the game.

The editor is built with the engine (`ENGINE_BUILD_EDITOR`, on when the engine
is the top-level project). It uses the engine only through its public `sfs::`
package targets.

```bash
SfsEditor <project-folder>
```

## Projects

A project is a folder with a `project.sfsproj` file and standard content folders:

```
MyGame/
  project.sfsproj   # {"formatVersion": 1, "name": "MyGame", "startScene": "scenes/main.scene"}
  scenes/           # *.scene files
  assets/
  scripts/
```

The editor adds `CMakeLists.txt`, `.gitignore` and `.clangd` on the first
build. Build output (`.sfs/`) and exports (`builds/`) stay out of version
control.

**File → New Project** creates this layout. **File → Open Project** opens an
existing one. A project opens on its `main.scene`, or on its first scene if it
has no `main.scene`.

## Scenes

| Command | Effect |
| --- | --- |
| File → New Scene → 3D / 2D Flat / 2D Isometric | A fresh scene in that style, not yet saved: 3D starts with a ground, a cube and a light; 2D with a camera over the plane and a sprite |
| File → Open Scene | Pick from the project's `scenes/` folder |
| File → Save Scene (Ctrl+S) | Save to the current file; a new scene asks for a name |
| File → Save Scene As | Save under a new name in `scenes/` |

Scene files are plain JSON and diff cleanly. See
[Scene files](../runtime/serialization/index.md).

### Unsaved changes, autosave and recovery

A scene with unsaved changes shows a `*` after its name in the window title,
and a dot on its viewport tab (as a prefab tab with changes not yet applied
does). Closing the editor (**File → Exit** or the window's close button),
opening another scene or project, or **New Scene** asks first: **Save**,
**Don't Save** or **Cancel**. A scene that was never saved is named in the same
prompt. Closing the editor also asks about prefab tabs and material tabs with
changes.

Every minute, a scene with unsaved changes is autosaved to
`.sfs/autosave/` in the project (never over its own file). Saving it, or
choosing **Don't Save**, removes the autosave. If the editor stops without
either (a crash, a power cut), opening the project again offers each autosave
newer than its scene's file: **Recover** opens the scene with the autosaved
changes (still unsaved: save to keep them), **Discard** deletes the autosave,
and **Later** keeps them to be offered next time.

Every file the editor writes (scenes, prefabs, materials, `.meta` files, the
project file, scripts) is written to a temporary file beside it first and then
swapped in, so a crash mid-save leaves the old file or the new one, never half
of one.

## Panels

| Panel | Purpose |
| --- | --- |
| Viewport | The scene, with a gizmo on the selection (see below). |
| Hierarchy | The scene's entities, as a tree of parents and children (see below). Click to select; **Ctrl**+click adds or removes a row, **Shift**+click selects every row from the selected one to it (see [Editing several at once](#editing-several-at-once)); double-click, the row's crosshair button or right-click → Focus frames it in the viewport (as F does there), and a double-click also opens or closes a row with children. To rename, click the selected row's name again, press **F2**, or right-click → **Rename**: a box opens over the row (Enter or clicking away keeps it, Esc cancels). New objects open it straight away, so you can type their name. Use the **+** button or right-click empty space to create entities. The filter box narrows the tree to a flat list of matching names, and picking in the viewport opens the selection's parents and scrolls to it. |
| Inspector | The selected entity's name, its tags (as chips, with **+ Add Tag**) and its components, with **Add Component** (with several selected: what they share, edited on all of them). Each field's label is on the left and its value on the right. Settings that don't apply are hidden, such as a Mesh Renderer's emission light settings when none of its materials can glow. It shows what was selected last: an asset selected in the Assets panel shows its settings, and a box selected on the [Architecture board](architecture/index.md#details) shows what its code does, until an entity or asset is selected again. |
| Scene Settings | The scene's systems (yours, and the engine's optional ones such as physics) and services, its **Scene Data** ([scene data](../core/ecs/index.md#scene-data): every type, the engine's and the game's, its fields edited as the Inspector edits a component's), its **Style** (3D, Flat 2D or Isometric 2D), its **Look** (a [visual style](#visual-styles), or its own tone mapping and colour grading), its **Sky & Shadows** (a flat or [physical sky](../runtime/rendering/visual-styles/index.md#physical-sky-and-image-based-lighting), whose atmosphere settings show only when it's physical; and the sun's shadow cascades, whose reach and split show only with more than one), its **Rain** (how rain looks; how hard it rains is the scene's Rain scene data), the game camera, shadows, the viewport's projection and render stats. The scene's light, sky, rain and wind are under Scene Data, each optional: its **Directional Lighting** (the sun by day, the moon by night), **Ambient Lighting** (and the sky colour), a physical sky's **Celestial Bodies** (its sun and moon), **Clouds**, **Rain**, **Wind** and **Shader Globals** (see [Light, sky, wind and global shader parameters](../runtime/rendering/light-and-sky/index.md)); a new scene has a Directional Lighting and an Ambient Lighting, and in 3D a Wind. Celestial Bodies, Clouds and Rain are a 3D scene's: a 2D scene shows them but draws none. |
| Assets | The project's `scenes/`, `scripts/`, `prefabs/` and `assets/` folders: a folder tree, and the open folder's contents (see below). Double-click a scene to open it, a script or other text file to edit it in the Code panel, or anything else to open it in its default app; right-click `scripts` for **New Script**. |
| Code | Neovim, embedded, for editing scripts (see below). |
| Architecture | Your systems, components, events and the rest as boxes, and what each one's code does with the others as arrows, to find your way round a game's code and see what to untangle (see [Architecture board](./architecture/index.md)). It opens from the **Window** menu only, and reads your scripts while it's open. |
| Console | The engine log, a row per line (a message of several lines, such as a build's output, gets a row for each); errors are red and warnings amber. Click a line to select it: **Shift**+click selects every line from the selected one to it, **Ctrl**+click adds or removes one, dragging selects the lines it passes over and **Ctrl+A** selects them all; **Esc** or a click on empty space clears the selection. **Ctrl+C** copies the selected lines as they were logged, one per line. While lines are selected, their full text shows wrapped in a box under the list (drag the bar above it to resize it; a large selection shows its first 64 KB), where any part of it can be selected with the mouse and copied with **Ctrl+C**. Right-click for **Copy**, **Copy All**, **Select All** and **Clear**. It keeps the last 20,000 lines. **Auto-scroll** follows new lines while the list is scrolled to the bottom and nothing is selected. |
| UI Preview | The game UI in the file open in the Code panel, as you write it (see [the UI docs](../runtime/ui/index.md#views-of-your-own-and-the-ui-preview)). Opening a UI file brings its tab to the front (without taking the keyboard from Code); closing the last one goes back to the tab it covered, unless you picked another meanwhile. |

The **Window** menu shows or hides each panel; **Window → Reset Layout** puts
them all back where a new editor has them: the Hierarchy on the left, the
Inspector and UI Preview on the right, the Viewport, Scene Settings and Code
in the middle, and the Console and Assets under them. The Architecture board
is left as it is, since it's only opened when wanted; it opens as a tab beside
the Viewport.

The layout, which panels are open, the panels' own settings and the editor
window's size, place and maximised state are kept between sessions, per user,
in `imgui.ini` in `%APPDATA%\SegfaultSimulator\SfsEditor` on Windows
(`~/.local/share/SegfaultSimulator/SfsEditor` on Linux). Delete it to start
from the default layout. A window that was on a display no longer there opens
on the main one. Set `SFS_EDITOR_SETTINGS_DIR` to keep them in another folder
instead (to try the editor out without changing yours).

## Styles: 2D and 3D

A scene's style is in Scene Settings → **Style**:

| Style | For | Settings |
| --- | --- | --- |
| 3D | A world in metres, seen through a camera you place | none |
| Flat 2D | Sprites on a plane, seen straight on: platformers, top-down games | **Pixels Per Unit**, **Y Runs Down**, **Sort By Y** |
| Isometric 2D | A tile grid seen at an angle | **Pixels Per Unit**, **Tile Pixels**, **Height Pixels** |

Changing it is one undo step, and it's saved with the scene (see
[Styles](../runtime/rendering/styles/index.md)). Only the settings the chosen
style uses show.

In a 2D scene:

- The viewport looks straight down at the game's plane, orthographic.
  Right-drag or middle-drag pans, and the wheel zooms.
- The gizmo moves things across the plane (and, in a flat scene, turns them
  around it); a moved thing keeps its height. With snapping on, moves snap to
  whole pixels (flat) or half tiles (isometric). An isometric sprite always
  faces the view, so it doesn't turn. It works on world transforms, so a
  child moves where it's seen, and with several selected it sits in their
  middle and moves, turns and scales them all.
- The Inspector edits a Transform as the game uses it: **Position** on the
  plane, **Height** above it, **Rotation** (flat only) and **Scale** (negative
  mirrors).
- Clicking a sprite selects it, and a prefab dragged into the viewport lands on
  the plane under the pointer.
- **+ → Sprite** adds an entity with a Sprite component. Pick its **Image**
  (a texture) and **Frame** in the Inspector. A texture's import settings make
  it a sprite sheet (see [Assets](#assets)). The mesh primitives (Cube,
  Sphere...) and the grass brush are a 3D scene's, so they're hidden.
- A **Box Collider 2D** added to a sprite fits itself to the sprite (flat
  scenes); **Fit to Sprite** fits it again.
- Scene Settings hides what only a 3D world has (fog, rain, the grass count),
  and the DirectionalLighting's direction is in the game's own space (see
  [Styles](../runtime/rendering/styles/index.md#lighting-in-2d)).

## Viewport

| Input | Action |
| --- | --- |
| Left-click | Select the entity under the cursor (nothing, if empty space); the first click on a prefab instance selects the whole thing, and a second click reaches into the part actually under the cursor (see [Prefabs](#prefabs)) |
| Left-click, with an entity slot's eyedropper on | Give the entity under the cursor to the slot instead of selecting it (see [Entity references](#entity-references)); Esc puts the eyedropper down |
| Gizmos (toolbar) | Show or hide the overlays below and the gizmo; on while editing, off during Play by default |
| The arrow beside Gizmos → Relationships | Lines from the selection to what its [relationships](#relationships) point at, and from what points at it (off by default) |
| Animate (toolbar, while editing) | Untick it to hold animated materials and grass's wind still while you edit; Play always animates |
| W / E / R | Move / rotate / scale gizmo (also in the viewport toolbar) |
| World / Local (toolbar) | Gizmo axes aligned to the world or to the object |
| Snap (toolbar), or hold Ctrl while dragging | Snap to 0.5 units, 15° or 0.1 scale |
| Right-drag | Orbit (in a 2D scene: pan) |
| Middle-drag, or Shift+right-drag | Pan |
| Wheel | Zoom |
| F | Frame the selection |
| B, or Grass (toolbar), with grass selected | The grass brush (see [Grass](#grass)) |

A 2D scene's viewport is described in [Styles: 2D and 3D](#styles-2d-and-3d).

The selection is outlined, and lights are drawn as small sun icons, so entities
without a mesh can be seen and clicked. These overlays are editor-only: exported
games never draw them, and during Play the viewport hides them so it looks like
the game. Tick **Gizmos** during Play to see them (and move things) anyway; the
editing and Play settings are remembered separately.

## Assets

Everything under `assets/` and `prefabs/` is managed by the project's
[asset database](../core/assets/index.md): each file has a stable id in a
`.meta` file beside it, and the Assets panel keeps the two together.

| Action | Result |
| --- | --- |
| Click an asset | The Inspector shows its kind, path, size and id |
| Move, rename or delete a `.gltf` model | Its `.bin` (the geometry it keeps beside it, not shown in the panel) goes with it, and the paths inside it to its data and textures are updated |
| Drag a file or folder onto a folder (in the tree, the contents or the breadcrumbs) | Moves it, within its project folder (assets and prefabs together) |
| Right-click → Rename, or F2 | Renames it in place; leaving the extension off keeps the old one |
| Right-click → Delete..., or Del | Deletes it (and a folder's contents) after asking; Undo brings it back |
| Right-click → Copy (Ctrl+C), then a folder → Paste (Ctrl+V) | Copies it there (as "Name Copy" where the name's taken) |
| Right-click → Duplicate, or Ctrl+D | A copy beside it |
| Right-click a folder, or empty space → New Folder | Makes "New Folder" with its name ready to type |
| Ctrl+Z / Ctrl+Y (with the Assets panel focused) | Undoes and redoes the panel's file operations |
| Drop files from Explorer onto the editor window | Imports copies into the open folder (or `assets/` itself) |
| Right-click a folder, or empty space → New Material | A material asset to edit in the Inspector |
| Right-click a folder, or empty space → New Material Graph | A material built from nodes; double-click it to edit them |
| Right-click a folder, or empty space → New Visual Style | A [visual style](#visual-styles) to edit in the Inspector |

This works the same in every folder, scripts and scenes too. The project's own
folders (`scenes/`, `scripts/`, `prefabs/`, `assets/`) can't be renamed, moved
or deleted. What a change takes care of depends on the folder:

- **Assets and prefabs** keep their ids: references to them keep working when
  they're moved or renamed, and a deleted one comes back as itself when undone.
  A copy is a new asset with the same import settings.
- **Scripts** keep building: `#include`s of a moved or renamed script are
  rewritten to find it. Renaming a script renames its class (its `.h` and `.cpp`
  together, in code, not in comments or strings); scenes follow when the
  scripts are built. A copied script becomes a class of its own (`NameCopy`).
- **Scenes**: the open scene, and the project's start scene, follow a move or
  rename.

Deleted files wait in the project's `.sfs/trash` until it's next opened, so a
delete can be undone while it's open.

Tiles show previews of textures, materials, models and prefabs. Previews are
drawn in the background and appear as they're ready.

The **status bar** along the bottom of the editor shows what's happening in
the background, each with a progress bar: loading a project (its files are
scanned in the background), checking for changed files (when you come back to
the editor from another app, or press Refresh), loading a scene (its objects come in over a few
frames), loading models (they appear as they load), building scripts and making
previews. It reads *Ready* when nothing is. The editor's panels appear straight
away and stay responsive while all of this happens; saving, Play or an edit
during a scene's loading waits for the rest of it first.

Models (`.glb`, `.gltf`) appear in a Mesh Renderer's **Mesh** list, under
*Assets*; picking one loads it. The scene refers to it by id, so it stays
attached when the file is moved or renamed.

Selecting a texture shows its import settings in the Inspector: **Filter**
(Smooth, or Pixel Art for crisp texels), **Sprite Sheet**, with its
**Frame Size**, to use it as a grid of sprite frames, numbered across then
down from the top left, and **Pixels Per Unit**: how big it is drawn as a
sprite (0 leaves it to the scene). They're saved in its `.meta` and show straight away
(see [Sprites & sprite sheets](../runtime/rendering/sprites/index.md)).

Selecting a material asset (`.mat`) edits it in the Inspector: base colour,
texture, tiling and offset (how often the texture repeats, and where it
starts), metal, roughness, a normal map (bumps the light catches; the bluish
image that comes with many textures) with its strength, and transparency, and
its **Variants**: other materials to draw instead under a
[visual style](#visual-styles)'s tag. Every change is saved and shows in
the scene straight away.

For a look those settings can't make (patterns, masks, glows, textures blended
together), build the material from nodes instead: see
[Material graphs](./material-graphs/index.md).

A Mesh Renderer lists its mesh's **Materials**, one slot per section (a model
has one per material it was made with). Each slot shows the mesh's own
material until you pick a material asset for it.

A slot with a material asset in it has two icons beside it, as a script field
does:

- **Edit** (the pencil) opens a node-graph material in the node editor. A
  standard material is shown in the Inspector instead, where its fields are,
  along with **Convert to Node Graph**.
- **Find** (the target) shows the material highlighted in the Assets panel,
  leaving the Inspector on the object.

To texture something, drag a texture from the Assets panel onto it in the
viewport (onto the part you want, for a model with several materials), or
onto a slot in the Inspector. That makes a material for the texture in
`materials/` (or reuses the one it made before) and puts it in the slot.
Dragging a material works the same way.

A model's own materials live inside its file. To change one (make the house's
roof red, say), right-click its slot → **Extract to Edit**: that saves it,
with its textures, as a material asset in `materials/` and uses it there.

Commit the `.meta` files along with the assets. A file moved outside the
editor without its `.meta` gets a new id.

### Files changed outside the editor

When you come back to the editor from another app (or press Refresh), the
Assets panel reads its folders again and finds the files changed meanwhile,
by their modified time. Each is read again:

- a **model**: the prefabs placing it have their [part fields](#entity-references)
  healed, and the scenes read the model again the next time they need it;
- a **scriptable object** (`.asset`): its values are reloaded in place, so
  whatever refers to it sees the new ones;
- a **prefab**: the open scenes showing it reload it, keeping their own
  changes (as after an Apply). A prefab's own tab reloads too, unless it has
  changes of its own.

During Play, changed files are read again once you stop.

## Prefabs

A prefab is a reusable object (or branch of objects) saved as an asset; the
scene places copies of it, and editing the prefab updates every copy.

| Action | Result |
| --- | --- |
| Drag an object from the Hierarchy into the Assets panel, or right-click it → Create Prefab | Saves it, and everything under it, as a `.prefab`; the object becomes a copy of it |
| Drag a prefab (or a model) into the viewport | Places a copy where the pointer meets a surface or the ground (in a 2D scene, the plane) |
| Drag a prefab onto a Hierarchy row, or below the list | Places a copy under that object, or at the top |
| Double-click a prefab, or Edit in the Inspector | Opens the prefab in its own viewport tab, named after it |
| **Apply** on a prefab's tab (or Ctrl+S there) | Writes the prefab; every copy updates, except where a copy changed something itself |

A prefab's tab shows it alone, on a floor grid (metre lines, every tenth
stronger, the X axis red and Y green). The tab you last clicked is the one being
edited: the Hierarchy, Inspector and undo follow it, and each tab keeps its own
selection, undo history and Hierarchy scroll. Unapplied changes put a dot on the
tab (and undoing back to what was applied takes it off again); closing it then
asks whether to apply them. Play always plays the scene.

Clicking a copy in the viewport selects the whole instance, its outermost
root, even if the part under the cursor is deep inside it (a mesh nested in a
prefab within a prefab): that's the thing you placed. Clicking again, once
it (or a part of it) is already selected, reaches in and selects the actual
part under the cursor, so a second click gets at what's inside.

Copies show in sage in the Hierarchy (their parts a little softer). Changing a
copy (moving it, a tint, a material, a script value, adding or deleting
objects in it) is kept as that copy's own: changed fields get a sage bar in the
Inspector, and right-click → Revert to Prefab drops one (a list as a whole, a
struct's fields one by one: see [Enums, structs and lists](#enums-structs-and-lists)). On a copy's root,
**Apply** writes its changes into the prefab (every copy takes them, except
where another copy changed the same thing), and **Revert** drops them all
(except where it's placed).

Prefabs can contain other prefabs. A model placed in the scene is a prefab of
its own node tree (so a part can be animated or given a script), but can't be
changed itself: make a prefab containing it (a `Windmill.prefab` holding the
windmill model, say) to keep changes. Changes to a model's nodes follow them by name,
so reordering the nodes in Blender moves nothing; renaming one leaves its old
changes unused but kept (see
[Model node ids](../runtime/serialization/index.md#model-node-ids)).

Selecting a model's node shows its id and name path, dimmed, under its name
(with a warning when siblings share its name: their ids then follow their
order in the file). An instance root with changes its prefab no longer has
lists them under **Unused overrides**, each with:

- **Reattach to...**: pick the entity it's meant for, and the change moves
  there. When a node was renamed in the source file, type its old name in
  **Renamed from** and pick the node as it's named now: the changes of that
  node and of every node below it move at once (their old ids are worked out
  from the new name paths with the old name put back).
- **Remove**: drop it.

Both are undoable. A nested instance's unused changes belong to the prefab
holding it: reattach them in that prefab's tab.

Prefabs and scenes saved by an older engine name model nodes by their place in
the file. They still load onto the same nodes; to upgrade a whole project's
files at once:

```
SfsEditor --upgrade-node-ids <project-folder> [--check]
SfsEditor --list-node-ids <model-file>
```

The first checks every change before writing anything (`--check` only
checks); the second lists a model's nodes with their ids.

## Entity references

A component field of type `sfs::Entity` (or `std::vector<sfs::Entity>`) names
another entity: a machine's arm, the door a switch opens (see
[Field types](../core/reflection/index.md#field-types)). The Inspector shows it
as a slot: the target's name and, dimmed, where it is.

| Action | Result |
| --- | --- |
| Drag an entity from the Hierarchy onto the slot | Sets it (a tooltip says why when it can't be named) |
| The target button beside it | A picker: the part matches first, then the prefab's or instance's entities as a tree and, in a scene, the whole scene, with a search box |
| The eyedropper beside it (while editing) | The next click on an entity in the viewport sets it (as a click there would select it: an instance's root, or a part of the instance the slot's entity is in); the viewport says what's under the cursor, or why the slot won't take it. Esc, or the eyedropper again, cancels |
| Click the name | Selects the target |
| **x** | Clears it |

A list has a row per item, each with its own **x**, and **+** to add one;
drag an item's handle to move it, or click it for its menu (see
[Enums, structs and lists](#enums-structs-and-lists)). Every change is an undo
step. In a prefab's tab a reference can only name the
prefab's own entities (a prefab can't point outside itself); in a scene, any
entity. References are saved as paths (see
[Entity references](../runtime/serialization/index.md#entity-references)), so
each copy of a prefab names its own parts, and undo, duplicating and reverting
keep them.

A reference whose saved target is gone (a model node renamed in its source
file) shows **Missing (was ...)** until it's set or cleared; its saved value is
kept until then.

**Parts.** A field marked `[[sfs::part(...)]]` is filled with its entity's
model parts. A part is a node matching a name (a glob for a list, such as
`"blade-*"`, ignoring Blender's `.001` copy numbers), a node carrying a
component (`[[sfs::part(GunComponent)]]`: every gun, whatever it's
called), or, given both (`[[sfs::part("light-*", SocketComponent)]]`), a node
matching both:

```cpp
struct [[sfs::component]] Turret
{
  [[sfs::part("handle")]] sfs::Entity handle;               // the node named "handle"
  [[sfs::part(GunComponent)]] std::vector<sfs::Entity> guns; // every node with a GunComponent
  [[sfs::part("lamp-*", LightComponent)]] std::vector<sfs::Entity> lamps;
};
```

Include the header of a component you name: the code generated for yours uses
the type. Nothing else in the file may use it, so mark the include `// IWYU
pragma: keep`.

Parts are looked for in order below the field's entity. If none are there,
the search widens to the whole prefab its references are named from (the
instance it's part of, or a prefab tab's root), so a component on one node can
name parts elsewhere in the model; parts below the entity always win, and the
entity itself is never its own part. Widening applies to every part field: a
part that only some nodes have of their own (a lamp without its own lens) is
filled with another node's, so give such a node its part, or set the field by
hand. A plain entity in a scene, in no instance, isn't widened. One field takes
the first part (warned when there are several), a list every one. It's
filled:

- when the component is added (its empty fields);
- by right-click on the component → **Fill Parts** (every part field, again);
- when a prefab is opened or applied: a part field whose target is no longer
  its part (renamed in the model, set by hand to a node named otherwise, or
  lacking the component), or whose saved target didn't resolve, is filled
  again and logged. It's an undo step, so the prefab's tab then has changes to
  apply. One whose part is gone keeps its value, with a warning; an empty one
  stays empty;
- when a model file changes on disk (see [Files changed outside the
  editor](#files-changed-outside-the-editor)): every prefab that places the
  model is healed as above, with the model as its file now is, and a changed
  prefab is edited in place (as `--fill-parts` does) and reloaded in the open
  scenes. The scenes read the model's file again the next time they need it.
  This waits until the game module is loaded, since the part fields are its
  components'.

Parts are never filled while the game runs: what's filled is saved, and loads
as an authored reference. In development, loading a part reference whose
target isn't its part (by name or by component) logs a warning once per
prefab and field. Without the editor's window, the same filling runs over a
project's prefabs (it builds and loads the game module first):

```
SfsEditor --fill-parts <project-folder> <prefab|all> [--heal] [--dry-run]
```

`<prefab>` is a path from the project folder (`prefabs/Door.prefab`). A
prefab whose fields change is edited in place: only the part values' text is
replaced (or added, in the editor's key order, where the file has none), so
its diff is just those values. Every other byte stays as it was: its key
order, the defaults it leaves out, and any old component names (the editor
renames those when it next saves the file). Meshes aren't loaded, but each
mesh field keeps its name, so a model's nodes don't read as overridden. Before
an edited file is written, it must change only part fields, read as the file
did with just those values changed, and open to exactly what was filled; one
that doesn't, or whose file doesn't hold a changed value where the editor
saves it (a hand-edited file naming model nodes another way), is left as it
was and reported. A nested instance of another prefab is
left to that prefab's own file. `--heal` fills only the fields opening the
prefab would fill again (no longer their part, or unresolved), keeping a
hand-picked part that still fits. `--dry-run` writes no prefab, but the game
module is still built, into the project's `.sfs/build`. Any other argument is
refused.

The exit code is 1 if a prefab couldn't be read, edited or written. A dry run
exits with 2 if any prefab's part fields would change, or any part field holds
a reference that isn't its part with nothing in its prefab to fill it from (an
empty field with no part is fine: an optional part), so a CI check can run
`--fill-parts <project> all --heal --dry-run` to catch prefabs left stale by a
changed model or a changed `part(...)`, without failing on hand picks.
Otherwise it's 0.

## Relationships

A [relationship](../core/relationships/index.md) links its source to a target:
a Rider is Mounted On a Mount, a Guard is a Member Of a Team. The Inspector
lists the selected entity's relationships in the **Relationships** section,
under the Tags row: a row per relationship, labelled with its type, its target
in the same slot as an [entity reference](#entity-references) (drag from the
Hierarchy, the picker, the eyedropper; click the name to select the target).
Its **x** removes the relationship. A relationship with data (a Member Of's
Rank) folds open to show its fields, edited as a component's.

**+ Add Relationship** lists the relationship types, grouped by module with a
search box. A relationship can't exist without a target, so picking one adds a
row with its target picker open; it's added once a target is set (its **x**
drops it unset). Picking a type the entity already has opens its row's picker:
an entity has one target per type, so setting another replaces it. Add
Component doesn't list relationship types.

A target the slot can't take is refused, saying why as you drag it there,
hover it in the picker, or point at it with the eyedropper: an entity gone,
one in another scene, the entity itself, one outside a prefab in its tab, or,
for a `one_to_one` type, a target another source already has ("Mount already
has a Mounted On from Rider 2").

A relationship whose saved target didn't load (a model node renamed, an
entity deleted elsewhere, or a `one_to_one` target already taken) is kept and
saved back as it was. Its row shows **Missing (was ...)**: set a target to
relate it again with its saved data, or its **x** forgets it.

**Linked from**, under the section, lists the entities whose relationships
point at the selected one, each with the relationship's type; click one to
select it. It's shown only when something points at the entity.

- **Several selected:** a row shows for a type they all have, its target
  **Mixed** where theirs differ. Setting the target sets it on all of them as
  one undo step, relatively as an entity reference is (each copy of a prefab
  gets its own part). A `one_to_one` type refuses a target for more than one.
  Linked from is hidden.
- **Prefab instances:** a relationship an instance adds or retargets is drawn
  in the override colour; right-click it → **Revert to Prefab**.
- **Play:** rows and Linked from show what the game has now, read-only, the
  game's runtime-only (`hidden`) types among them, greyed and marked
  "(runtime)". The game keeps what depends on a relationship in step with it,
  so it isn't edited by hand while playing.
- **Viewport:** the arrow beside **Gizmos** → **Relationships** draws a line
  from the selection to each of its targets, and a dimmer one from each of its
  sources, each type in its own colour; hover a line for its type's name. It
  shows in Play too, while gizmos are on.
- **Deleting:** deleting a target applies its relationships' policies: the
  sources of a `remove` type lose the relationship, and those of a `delete`
  type go too, each with everything below it. When a delete would take other entities with it, the editor
  asks first, naming them: "Deleting Turret also deletes 3 entities that
  depend on it (Fired By)". The whole delete is one undo step.

Relationships are saved on their source, with their target named as an entity
reference is (see
[Relationships](../runtime/serialization/index.md#relationships)), so undo,
duplicating, copies of prefabs and reverting an instance keep them: in a
duplicated branch, a relationship between its entities points at the copies.

## Animated characters

A rigged model (a `.glb` with a skin and animations, from Blender or Mixamo)
comes in with its joints as entities, and the Inspector lists its clips when
the model is selected in the Assets panel. To animate a placed copy, add an
**Animator** to its root (Add Component → Animator) and pick a **Clip**. While
editing, the viewport shows the clip's pose at **Time** (drag it to scrub) and
**Play** beside *Preview* plays it without entering Play mode; Stop puts the
time back. Nothing is changed on the joints until the game plays, so scrubbing
doesn't mark the copy as changed from its prefab. See
[Skeletal animation](../runtime/animation/index.md).

## Parents and children

Any entity can be the child of another, and moves, turns and scales with it
(see [Parents & children](../core/hierarchy/index.md)). In the Hierarchy:

| Action | Result |
| --- | --- |
| Click a row | Selects it, when the mouse is released (a drag from a row, to drop it on another or into a reference slot, leaves the selection as it is) |
| Drag an entity onto another | It becomes that entity's child, staying where it is in the world |
| Drag an entity onto the empty space below the list | It becomes a root, staying where it is |
| Right-click → Create Child | A new entity under this one, at its origin |
| Right-click → Unparent | It becomes a root, staying where it is |
| Right-click → Delete, or Del | Deletes it and everything below it (everything selected) |
| Ctrl+D | Duplicates it and everything below it, beside the original (each selected one) |

The Inspector shows a child's transform relative to its parent, and says which
parent. The viewport gizmo works in world space. An empty entity makes a good
folder: its children keep their places when it sits at the origin.

## The game camera

The viewport is the editor's own view: looking around while editing never moves
the game's camera. The game sees through a **camera entity** instead, an entity
with a Camera component (see
[Camera entities](../runtime/rendering/meshes-and-lighting/index.md#camera-entities)):

- **+ → Camera** adds one, looking the way the viewport is looking (in a 2D
  scene: an orthographic camera over the middle of the view, as tall as it).
- **Edit → Align With View** (Ctrl+Shift+F) moves the selection to the
  viewport's view, to re-aim a camera.
- **Edit → Align View With Selected** looks through the selection, to see what
  a camera sees.
- Cameras are drawn in the viewport as outlines of what they see. The game
  camera is drawn brighter.
- Scene Settings names the game camera: the first active one.
- Bloom and **Depth Of Field** are the camera's, in the Inspector, with
  their settings showing only while they're on. The viewport shows the game
  camera's while you look around. Depth of field is then focused on the
  viewport's orbit target.

Play and exported games see through the game camera, and scripts move it by
moving its entity. A scene without one starts from the viewport's view as last
saved, as before.

## Editing several at once

Select several objects with **Ctrl**+click (add or remove one) or **Shift**+click
(a range) in the Hierarchy, or **Ctrl**+click in the viewport. They're all
outlined, the one clicked last a little bolder.

- The **Inspector** shows the components they all have, and the fields of a
  script they all run. Changing a field sets
  it on every one of them. A field whose values differ between them is dimmed
  until you set it. **Add Component** adds one to each that hasn't one, and
  right-click → **Remove Component** removes it from them all; tags the same,
  with **+ Add Tag** and a chip's **x**. Each of these is one undo step.
- An **entity reference** set on several is set relatively: a target in the
  first one's own prefab copy becomes the same part of each one's copy (each
  crane gets its own arm), and any other target (an entity of the scene
  itself) is the same entity for all. Where a copy has no such part, its field
  is left as it was (logged). Clearing one, or a list's item, clears the saved
  value a **Missing** reference keeps on each of them too, and a Missing
  reference shows as differing from an empty one.
- The **gizmo** sits in the middle of them (the average of where they are).
  Moving it moves them all as far; rotating or scaling it turns or scales
  each one as much, about its own origin. To turn a set of objects about
  their shared middle instead, put them under one parent and turn that.
- **Relationships** shared by all of them show a row each, set on all of them
  at once (see [Relationships](#relationships)).
- **Delete** and **Duplicate** work on all of them.

To give every wheel of a vehicle a Grass Bender, for example, select the wheels
and add it once.

## Undo and editing

Every scene edit can be undone: inspector fields, gizmo moves, creating,
duplicating and deleting entities, adding and removing components, and game
systems. A whole drag is one step. Undo leaves the viewport's view where it is and
restores the selection.

| Command | Shortcut |
| --- | --- |
| Edit → Undo / Redo | Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z) |
| Edit → Duplicate | Ctrl+D |
| Edit → Delete | Del |
| Edit → Align With View | Ctrl+Shift+F |

The Edit menu and these keys belong to the panel used last. They edit the
scene only from a panel that edits it: the Viewport, Hierarchy, Inspector or
Scene Settings. While the Assets panel was the last panel used, they work on
its file operations instead (see [Assets](#assets)), and in a material's tab on
its graph. From a panel that only shows things (the Console, the Code panel,
the UI Preview, the [Architecture board](architecture/index.md)) they do
nothing, and the Edit menu's commands are greyed out; the Console's own
Ctrl+A and Ctrl+C select and copy its lines. History is cleared
when another scene is opened. Edits made while playing aren't
recorded, because Stop discards them anyway. The history keeps up to 200
steps, and fewer for a big scene: the oldest steps go once their snapshots
pass 256 MB.

The inspector is generated from [reflection](../core/reflection/index.md). Every
reflected component gets an editor built from its fields and attributes, so a
component you write appears in **Add Component** with no editor code.

### Enums, structs and lists

Fields holding [value types](../core/reflection/index.md#value-types-enums-sets-structs-and-lists)
get these widgets, wherever they are (components, scene data, scriptable
objects, script fields) and however deep they nest:

| Field | In the Inspector |
| --- | --- |
| An enum | A dropdown of its values, each once by its display name (`FrontDoor` reads "Front Door"; an alias kept for an old name isn't listed). A value no enumerator names shows as its number. |
| `sfs::EnumSet<E>` | A dropdown with a checkbox per value. Closed, it reads the values set ("Inward, Outward"), **None** or **All**. |
| A struct | A row with a fold arrow; opened, its fields as indented rows below it. |
| A list | A row per item, the field's label on the first, then **+** to add one at the end. Each item has a handle at its start and an **x** at its end. |
| An array (`std::array<T, N>`) | N rows, one per item, the field's label on the first: no handle, **x** or **+**, as its length and slots are fixed. |
| `sfs::PrefabRef` | A dropdown of the project's prefabs, then its models, each by name (the path in its tooltip), or **None**. Drop a prefab or a model from the Assets panel on it to set it. A prefab that's gone reads **Missing**. |

A list item's handle does the rest:

- **Drag** it onto another item's row to move it there.
- **Click** it for a menu: **Duplicate** (a copy after it), **Insert Above**
  (a new item before it), **Move Up**, **Move Down** and **Remove**.

Each add, remove, move or duplicate is one undo step, as is each edit of an
item. An item that's a struct is a fold row labelled with the struct's first
text field (else "Item 0", "Item 1", ...), opening to its fields. A small
struct (two or three fields, each a number, vector, plain text, enum, set,
asset reference or prefab reference) is shown on its item's row instead, its fields side by side,
each named in its tooltip: a scene's global shader parameters are a name and
a value this way. A long list of one-row items draws only the rows in view.
Lists of entity references and of scriptable objects work the same way. With
several entities selected, editing a list sets the whole list on all of them.

On a prefab copy, a list (or an array) the copy changed is overridden whole: its rows get
the sage bar, and **Revert to Prefab** brings back the prefab's list. A struct
is overridden field by field: each field the copy changed gets the bar and
reverts alone, and the struct's own row (which gets the bar too) reverts all
of its fields. See [Scene files](../runtime/serialization/index.md) for how
each is saved.

A [tag](../core/reflection/index.md#tags) (a component with no data, such as
Solid Object) isn't a section: it's a chip in the **Tags** row under the name,
its **x** removing it, drawn in the override colour when a prefab instance adds
it. **+ Add Tag** lists only tags, and **Add Component** only the other
components (not relationships: see [Relationships](#relationships)), both
grouped by module with a search box. On a prefab instance a tag is overridden
like any component: adding one saves `"DoorPanel": {}` in its `$overrides`, and
removing one of the prefab's saves `null`.

## Code panel

The Code panel is a real Neovim, embedded: the editor starts `nvim --embed` and
draws its screen in the panel, so everything Neovim does works there. New
scripts, and scripts double-clicked in **Assets**, open in it. While it has
focus it gets the whole keyboard, editor shortcuts included: Ctrl+S saves the
file, not the scene.

Nothing needs installing: the editor ships Neovim and the tools its config
uses in `tools/` beside the executable, with each one's licence:

| Tool | Version | What for |
| --- | --- | --- |
| [Neovim](https://neovim.io) | 0.12.6 | The panel itself |
| [ripgrep](https://github.com/BurntSushi/ripgrep) | 15.2.0 | Live search in the file picker, and find and replace across files |
| [clangd](https://clangd.llvm.org) | 23.1.0 | C++ language server: go to definition, completion, diagnostics, rename |

The panel starts the shipped Neovim with the shipped tools first on its
`PATH`, so your own config finds them too (anything else on your `PATH` stays
visible after them). Release builds ship them; turn it off with
`-DSFS_EDITOR_BUNDLE_TOOLS=OFF` (to build offline, say), and debug builds leave
it off by default: the panel then uses `nvim`, `rg` and `clangd` from your
`PATH`, and logs that it does. `editor/tools/VENDORED.md` lists the pinned
releases and their hashes, and how to update them.

A Windows editor cross-built from WSL (the engine's own development setup)
runs Neovim where the game module builds instead: in WSL, with your WSL setup.
There Neovim 0.11 or later, ripgrep and clangd come from WSL's `PATH`, and
nothing is shipped.

The toolbar picks the configuration (applied on **Restart**):

| Config | Starts Neovim with |
| --- | --- |
| Auto (default) | Your own config (`~/.config/nvim`) if you have one, otherwise the engine's |
| Engine config | The engine's, kept apart from yours (its own config and data folders) |
| Your config | Your own config |

The engine's config is `editor/nvim/init.lua`, shipped next to the editor
executable. It is small: no plugin manager, 2-space indents, and
C++ support through Neovim's built-in LSP client with `clangd`.
That gives go to definition (`gd`), hover (`K`), completion, diagnostics
(`Space d` shows the one under the cursor), rename (`grn`, or `Space c r`: the
symbol everywhere clangd knows it) and code actions (`gra`, or `Space c a`);
`Space h` switches between header and source. Beside clangd it runs
[sfs-lsp](sfs-lsp/index.md), the engine's own checks: completion and docs for
`[[sfs::...]]` attributes, sfs-codegen's warnings as you type, and lints of the
SFS API with their fixes.

It brings a few modules of [mini.nvim](https://github.com/nvim-mini/mini.nvim)
(v0.18.0, MIT), shipped beside it rather than downloaded:

| Module | What it does | Keys |
| --- | --- | --- |
| mini.pick | Finds files and searches text in the project's `scripts/` folder (live search with ripgrep; without it, it asks for the pattern first) | `Space Space` / `Space f f` find files, `Space /` / `Space s g` search, `Space ,` / `Space f b` open buffers, `Space s h` help, `Space s R` the last picker again |
| mini.files | A file explorer: columns of folders, with a preview; edit the listing to create, rename or delete, then `=` to apply | `Space e`, at the current file; `Enter` or `l` opens, `h` goes out, `q` closes |
| mini.clue | After a short pause on a prefix (`Space`, `g`, `z`, `[`, `]`, marks, registers, `Ctrl+W`), shows the keys that can follow | |
| mini.icons | File-type icons in the pickers and the explorer, when the panel's font draws them | |
| mini.hues | Makes the colour scheme | |

And [grug-far.nvim](https://github.com/MagicDuck/grug-far.nvim) (1.6.80, MIT),
also shipped beside it, for find and replace across files: a buffer with the
search, the replacement, a files filter and flags, every match previewed with
its change, applied all at once or one by one. It searches with ripgrep (in
WSL, install it there: without it, `Space s r` says so). `Space s r` opens it on the project's `scripts/` folder (in
visual mode, searching for the selection), `Space s b` on the current file.
For a C++ symbol, prefer `Space c r`: it renames only that symbol, not the
same text elsewhere.

The colour scheme, `sfs` (`editor/nvim/colors/sfs.lua`), is made from the
editor's own colours, so the panel reads as part of the editor: its charcoal
panel and popup greys behind the text and the floating windows, the title-bar
grey for the status line, and sage for the cursor line number, keywords,
selections and the current match in a picker. Syntax colours are soft pastels
around them. `Ctrl+S` saves.

The editor sets `SFS_LSP` to the `sfs-lsp` that matches its engine for every
config, so your own config can start it too: see
[sfs-lsp in Neovim](sfs-lsp/index.md#neovim) for the lines to add.

The editor sets `g:sfs_editor = 1` before any config runs, so your own config
can check `vim.g.sfs_editor` and leave out what an embedded editor doesn't need
(a dashboard, a file finder):

```lua
if vim.g.sfs_editor then
  -- inside SfsEditor
end
```

With your own config in Auto mode, finding files and searching text look only
in the project's `scripts/` folder (not assets or builds): `Space f f` and
`Space Space` find files (with Telescope if you have it), `Space s g` and
`Space /` search (with LazyVim's picker, else Snacks or Telescope). Set
`vim.g.sfs_scripts_pickers = false` in your config to keep your own.

Projects carry a `.clangd` that points clangd at the game module's compile
database (each build links it at `.sfs/compile_commands.json`), so clangd finds
the engine headers with any config, in any editor. It also turns off clang's
unknown-attribute warnings, which `[[sfs::...]]` would set off; sfs-lsp checks
attributes instead.

The panel draws with [Departure Mono](https://departuremono.com) (1.500, SIL
Open Font License), a pixel font shipped with the editor in `fonts/` beside the
executable. A pixel font is only crisp at whole multiples of its design size,
11 px, so the panel's size snaps to them (at the editor's scale): Ctrl+wheel
steps from one to the next. Glyphs Departure Mono lacks come from an installed
coding font (Cascadia Mono or Consolas on Windows, DejaVu Sans Mono on Linux, or
an installed Nerd Font Mono).

File-type icons come from Symbols Nerd Font Mono (Nerd Fonts 3.5.1, MIT; its
`README.md` lists the icon sets' own licences), also shipped in `fonts/`. It is
merged into the panel's font, whichever that is, scaled to one character cell,
so icons never change the grid's line height or column width. The editor tells
Neovim (`g:sfs_icons = 1`), and the engine's config then shows icons; your own
config can check it too. The editor's text drawing reaches only the first
65,536 code points, so the shipped mini.icons has its Material Design icons,
which lie beyond, taken out (`scripts/stripMiniIcons.py`), and the engine's
config names Nerd Font icons for the common file types.

Set `SFS_EDITOR_CODE_FONT` to a `.ttf` or `.otf` file to use another font
(drawn at any size, with the icons still merged in). Without Departure Mono,
the panel falls back to an installed Nerd Font Mono, then Cascadia Mono or
Consolas on Windows and DejaVu Sans Mono on Linux, then the UI font. The size
and the config choice are saved with the editor layout.

## Scripts and Play

**Scripts → New ...** creates GameObject scripts, systems and components from
templates. **Play** (Ctrl+P) builds them into the project's game module and runs
the scene, and **Stop** restores it. See [Game scripts](scripting/index.md).

While playing, the Viewport takes focus as the game starts, so the game has the
keyboard straight away; click another panel to type there instead. The game
gets mouse clicks and the wheel only while the pointer is over its view, so
scrolling the Hierarchy or Inspector never zooms the game's camera.

Saving a script in the Code panel rebuilds the game module in the background
(so does coming back to the editor after changing scripts elsewhere); the
status bar shows the build. When it loads, fields you renamed, added or removed
are handled for you:

- **Renamed**: saved values follow the new name, in the open scenes and their
  undo history and in every scene and prefab file. A rename is a field that's
  gone while a new one of the same kind appeared in its place (the same
  position, or the only such pair), e.g. `float degreesPerSecond` becoming
  `float speed`.
- **Added**: everything gets the field's default from the code.
- **Removed**: its saved values are dropped from the scenes and files.

- **A script, component or system renamed** (its class and file, say `Spin`
  to `Spinner`): scenes and prefabs follow it too, when the new one has the
  same fields as the old, or it's the only one of its kind gone and the only
  one new.

Changing a field's kind (say `float` to `glm::vec3`) along with its name counts
as removing one field and adding another.

If the engine has changed since the project's game module was built, opening
the project rebuilds the module before loading it (an old module may not match
the engine and could crash it).

## Exporting a game

**File → Export Game...** builds the scripts and writes a playable copy of the
game into a folder (by default the project's `builds/<platform>/`). Choose the
**start scene** the game opens on; it's saved with the project. Exporting first
saves the open scene and applies any prefab tabs with changes, so the game has
everything as you're editing it. The folder can be zipped and handed to anyone,
with no editor or engine install needed:

```
builds/windows/
  MyGame.exe          the engine's player (SfsPlayer), named after the game
  *.dll               engine and runtime libraries
  MyGame.dll          the game module (your scripts)
  scenes/  assets/    the project's content
  game.json           what to load: module, start scene, window size
```

The exported game plays the start scene exactly as **Play** does: same scene
setup, same scripts and game systems, with no editor UI. It sees through the
scene's [game camera](#the-game-camera). If it can't start (a missing file, a module
that fails to load), it says so in a message box, naming its log file.

The game writes its log to `log.txt` in its own folder for user files, named
after the game: `%APPDATA%\SegfaultSimulator\<game>\` on Windows,
`~/.local/share/SegfaultSimulator/<game>/` on Linux (the game's own folder may
not be writable, e.g. under Program Files). The previous run's log is kept as
`log.prev.txt`. On Windows the game opens no console window; started from a
terminal, it logs there too. Release builds log from INFO up, debug builds
everything; a message repeated many times in a row is written once with a
count. The file is written by a thread of its own (a line logged is only
queued, so a frame never waits on the disk): at least every second, soon after
a warning, and an error is on disk before its call returns.

On x86-64 the engine's 3D physics is built for AVX2 (a CPU from about 2013 on):
on an older processor the game says so in a message box instead of crashing.

Export replaces the folder's contents, so it only writes into an empty folder
or a previous export (one with a `game.json`). It never overwrites anything
else.

**Development build** makes an export for trying the game out rather than
shipping it: its development keys work (**F8** / **Shift+F8** switch between
the project's [visual styles](#visual-styles)), as in Play. Its `game.json`
says `"development": true`; leave it off for a game you hand out.

Exports can also be made without opening the editor, e.g. from a script or CI:

```
SfsEditor --export [--development] <project-folder> [output-folder]
```

A Windows editor exports Windows games. A Linux export is the game plus the
engine's libraries; system libraries (SDL and the rest) must be installed where
it runs.

### Web

There's no **File → Export Game** for the web, since the editor itself doesn't
run in a browser. A web build instead comes from a CMake function,
`sfs_add_web_game`, run as part of building the engine for the web:

```cmake
sfs_add_web_game(MyGame
    PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/MyGame" # your project folder
    HINT "WASD to move, Space to jump")          # a line shown under the game
```

This needs the engine itself built for the web (with Emscripten) and a host
`sfs-codegen`, built as part of a normal desktop build, since reflection can't
run in the web toolchain: pass it as
`-DSFS_CODEGEN_EXECUTABLE=<desktop-build>/bin/sfs-codegen`. Your project's
`scripts/` are compiled straight into the resulting page, since there's
nothing to load a game module from once it's running, and its `scenes/`,
`assets/` and `prefabs/` are packed in alongside the engine's own assets.
`WIDTH` and `HEIGHT` (default 1280 by 720) set the canvas's size and aspect
ratio, and `OUTPUT_DIR` picks where the site is written (by default
`bin/<target>` in the build folder).

The result is a static site, `index.html` and its `.js`, `.wasm` and `.data`
beside it, that plays the project's start scene exactly like an exported
desktop build. Serve the folder over HTTP (opening the file directly won't
work) to a browser with WebGPU; see [Render
backends](../runtime/rendering/backends/index.md#webgpurenderbackend) for which
ones qualify. A service worker ships alongside it that turns on the headers
threads need (`coi-serviceworker.js`), so it still works on a host, such as
GitHub Pages, that doesn't send them itself. An error that would otherwise
crash the page (an exception escaping a frame) stops the game and logs what
it was to the browser console instead of leaving the page frozen with no clue
why.

## Visual styles

A visual style (a `.style` asset) is a whole look for a scene: tone mapping
and colour grading, how strong and what colour the sun and the ambient light
are against the scene's own, bloom, shadow softness and cascades, the
sky (e.g. a physical one, with image-based lighting), and which material
variants draw. Keep several (say *Cozy* and *Realistic*) and switch between
them to compare. See
[Visual styles & grading](../runtime/rendering/visual-styles/index.md) for
what each setting does.

- **Make one**: right-click a folder in Assets → **New Visual Style**.
- **Use one**: Scene Settings → **Look** → **Visual Style** (one undo step,
  saved with the scene). **None** means the scene's own look, whose tone
  mapping and grading are edited right there.
- **Edit one**: select it in Assets (or **Edit Style** in Scene Settings). The
  Inspector shows every field; each change is saved, and shows in the scene
  at once if the scene uses that style (**Use in Scene** otherwise). Under
  **Replaces The Scene's**, each of Bloom, Shadow Softness, **Shadow
  Cascades** (with their distance and split) and **Sky** is ticked on to
  stand in for the scene's own.
- **Material variants**: a selected material's **Variants** section maps a
  style's tag (its **Material Variant**, e.g. `realistic`) to another material
  to draw instead while that style is on. Works for grass materials too.
- **While playing**: **F8** switches to the next style in the project,
  **Shift+F8** the one before (also in debug players and development
  builds).

## Grass

Add a **Grass** component to anything with a Mesh Renderer, such as a plane, a
terrain or a hillside model, and grass grows on every part of it that faces up.
The blades are real geometry, curved and tapering, varied in height and tone.
They sway in the scene's wind, and flatten where things move through them.

| Setting | What it does |
| --- | --- |
| Material | What the blades look like (none: a plain green). A node graph sees each blade's UV (U across it, V up it, 1 at the root and 0 at the tip). Its **Grass** node also gives each blade's length, a random number and the maps' Data channels (see [Material graphs](material-graphs/index.md#the-nodes)). |
| Density | Blades per square unit |
| Height, Height Variation, Width | The blades' size, and how much heights vary |
| Stiffness | How little they sway in the wind |
| Recovery | Seconds flattened grass takes to stand back up |
| Draw Distance | How far away grass is drawn. It's densest near the camera and thins out smoothly, the same blades wherever the camera is, to none at this distance. |
| Casts Shadows | Whether blades near the camera cast the sun's shadow (on by default). Only the two nearest shadow cascades get them, up to about 30 units, where a blade's shadow is big enough to see. With one shadow map, the first 8. |
| Self Shadow | How much darker the grass gets down toward its roots, where the blades around shut out the sky and some of the sun. It makes a field look deep at any distance, well past where blades cast shadows. 0 turns it off (0.5) |

**Wind** is the scene's `Wind`, in Scene Settings > Scene Data: its direction
(degrees), speed (m/s: grass sways harder the faster it blows) and gustiness.
Gusts roll across the grass the way the wind blows. Long grass
waves in it, and grass mown short (painted with **Length**) hardly moves.

The grass's colour also tints the ground under it, so the gaps between blades
look like grass. Toward the draw distance the blades thin out, grow wider so
the field still looks full, and shrink down into the ground, so there's no
line where they end. As they thin out to none, the tinted ground takes on how
they look from afar (as bright, turned to the camera as they are, a fine grain
of them, and gusts rolling over it in time with theirs), and carries on so past
the draw distance, out to the horizon, in the grass material's colour: so far
grass changes with the season, dryness and the weather just as the blades do.
On a terrain it carries on over the layers marked **Meadow**, past where the
grass's maps reach (a big mesh has them only around the camera); without a
terrain, the ground's own material shows past them. The sky's
**Air Scale** and **Height Fog** in Scene Settings fade the distance into the sky.

Grass on a big mesh, like land out to the horizon, grows only around the
camera, in a window that follows it, so it costs no more than a small field.
Set a field into a hole in the land (with its edge on a whole number of
quarter units) and give both the same grass, and they meet with no seam.

**What flattens grass:** anything with a **Grass Bender** component, and
nothing else (a Rigid Body alone doesn't). With **Fit Colliders** on it's sized
by its entity's own colliders: a physics prop, a crate knocked about. With
**Fit Mesh** on (the default) it's sized to its entity's own mesh: put one on each wheel and only the wheels bend grass. Turn it off,
or use it on something without a mesh, to set its **Radius** yourself. Grass is pressed the way a thing is moving, or outward under one
standing still, and springs back afterwards.

**The grass brush:** with grass selected, press **B** or click **Grass** in the
viewport toolbar, then drag over the grass. Hold **Shift** (or tick **Erase**)
to take away instead. The menu next to **Strength** picks what the brush
paints:

- **Coverage** paints grass in where it's thin; erasing clears it.
- **Length** grows it full length; erasing mows it short.
- **Data 0** to **Data 3** are numbers for the grass's material to read, such
  as moisture for a game to colour.
- **Bounds** marks where grass may grow at all, to a crisp edge rather than a
  thinning band: erasing keeps it off there (a road, a wall), painting lets
  it grow again.

**Size** sets the brush's width in world units and **Strength** how fast it
paints. **Fill** sets all of it back to unpainted: full, full-length grass.
**Clear** removes it all, so you can paint it in only where you want it. Each
stroke is one undo step, and what's painted saves with the scene. A game can
change the same maps as it plays (see
[Meshes, materials & lighting: Grass](../runtime/rendering/meshes-and-lighting/index.md#grass)).

## Terrain

A material can be a **terrain**: select a material and click **Convert to
Terrain** in the Inspector. Its **layers** (up to five: e.g. grass, dirt, a
path) each have a colour texture (its alpha is the layer's height), a normal
map, a roughness map, a tint, a **Tile Size** in metres, how much **Grass**
grows on it, and how much it looks like a **Meadow** from afar (for grassy
layers, past where blades are drawn). Tick **Triplanar** on rock and other
layers on steep ground so they don't stretch down cliffs (**Triplanar
Sharpness** sets how they blend). **New Splat Map** makes the map that says where each layer is.
See [Terrain materials](../runtime/rendering/meshes-and-lighting/index.md#terrain-materials).

**The terrain brush:** select something drawn with a terrain material (with
the scene's visual style on, if the terrain is a style's variant) and press
**T** or click **Terrain** in the viewport toolbar, pick a layer, and drag over
it. Hold **Shift** to paint the first layer (an eraser). **Size**, **Strength**
and **Softness** set the brush. Each stroke is saved into the splat map's
image as it ends. Painting isn't undoable yet: paint the first layer back
instead. Grass on the mesh follows as you paint.

## Ambient occlusion and fog

Scene Settings > **Occlusion & Fog** turns on **Ambient Occlusion** (radius,
intensity, samples), **Contact Shadows** (length, thickness, strength) and
**Height Fog** (height falloff, base height, start distance, max
opacity, sun glow; how thick it is, Scene Data's **Fog**), each showing its
settings only while on. A visual style can carry its own of each (Inspector > Replaces The
Scene's), and its **Material Overrides** draw any material, a game's own
included, as another while it's on.

## Built-in meshes

New entities use the editor's built-in meshes: `builtin:cube`, `builtin:sphere`,
`builtin:cylinder` and `builtin:plane`. They're named, so scenes that use them
save and load. A mesh field's picker in the inspector lists every named mesh.
