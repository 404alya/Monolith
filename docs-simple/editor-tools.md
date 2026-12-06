# Editor tools

Change the map yourself, without a request: edit mode (**M**) moves, turns, scales, adds and removes objects, and groups can be handled as units. The last section covers the other ways of pointing in a request: snips, sketches and volumes. Everything here is spectator mode, Linux editor only.

## Edit mode (M)

Select objects as usual (click, **Shift**+click, **Ctrl**+click for a group), press **M**, and use the keys below. The cursor is free: what is under it is outlined, a click selects it. **Hold the right mouse button to fly** (WASD, E / Q, wheel speed); a short right click clears the selection. Each edit is the smallest possible text change to the `.map` file (numbers on one line, a deleted line, a new line); comments and everything else stay as they were.

| Key | Action |
|---|---|
| **G** / **S** | grab / scale the selection with the mouse |
| **R** / **Shift+R** | turn 90° / −90° about the vertical, each object about its own centre (or its pivot) |
| **Alt+R** | rotate with the mouse or a typed angle; **Alt+Shift+R** resets the rotation |
| arrows, **PgUp** / **PgDn** | move the selection one step along the world axis nearest to where you look (**Ctrl**: one exact step) |
| **N** / **Shift+N** | move step 0.1, 0.25, 0.5, 1, 2 m / angle step 1, 5, 15, 45, 90° |
| **Delete** | remove |
| **Ctrl+D** | duplicate: copies go one footprint to the right and become the selection |
| **I** | model picker: add a shape or a model |
| **H** | place a barrier (invisible wall) |
| **J** / **Shift+J** / **T** | set / remove the pivot, make lines movable ([movable objects](movable-objects.md)) |
| **Ctrl+I** | give the selected line an id |
| **Ctrl+Z** / **Ctrl+Shift+Z** | undo / redo (also **Ctrl+Y**) |
| **Ctrl+S** | save the edits to the map file |
| **M** or **Esc** | leave edit mode |

**Saving.** While edits are unsaved the HUD says **N unsaved edits**. Leaving edit mode with unsaved edits only reminds you; press again within 3 seconds. The **Save edits** setting (F2) set to **auto** writes every edit, undo and redo at once. A request needs the saved file, so with unsaved edits **Enter** in the prompt box sends nothing; **Ctrl+S** there saves and sends.

**Changes on disk.** If the map changes while you have unsaved edits (a request finished), the editor reloads it and applies your edits again on top. Edits that no longer fit are listed in red until you press **Ctrl+Shift+Delete**. Editing one copy of a `repeat` line splits it: the moved copy gets its own line.

## Grab, rotate, scale

