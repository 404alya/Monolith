# Keys

Every key of the editor, in the words of its keybindings panel (**ESC**, then **ENTER**). The HUD's key hints
at the bottom left show the keys that work right now; hold **SHIFT**, **CTRL** or **ALT** to see what that
modifier adds. **F1** steps through the HUD: with the key hints, without them, hidden.

This page is made from the key table (`src/keytable.c`) by `./build.sh test keytable -- --write`; the
test fails while it is out of step. Sections marked *editing build* are not in the view-only build.

## Walking

- `W` `A` `S` `D`: Walk. The mouse looks around.
- `SHIFT`: Run while the left SHIFT is held.
- `SPACE`: Jump.
- `F`: Fly through walls and floors. Press F again to walk.
- `TAB`: Switch to spectator mode, the free camera you select and edit from.

### While flying

- `SPACE`: Fly up.
- `CTRL`: Fly down while the left CTRL is held.
- `SHIFT`: Fly four times faster while the left SHIFT is held.

## Spectator

### Moving the camera

- `W` `A` `S` `D`: Fly. The mouse looks around.
- `E` / `SPACE`: Fly up.
- `Q`: Fly down.
- `wheel`: Change how fast the camera flies.
- `SHIFT`: Fly four times faster while the left SHIFT is held.
- `ALT`: Fly at a quarter of the speed while the left ALT is held.
- `LEFT` `RIGHT`: Fly to the previous or next of the map's saved viewpoints.
- `G`: Put the walking player at the camera's place: TAB walks on from here.
- `R`: Fly back to where the last finished request was made. *(editing build)*
- `P`: Copy the camera's place to the clipboard as command-line options (--pos / --look), and print it.
- `TAB`: Go back to walking. Edit mode and volume mode stay on for when you come back.

### Showing more

- `O`: Show or hide the barriers, the map's invisible walls. Shown barriers can be selected.
- `U`: Show or hide the map's notes, text for editors that the game never shows. Shown notes can be clicked.

### Maps with variations

- `Y`: Show the next variation of the map. Only the view changes; nothing is saved.
- `SHIFT+Y`: Show the previous variation of the map.
- `ALT+Y`: Choose the variation to show from a list.
- `ALT+Y`: Choose which variation the selected objects show, or let them follow the map's.
- `SHIFT+O`: Show or hide what the variations change: changed objects are tinted, objects missing from this variation are outlines you can select.

## Selecting and requests

### Selecting

- `LMB`: Select the object under the crosshair. The HUD shows its group and its line in the map file.
- `SHIFT+LMB`: Add the object you point at to the selection, or take it out.
- `CTRL+LMB`: Select the whole group the object belongs to.
- `CTRL+SHIFT+LMB`: Add the object's whole group to the selection.
- `RMB`: Clear the selection.

### Requests

- `ENTER`: Write a request for the AI in the prompt box. The selection, regions, strokes and volumes go with it. *(editing build)*
- `K`: Take the newest finished request off the list (or close its terminal). *(editing build)*
- `SHIFT+K`: Take every finished request off the list. *(editing build)*
- `CTRL+K`: Close one request: press CTRL+K, then its number in the request list within 3 seconds (0 alone is 10; type all digits of a longer number, ENTER ends it early). A queued request is cancelled and a finished one leaves the list; a running one stops when you type its number once more. *(editing build)*
- `CTRL+SHIFT+K`: Close the coordinator's terminal, the session that works through the requests. With requests still open, press it twice. *(editing build)*

### In the prompt box

- `ENTER`: Send the request. With unsaved edits it is not sent: save them first, or use CTRL+S. *(editing build)*
- `CTRL+S`: Save the edits, then send the request. *(editing build)*
- `SHIFT+ENTER`: Start a new line. *(editing build)*
- `CTRL+V`: Paste. *(editing build)*
- `ESC`: Close the box without sending. The text is thrown away. *(editing build)*

## Snip and volumes (editing build)

### Snip mode

- `C`: Start snip mode: the camera stops and you mark parts of the screen for a request. Edit mode and volume mode end.
- `LMB` drag: Drag out a region. It replaces the regions you had.
- `SHIFT+LMB` drag: Drag out one more region.
- `D`: Turn the pen on or off. With the pen a drag draws a stroke (S1, S2 …) that goes with the request.
- `ESC` / `C` / `RMB`: Leave snip mode. The regions and strokes are dropped.

### The pen

- `LMB` drag: Draw a stroke.
- `1` .. `4`: Pick the colour: 1 red, 2 yellow, 3 blue, 4 white.
- `F`: Draw free hand.
- `L`: Draw straight lines.
- `A`: Draw arrows.
- `O`: Draw circles.
- `BACKSPACE`: Remove the last stroke.
- `SHIFT+BACKSPACE`: Remove every stroke.

