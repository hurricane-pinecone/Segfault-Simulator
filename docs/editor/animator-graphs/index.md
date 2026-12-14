# Animator graphs

An animator controller (an `AnimatorController` asset: see
[Animator controllers](../../runtime/animation/index.md#animator-controllers))
is a state machine: states that each play a clip or a blend of clips, and
transitions between them that its parameters' values choose. The **state
graph** tab lays it out as a board, as Unity's Animator window does: each
state is a box, each transition an arrow, and **Any State** stands for the
transitions taken from whichever state the animator is in.

The graph maps the clips a model already has (made in Blender or another
tool) to the character's state. It doesn't make or change keyframes.

## Opening one

- **Window → Animator Graph** lists the project's controllers: pick one.
- Or double-click a controller in the Assets panel, or select it and press
  **Open State Graph** in the Inspector.
- To make one, right-click in the Assets panel → **New Animator
  Controller**: it opens on its graph.

The tab opens below the viewport.

## Editing

| To | Do |
| --- | --- |
| Add a state | Right-click empty board → **Add State** |
| Add a transition | Right-click a state (or Any State) → **Make Transition**, then click the state it goes to (Esc cancels) |
| Pick the starting state | Right-click it → **Set as Starting State** (its header turns orange) |
| Edit a state or a transition | Click its box or arrow: its fields show in the sidebar |
| Delete | Right-click a state → **Delete State** (its transitions go too); select an arrow and press Delete |
| Move round | Drag boxes; pan with the middle mouse button; scroll to zoom; **Frame All** from the board's menu |

A pair of transitions each way between two states is drawn as two arrows side
by side. The sidebar also lists the controller's **Parameters**: open one to
rename it (what refers to it follows), change its type or initial value, or
remove it; **Add Parameter** adds one. Renaming a state renames it in its
transitions.

Every edit is saved as it's made, as the Inspector's edits are, and the
scene's animators pick up the change.

## Preview

The sidebar's **Preview** is a scene of its own, like a prefab's tab: a model
on a grid against a plain grey, playing the controller as a game would. Its
joints move, so models built from rigid parts animate as well as skinned
ones, and nothing in it is ever saved.

- **Model** picks what it plays on: the project's models. It starts on the
  model a character in the open scene plays this controller on, or else the
  model with most of the clips its states name.
- Drag the picture to turn round the model; scroll to come closer.
- Each parameter has its value beside it: tick a Bool, drag a Float, or press
  a Trigger's button. The preview takes the transitions they choose.
- The state it's in is outlined in green, with how far through its clip it
  is; the others dim. A transition being taken (fading between two states) is
  drawn green.
- An edit to the controller restarts the preview in its starting state, with
  the parameters as they were set.

In Play mode the preview stops, and the board and parameters show the
character selected in the game (the entity with the Animator, or the root
above it) as the game drives it.