As in Blender: press **G**, **Alt+R** or **S** and move the mouse; the selection follows live. **X**, **Y**, **Z** lock to an axis (again: the object's own axes; a third time: no lock), **Shift+X/Y/Z** to the plane of the other two. Type a number (metres, degrees, factor) with `.`, `-` and Backspace. Hold **Ctrl** to snap. Click or **Enter** applies (one undo step), right click or **Esc** cancels.

The **rotate gizmo** shows three rings at the pivot (X red, Y green, Z blue): drag a ring to turn about that axis, the white ring about the line of sight, the inner disc like a trackball. **L** switches between the world's axes and the object's own.

## Add a box and a light by hand

**A box.** In edit mode (**M**), aim at a surface, press **I**, type `cube` and press **Enter**. A 1 × 1 × 1 m grey cube stands on the surface under the cursor, snapped like a volume corner (**Ctrl**: exact point; **Alt** or the sky: the work plane, see below). It is written as a `shape cube` line (below), not a textured `box` line; then **G**, **S**, **R** and the arrows place and size it. **Ctrl+D** duplicates an existing box the same way.

**A light.** Lights can't be selected or placed in edit mode; add a line to the package's `maps/<name>/<name>.map` (anywhere after the `monolith` line; under a `group` line it joins that group), or ask for it in a request:

```
box 22 0 -42 52 2 -10                                        # corners x0 y0 z0 x1 y1 z1
block 6 0 -12 3 2.6 2                                        # centre x, floor y, centre z, then sizes
light point 0 1.1 0 color 255 130 50 energy 5 range 18       # a warm lamp
```

Save the file and the open editor reloads it. A group moved with **R** takes its lights along. The statements are in [map format](map-format.md).

**Adding a model or shape (I).** The picker lists the six shapes, then every file in the package's `models/` folder that has a row in `ASSETS.md` (a model from elsewhere needs a request, since it needs a licence row first). Type to filter, **↑** / **↓** select, **Enter** places it standing on the surface under the cursor and in the group of the object it stands on. Models are listed with a picture, triangles, size and licence.

## Shapes

Shapes are untextured primitives: `cube`, `sphere`, `cylinder`, `cone`, `capsule` and `plane`. A shape is laid out like a `block`:

```
shape cylinder 4 0 -6 1.2 3 1.2          # centre x, floor y, centre z, then width, height, depth
shape plane 0 0.01 0 8 0 8               # a flat sheet: its height must be 0
```

It takes `id`, `repeat`, the active `group` and `use`, and an optional `rot yaw pitch roll`. It is drawn inside its box, has the box as collider, and can be painted like a box ([painting](painting.md)). New shapes are plain grey.

## Barriers

A barrier is an invisible wall: it stops the player but is never drawn and changes no look. Use one where the player must not go: a map edge, a ledge. In spectator mode barriers show as red translucent boxes; **O** hides or shows them. To place one press **H** in edit mode, click a first corner, a second corner, then set the height with the mouse or wheel and click or press **Enter**. It is written as one line `id N barrier x0 y0 z0 x1 y1 z1`.

## Groups as units

A group is everything under the `group "<name>"` lines of the map; the groups panel, renaming, deleting and copying treat all statements of one name, in any file, as one group. **Ctrl**+click selects the objects of the `group` statement the clicked object belongs to. With whole groups selected:

- **R** / **Shift+R** turn the groups as one, lights included.
- **Ctrl+D** copies each group as a new group `"<name> 2"` (the next free number).
- **G**, **Alt+R**, **S** and the gizmo work as usual about the selection's centre; with one whole group that has a pivot, **Alt+R** and the gizmo turn about that pivot (lights stay put; use **R** to turn a group with its lights).

The **groups panel (F6)** renames, deletes, duplicates and fills groups; keys in the [user guide](user-guide.md#id-panel-f5-and-groups-panel-f6). **Ctrl+N** there makes a new group from the selection, **Ctrl+G** puts the selection into the highlighted group. Each edit is checked: if the map would change in anything but what you meant, it is refused.

## Pointing in more ways: snips, sketches, volumes

These add context to a request; they are never written into the map.

**Snip (C).** The view freezes and the cursor is free. Drag a rectangle over the screen (**Shift**+drag adds one), then **Enter** to type the request. **Esc**, **C** or right click leaves.

**Sketches (D in snip mode).** Some requests are easier drawn: "a fence along here". **D** switches to the pen; drag to draw a stroke over the frozen view.

| With the pen | Action |
|---|---|
| **1** / **2** / **3** / **4** | red, yellow, blue, white |
| **F** / **L** / **A** / **O** | free hand, line, arrow, circle |
| **Backspace** / **Shift+Backspace** | remove the last stroke / all |
| **D** | back to rectangles (strokes stay) |

Strokes are numbered S1, S2, ... so you can write "S1 is the fence, S2 the gate". A free-hand stroke that ends near its start is read as an area. Leaving snip mode drops the strokes.

**Volumes (V).** A volume is a box in the world: "this room", "the gap between these buildings". The camera keeps flying. Click a first corner, click the opposite corner of the footprint, then move the mouse or wheel for the height and click or press **Enter**. Points snap to a grid (**N** cycles 0.1, 0.25, 0.5, 1, 2 m); **Ctrl** places them exactly. **Shift+V** makes one from the selection. Volumes are numbered V1, V2, ...; they go with every request until removed.

| In volume mode | Action |
|---|---|
| **[** / **]** | previous / next volume |
| arrows, **PgUp** / **PgDn** | move the active volume |
| **Alt** + those keys | grow that side (**Alt+Shift**: shrink) |
| **Delete** / **Shift+Delete** | remove the active volume / all |
| **H** | write the active volume into the map as a barrier |
| **X** | mark as a **3D snip**, or unmark |

**The work plane.** Where the crosshair points at the sky, a click lands on a level *work plane* (a small green grid). **Alt**+click uses it even over a surface, for a corner in mid-air. **PgUp** / **PgDn** raise or lower it before the first click.

**3D snips.** A volume marked with **X** sends four pictures of only what is inside it (your view, front, side, top) with everything outside cut away. Use it for "this thing here" when it is hidden from where you stand.

Full reference: [docs/editor-tools.md](../docs/editor-tools.md), [docs/user-guide.md](../docs/user-guide.md)