### Volume mode

- `V`: Start volume mode: mark boxes in the scene for a request. Edit mode ends.
- `SHIFT+V`: Make a volume around the selection, or around the object under the crosshair when nothing is selected.
- `LMB`: Put the first corner on the surface you point at (on the sky: on the work plane).
- `LMB`: Put the opposite corner. Then set the height with the mouse or the wheel and press LMB again to add the box.
- `ENTER`: Add the box once its height is set.
- `SHIFT+wheel`: Set the height four times faster.
- `ALT+LMB`: Put the corner on the work plane, in the air. A click on the sky does this anyway.
- `CTRL`: Place corners without snapping while held.
- `N`: Change the snap step: 0.1, 0.25, 0.5, 1 or 2 m (the same step as in edit mode).
- `PGUP` `PGDN`: Raise or lower the work plane one snap step, when the first corner would land on it (the sky under the crosshair, or ALT held).
- `PGUP` `PGDN`: Raise or lower the active volume one snap step. Before a first corner that would land on the work plane (the sky under the crosshair, or ALT held), they move the plane instead.
- `ESC` / `RMB`: Cancel the box you are making.
- `ESC` / `RMB` / `V`: Leave volume mode.

### The active volume

- `[` `]`: Make the previous or next volume the active one.
- arrows: Move the active volume one snap step. UP moves it away from you.
- `ALT` + arrows: Grow the active volume on that side (PGUP / PGDN: the top or bottom).
- `ALT+SHIFT` + arrows: Shrink the active volume on that side.
- `DELETE`: Remove the active volume.
- `SHIFT+DELETE`: Remove every volume.
- `X`: Mark the active volume as a 3D snip, or unmark it: the request then gets images of only what is inside it.
- `H`: Add a barrier (an invisible wall) where the active volume is. The volume stays.

### Placing a barrier

- `ESC` / `RMB`: Stop placing the barrier and go back to edit mode.

## Edit mode (editing build)

- `M`: Start edit mode: select with the mouse, then move, turn, copy or remove what you selected.
- `M` / `ESC`: Leave edit mode. With unsaved edits the first press only warns; press again within 3 seconds to leave.
- hold `RMB`: Fly while held: the mouse looks, W A S D / E / Q / SPACE move, the wheel sets the speed.
- `LMB`: Select the object under the cursor.
- `RMB` click: Clear the selection with a short click.
- `LMB` on a note: Select the note (only while notes are shown, U).

### With objects selected

