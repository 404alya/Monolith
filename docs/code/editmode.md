# `src/editmode.c`: the edit mode

M in spectator mode: move, turn, remove, duplicate and add objects by hand.

## How edits work

The edits act on the designer's selection (LMB, SHIFT+LMB, CTRL+LMB for a group, under the cursor: in the mode the camera flies only while RMB is held, `main.c`). Each one is a minimal text edit (`mapedit.c`, [mapedit.md](mapedit.md)) of the working copy, the map text the scene shows, and goes live at once (`MS_EditSetText`: only what changed is rebuilt, nothing is read from disk). The selection follows the edited objects through their entity ids.

CTRL+S writes the working copy to the map's files (only those that differ from disk: the main file, or the parts the edits changed; [mapedit.md](mapedit.md#several-files)); in auto save mode (settings: Editor, `edit_save = auto`) every edit, undo and redo is written at once. The HUD shows "N unsaved edits" in every spectator mode.

When the file changes on disk meanwhile (a request finished, another editor), the unsaved edits are applied again on top of it (`EditModeSync`); those that no longer apply are listed in red until CTRL+SHIFT+DELETE. No request is made.

## Keys in the mode

| Key | Action |
|---|---|
| arrows / PGUP / PGDN | move one snap step along the world axis nearest to the view (as volume mode); the first selected object lands on the snap grid, the others keep their offsets. CTRL: exactly one step, no grid |
| N / SHIFT+N | snap step 0.1 / 0.25 / 0.5 / 1 / 2 m (shared with volume mode) / the angle snap 1 / 5 / 15 / 45 / 90 degrees (CTRL in a rotate; 15 by default) |
| G / ALT+R / S | the transform modal (`transform.c`, [transform.md](transform.md)): grab, rotate, scale the selection with the mouse or a typed value, X / Y / Z (SHIFT: plane) locks, LMB / ENTER commit one edit, RMB / ESC cancel |
| R / SHIFT+R | turn 90 / -90 degrees about the vertical, each object about its own centre (boxes) / origin (models), or about its line's written pivot when it has one (`mapedit.c`, [mapedit.md](mapedit.md#pivots)): one edit, no modal (stairs and waffles can't). On a **whole-group selection** (below): one `EDIT_ROTATE` with `hasPivot` about the vertical through the group's written pivot (one whole group writing one: `MapEditSelectionPivot`), else through the selection's centre (its world bounds' centre, rounded to 0.1 mm, as the transform modal's pivot), of every object of those group statements, their lights too (they orbit the pivot), so a house turns as one |
| J / SHIFT+J | set the selection's pivot at the snap point nearest the cursor on screen / remove it (`PivotKey`, [movable-objects.md](../movable-objects.md) §9). A **whole group** (`MapEditWholeGroup`): the 27 points (centre, face centres, edge midpoints, corners) of its bounds, written relative (`EDIT_GROUP_PIVOT`, `group-pivot "<name>" edge -x -z`; a group without an id gets the next free one). **One copy of a line**: the 27 points of its own box (`OwnBox`: a box, barrier or shape as the runtime turns it, a model's file bounds as placed; a stairs / waffle copy or a model not loaded: the copy's world bounds), written relative (`EDIT_PIVOT`, `pivot edge -x -z`; a whole line: every copy gets it). **Several lines**: the points of every selected object's own box and the selection's centre, written as a world point on each line (`pivotOfCopy`: each line's repeat shift taken off). One edit; SHIFT+J removes the group's pivot (whole group) or the lines' |
| T | `movable` on for the selected lines, or off when every one of them is movable already (`EDIT_MOVABLE`; lights refused) |
| ALT+SHIFT+R | reset the rotation (`EDIT_SET_ROTATION 0 0 0`) |
| LMB on the gizmo | the rotate gizmo (`transform.c`: axis rings, view ring, trackball): drag to turn, the release commits; a click keeps it open as the modal |
| L | the gizmo's axes: global / the active object's own (local) |
| DELETE | remove |
| CTRL+D | duplicate, the copies one footprint further along the view's right. On a whole-group selection that covers every statement of each group's name: each group copied as a new group `"<name> 2"` (the next free number; a name ending in ` <number>` counts on from its base: `"plain: house 2"` gives `"plain: house 5"` when 3 and 4 are taken), one `EDIT_GROUP_DUPLICATE` per group (one undo step each), shifted one footprint of all of them (whole snap steps, lights aside) along the view's right; the copies become the selection (`EditModeDuplicateGroups`, also the groups panel's CTRL+D) |
| I | the model picker (`modelpicker.c`, [modelpicker.md](modelpicker.md), opened by `main.c`): the six shape kinds (`EditModeAddShape`: an `EDIT_SHAPE_ADD` at `DesignerPickWorldPoint`, ALT: the work plane), then the package's `models/` files listed in `ASSETS.md`; ENTER adds the chosen one at the point under the cursor (origin bottom, `EditModeAddModel`), after the line of the object there, in its group |
| H | a barrier (an invisible wall) by hand: `DesignerBarrierPlaceBegin` starts the volume mode's three clicks with a barrier as the target (the mode stays on; the clicks own the keys meanwhile; RMB / ESC cancel); the finished box (`DesignerTakeBarrier`, also volume mode's H on the active volume) is written by `BarrierAdd`: `EDIT_BARRIER_ADD` with the corners rounded to 0.1 mm, after the first selected object's line or in the main file's `# barriers` block; the new barrier becomes the selection |
| CTRL+I | give the selection's line an id, or a whole group the group's id (see below) |
| M / ESC | leave the mode (V and C leave it too; H's barrier placement, which uses the volume mode's clicks, does not); with unsaved edits the first press only says so (again within 3 s leaves; the edits stay live) |

**A whole-group selection** ([editor-tools.md](../editor-tools.md) 3.1, `WholeGroups`): every selected object is in a group, and every group statement that has a selected object has all its objects selected (lights, which can't be selected, don't count); CTRL+click on an object selects exactly that. G / ALT+R / S and the gizmo work on it as on any selection (about its centre; the groups' lights stay where they are: only R turns them along); every other key is unchanged.

**CTRL+I:** on a whole group (`MapEditWholeGroup`), the id panel for the group (title `ID for group "<name>"`, `EditMode.idGroup` the name's copy; ENTER: `EDIT_GROUP_ID` with the number, empty = the next free id; group and line ids are one number space). With objects of one line selected, the id panel (its title names the line, `parts/lake.map:41` in a part; a number field, prefilled with the line's id or the next free one; digits, BACKSPACE, ENTER sets it, ESC cancels; empty = the next free id). With objects of several lines, each line without an id gets the next free one at once. Only the `id n` prefix changes (`mapedit.c`).

**Pivot markers and the HUD** ([movable-objects.md](../movable-objects.md) §9): `EditModeDrawGizmo` draws a diamond at each selected line copy's pivot (`scene->entityPivots`; at most 256, nothing allocated) and a larger one at a whole group's (`MS_Group.pivot`), solid when the map writes it, hollow for the default (scene-side colours `PIVOT_COLOR` / `PIVOT_EDGE`). The mode's HUD names it under the selection line: `pivot edge -x -z (at -0.5 1.1 -4.05)`, `pivot 5.5 0 -4`, `pivot (default) …`, with `group "<name>" id 40:` before it for a whole group.

## Undo, redo and open requests

CTRL+Z / CTRL+SHIFT+Z (or CTRL+Y) undo / redo manual edits anywhere in spectator mode; CTRL+S saves. When a request of this editor run is queued or running on the map, the first edit after the last save (and a save) first warns; the same key again within 3 s goes ahead (until another request is sent).