- `G`: Move the selection with the mouse.
- `ALT+R`: Turn the selection with the mouse.
- `S`: Scale the selection with the mouse.
- `R`: Turn 90° about the vertical. Each object turns about its own centre or pivot, a whole group about the group's pivot.
- `SHIFT+R`: Turn 90° the other way.
- `ALT+SHIFT+R`: Take the rotation off.
- arrows: Move the selection one grid step (it lands on the grid). UP moves it away from you.
- `PGUP` `PGDN`: Move the selection one snap step up or down.
- `CTRL` + arrows: Move exactly one step, without snapping to the grid.
- `DELETE`: Remove the selection.
- `CTRL+D`: Copy the selection beside itself. Whole groups become new groups named "<name> 2".
- `CTRL+I`: Give the selected line an id, a number requests and game code can name it by. A whole group gets the group's id; lines of several statements each get the next free id.
- `J`: Put the pivot, the point it turns about, at the corner, edge or face nearest the cursor (a whole group: the group's pivot).
- `SHIFT+J`: Remove the pivot.
- `T`: Mark the selected lines as movable, so game code can move them; if all of them are, unmark them.

### With a note selected

- `G`: Move the note with the mouse: X / Y / Z lock an axis, CTRL snaps, LMB or ENTER apply, RMB or ESC cancel.
- arrows: Move the note one snap step.
- `DELETE`: Remove the note.
- `CTRL+D`: Copy the note.
- `CTRL+I`: Give the note an id.
- `SHIFT+U`: Change the note's text: type, then ENTER.

### Adding

- `I`: Open the model picker to add a shape or a model at the cursor.
- `H`: Start placing a barrier, an invisible wall, with the same clicks as a volume.
- `SHIFT+U`: Add a note at the cursor: type its text, then ENTER.
- `ALT+SHIFT+U`: Add a note on the work plane, in the air.

### Snapping

- `N`: Change the snap step: 0.1, 0.25, 0.5, 1 or 2 m.
- `SHIFT+N`: Change the angle snap: 1, 5, 15, 45 or 90°.

### Saving and undo

- `CTRL+S`: Save the edits to the map file.
- `CTRL+Z`: Undo the last edit.
- `CTRL+SHIFT+Z`: Redo the edit you undid.
- `CTRL+Y`: Redo, like CTRL+SHIFT+Z.
- `CTRL+SHIFT+DELETE`: Clear the red list of edits that could not be applied after the map file changed.

## Grab, rotate, scale (editing build)

- the mouse: Set the value: grab follows the cursor, rotate turns, scale grows with the distance from the pivot.
- `X` `Y` `Z`: Lock to that axis. Press it again for the object's own axis, a third time to unlock.
- `SHIFT+X` `SHIFT+Y` `SHIFT+Z`: Lock to the plane of the other two axes.
- `0` .. `9` `.` `-`: Type an exact value: metres, degrees or a scale factor. MINUS flips the sign, BACKSPACE deletes.
- `CTRL`: Snap while held: to the snap step (set with N), to the angle snap (set with SHIFT+N), or a scale in steps of 0.1.
- `SHIFT`: Make the mouse ten times finer while held.
- `G` `R` `S`: Switch to grab, rotate or scale, starting again from where the objects were.
- `LMB` / `ENTER`: Apply. One undo takes it back.
- `RMB` / `ESC`: Cancel: everything goes back to where it was.

## Rotate gizmo (editing build)

- `LMB` drag a ring: Turn about that ring's axis (X red, Y green, Z blue). Letting go applies.
- `LMB` drag the white ring: Turn about the axis you look along.
- `LMB` drag inside: Turn freely, like rolling a ball.
- `LMB` click a ring: Start a turn that stays open: the mouse turns, LMB or ENTER apply, RMB or ESC cancel.
- while turning: Hold CTRL to snap to the angle snap or SHIFT to turn ten times finer, or type the angle (after a drag inside the ball: about the screen's vertical).
- `L`: Switch the gizmo between the world's axes and the object's own.

## Draw mode (editing build)

- `B`: Start draw mode: paint on the surfaces. Edit mode and volume mode end.
- `ESC`: Cancel the shape you are drawing; else leave draw mode. With unsaved edits the first ESC only warns.
- `TAB`: Hide or show the draw panel.

### Tools

- `B`: Pick the pencil.
- `E`: Pick the eraser.
- `S`: Pick the spray.
- `G`: Pick the paint bucket.
- `SHIFT+G`: Pick the gradient.
- `L`: Pick the line.
- `SHIFT+L`: Pick the curve.
- `U`: Pick the rectangle; press again to switch between outline and filled.
- `SHIFT+U`: Pick the ellipse; press again to switch between outline and filled.
- `D`: Pick the contour: draw an outline that fills.
- `SHIFT+D`: Pick the polygon: click its corners.
- `M`: Pick the rectangular marquee (select a rectangle).
- `SHIFT+M`: Pick the elliptical marquee (select an ellipse).
- `Q`: Pick the lasso (select free hand).
- `SHIFT+Q`: Pick the polygonal lasso (select by corners).
- `W`: Pick the magic wand (select by colour).
- `V`: Pick move: move the selected pixels.
- `R`: Pick blur.
- `SHIFT+R`: Pick jumble: shuffle nearby pixels.
- `I`: Pick the eyedropper; press again to switch between the screen's colour and the paint's.

### Painting

- `LMB` drag: Use the tool on the surface under the cursor (the bucket fills the face's rectangle or the UV island).
- `RMB` drag: Use the tool with the background colour.
- `ALT+LMB`: Pick a colour for one click: the paint's, where it is opaque, else what the surface shows.
- `SHIFT+LMB`: Pencil and eraser: draw a straight line from the last point. Selections: add to the selection.
- `SHIFT+ALT+LMB`: Selections: keep only where the old and new selection overlap.
- `X`: Swap the foreground and background colours.
- `1` .. `5`: Pick a pen: 1 round, 2 square, 3 soft pencil, 4 eraser, 5 bucket that fills the whole region. (The effect toggles 1 .. 6 don't work in draw mode.)
- `[` `]`: Make the brush smaller or larger (1 to 256 texels).
- `CTRL+wheel`: Change the brush size.
- `SHIFT+wheel`: Change the foreground colour's opacity in steps of 8.

### Selections

- `CTRL+A`: Select all of the region under the cursor.
- `CTRL+D`: Deselect.
- `CTRL+SHIFT+D`: Select again what was selected last.
- `CTRL+SHIFT+I`: Invert the selection.
- `ENTER`: Close the polygon or polygonal lasso, or end the curve.

### Moving the camera

- `wheel`: Move toward or away from the point under the cursor.
- `MMB` drag: Orbit around the point under the cursor.
- `SPACE+LMB` drag: Pan.
- `SHIFT+MMB` drag: Pan.
- `LEFT` `RIGHT`: Fly to the previous or next viewpoint (the keyboard doesn't fly in draw mode).
- `P`: Copy the camera's place to the clipboard as command-line options (--pos / --look), and print it.

### The panel

- the panel: Set the surface the cursor rested on: drag a slider, or click a field and type (ENTER or a click elsewhere applies, ESC cancels).
- `wheel` over the panel: Scroll the panel; over a slider or a field, step its value.

### Saving and undo

- `CTRL+S`: Save the paint, its unwraps and licence rows, and the map.
- `CTRL+Z`: Undo the last stroke or edit (one history with edit mode).
- `CTRL+SHIFT+Z`: Redo.
- `CTRL+Y`: Redo, like CTRL+SHIFT+Z.
- `CTRL+SHIFT+DELETE`: Clear the red list of edits that could not be applied after the map file changed.

## Panels and views

### Anywhere

- `F1`: Step through the HUD: with the key hints, without them, hidden, and back.
- `ESC`: Open the keybindings, when there is nothing else to close.
- `1` .. `6`: Turn an effect on or off: 1 volumetric fog, 2 distance fog, 3 SSAO, 4 SSIL, 5 bloom, 6 sun. Each starts as the map sets it.
- `L`: Turn the flashlight on or off: a small light from the camera, where it looks, for dark places. Not part of the map; not in edit or draw mode.
- `SHIFT+L`: Turn night vision on or off: a green view that amplifies the light there is and shows the shapes of unlit places. Not part of the map; not in edit or draw mode.
- `F2`: Open the graphics settings.
- `F7`: Turn the behaviour of the map's own code on (doors, platforms: runtime/map.c), or off: the map is then back as it is written. Its effects and text always run.
- `F8`: Accept the map's own code as it is now, so the editor builds and runs it. Read runtime/ first. *(editing build)*
- `SHIFT+F8`: Accept the map's own code and every change of it while this editor runs: for writing map code. *(editing build)*
- `F9`: Export the map as a stand-alone C program, into export/<map>-<time>/ (not while the map has an error). *(editing build)*
- `F12`: Save a screenshot in screenshots/.

### Views

- `F3`: Outline the objects by material, by shader or by how they are drawn, or turn the outlines off.
- `SHIFT+F3`: Open the inspector panel: what each outline colour means.
- `F4`: Show one of the renderer's buffers instead of the image: albedo, normal, ORM, SSAO, SSIL and more.
- `SHIFT+F4`: Show the previous buffer.

### Lists

- `F5`: Open the id panel: every line with an id.
- `F6`: Open the groups panel: every group of the map.

### In any list

- type: Filter the list. CTRL+BACKSPACE clears the filter.
- `UP` `DOWN`: Select the row above or below (PGUP / PGDN a page, HOME / END the first or last).

### In the graphics settings

- `UP` `DOWN`: Select a row (the mouse selects too).
- `LEFT` `RIGHT`: Change the value (a click or the wheel too).
- `ENTER`: Step the value, or press the Reset or Close button.
- `ESC` / `F2`: Close the settings.

### In the inspector panel

- `SPACE`: Hide or show the selected kind's outlines.
- `I`: Show only the selected kind's outlines (CTRL+I while you type a filter).
- `ESC`: Close the panel.

### In the id panel

- `ENTER`: Fly to the line and select it.
- `DELETE`: Remove the id (on a group: the group's id). *(editing build)*
- `SHIFT+DELETE`: Remove the objects of that line. *(editing build)*
- `CTRL+I`: Give the selection an id. *(editing build)*
- `ESC` / `F5`: Close the panel.

### In the groups panel

- `ENTER`: Fly to the group and select it.
- `CTRL+R`: Rename the group. *(editing build)*
- `DELETE`: Delete the group: press twice within 3 seconds. *(editing build)*
- `CTRL+D`: Copy the group as a new group. *(editing build)*
- `CTRL+N`: Make a new group of the selection. *(editing build)*
- `CTRL+G`: Put the selection into the group. *(editing build)*
- `CTRL+Y`: Show the group as it is in the next variation (or following the map).
- `CTRL+SHIFT+Y`: Show the group as it is in the previous variation.
- `ESC` / `F6`: Close the panel.

### In the model picker

- `ENTER`: Place the shape or model at the cursor. *(editing build)*
- `ALT+ENTER`: Place a shape on the work plane (models always need a surface). *(editing build)*
- `ESC` / `I`: Close the picker (I only while nothing is typed). *(editing build)*

### In the list of variations

- `ENTER`: Show that variation (with objects selected: on them).
- `ESC`: Close the list.
