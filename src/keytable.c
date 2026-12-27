// keytable -- the editor's keys, one table for the keybindings panel and the HUD's key-hint strip
// (keytable.h; docs/code/keyhints.md). Keep it in step with docs/code/main.md (Controls),
// docs/user-guide.md and docs-simple/user-guide.md. Draw mode's tool keys come from drawkeys.c: keep
// those rows in step with it.
#include "keytable.h"
#include <stddef.h>

static const char *const SECTIONS[] = {
    "Walking", "Spectator", "Selecting and requests", "Snip and volumes", "Edit mode", "Grab, rotate, scale", "Rotate gizmo",
    "Draw mode", "Panels and views",
};
#define SECTION_COUNT ((int)(sizeof(SECTIONS) / sizeof(SECTIONS[0])))
// The sections only the editing build has: snip and volumes, edit mode, grab / rotate / scale, the
// rotate gizmo, draw mode
static const bool SECTION_EDITING[SECTION_COUNT] = { false, false, false, true, true, true, true, true, false };

// Sections of the keybindings panel, in the order of its tabs
enum { S_WALK, S_SPEC, S_SELECT, S_SNIP, S_EDIT, S_MODAL, S_GIZMO, S_DRAW, S_PANELS };

#define SH      KMOD_SHIFT
#define CT      KMOD_CTRL
#define AL      KMOD_ALT
// Where the keys of the scene work (not while typing, in a panel or in draw mode)
#define ANYWHERE    (KM_WALK | KM_SPECTATOR | KM_EDIT | KM_SNIP | KM_PEN | KM_VOLUME | KM_BARRIER)
// The spectator modes that keep the camera's keys: plain, edit, volume, barrier placement
#define VIEWS       (KM_SPECTATOR | KM_EDIT | KM_VOLUME | KM_BARRIER)

// One row per key and action. Fields in order: section, sub-heading, caps, modifier, modes, facts
// needed, facts excluded, build, strip rank (0: only with a modifier held), the strip's words, the
// panel's text, [the strip's words while a fact holds, that fact, extra search words]
static const KeyRow ROWS[] = {
    // #region Walking
    { S_WALK, "", "{W} {A} {S} {D}", 0, KM_WALK, 0, 0, 0, 0, NULL,
      "Walk. The mouse looks around.", NULL, 0, "WASD mouse" },
    { S_WALK, "", "{SHIFT}", SH, KM_WALK, 0, KF_FLYING, 0, 0, "run",
      "Run while the left SHIFT is held." },
    { S_WALK, "", "{SPACE}", 0, KM_WALK, 0, KF_FLYING, 0, 3, "jump",
      "Jump." },
    { S_WALK, "", "{F}", 0, KM_WALK, 0, 0, 0, 1, "fly",
      "Fly through walls and floors. Press F again to walk.", "walk again", KF_FLYING, "collision" },
    { S_WALK, "", "{TAB}", 0, KM_WALK, 0, 0, 0, 1, "spectator",
      "Switch to spectator mode, the free camera you select and edit from." },
    { S_WALK, "While flying", "{SPACE}", 0, KM_WALK, KF_FLYING, 0, 0, 3, "up",
      "Fly up." },
    { S_WALK, "While flying", "{CTRL}", CT, KM_WALK, KF_FLYING, 0, 0, 0, "down",
      "Fly down while the left CTRL is held." },
    { S_WALK, "While flying", "{SHIFT}", SH, KM_WALK, KF_FLYING, 0, 0, 0, "4x faster",
      "Fly four times faster while the left SHIFT is held." },
    // #endregion

    // #region Spectator
    { S_SPEC, "Moving the camera", "{W} {A} {S} {D}", 0, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, NULL,
      "Fly. The mouse looks around.", NULL, 0, "WASD mouse" },
    { S_SPEC, "Moving the camera", "{E} / {SPACE}", 0, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, "up",
      "Fly up." },
    { S_SPEC, "Moving the camera", "{Q}", 0, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, "down",
      "Fly down." },
    { S_SPEC, "Moving the camera", "{wheel}", 0, KM_SPECTATOR | KM_VOLUME, 0, KF_DRAFT, 0, 0, "speed",
      "Change how fast the camera flies.", NULL, 0, "mouse wheel base speed" },
    { S_SPEC, "Moving the camera", "{SHIFT}", SH, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, "4x faster",
      "Fly four times faster while the left SHIFT is held." },
    { S_SPEC, "Moving the camera", "{ALT}", AL, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, "4x slower",
      "Fly at a quarter of the speed while the left ALT is held." },
    { S_SPEC, "Moving the camera", "{LEFT} {RIGHT}", 0, KM_SPECTATOR, 0, 0, 0, 3, "viewpoints",
      "Fly to the previous or next of the map's saved viewpoints." },
    { S_SPEC, "Moving the camera", "{G}", 0, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 0, "player here",
      "Put the walking player at the camera's place: TAB walks on from here." },
    { S_SPEC, "Moving the camera", "{R}", 0, KM_SPECTATOR | KM_VOLUME, KF_LAST_REQUEST, 0, KB_EDITING, 3, "last request",
      "Fly back to where the last finished request was made." },
    { S_SPEC, "Moving the camera", "{P}", 0, KM_SPECTATOR | KM_EDIT | KM_VOLUME, 0, 0, 0, 0, "print the view",
      "Copy the camera's place to the clipboard as command-line options (--pos / --look), and print it." },
    { S_SPEC, "Moving the camera", "{TAB}", 0, VIEWS, 0, 0, 0, 1, "walk",
      "Go back to walking. Edit mode and volume mode stay on for when you come back." },
    { S_SPEC, "Showing more", "{O}", 0, KM_ANY_VIEW | KM_VOLUME, KF_HAS_BARRIERS, 0, 0, 3, "show barriers",
      "Show or hide the barriers, the map's invisible walls. Shown barriers can be selected.", "hide barriers",
      KF_BARRIERS },
    { S_SPEC, "Showing more", "{U}", 0, KM_ANY_VIEW | KM_VOLUME, KF_HAS_NOTES, 0, 0, 3, "show notes",
      "Show or hide the map's notes, text for editors that the game never shows. Shown notes can be clicked.",
      "hide notes", KF_NOTES },
    { S_SPEC, "Maps with variations", "{Y}", 0, VIEWS, KF_VARIATIONS, 0, 0, 2, "next variation",
      "Show the next variation of the map. Only the view changes; nothing is saved." },
    { S_SPEC, "Maps with variations", "{SHIFT+Y}", SH, VIEWS, KF_VARIATIONS, 0, 0, 0, "previous variation",
      "Show the previous variation of the map." },
    { S_SPEC, "Maps with variations", "{ALT+Y}", AL, VIEWS, KF_VARIATIONS, KF_SELECTION, 0, 3, "variation list",
      "Choose the variation to show from a list." },
    { S_SPEC, "Maps with variations", "{ALT+Y}", AL, VIEWS, KF_VARIATIONS | KF_SELECTION, 0, 0, 2, "their variation",
      "Choose which variation the selected objects show, or let them follow the map's.", NULL, 0, "follow" },
    { S_SPEC, "Maps with variations", "{SHIFT+O}", SH, KM_ANY_VIEW | KM_VOLUME, KF_VARIATIONS, 0, 0, 0, "variation overlay",
      "Show or hide what the variations change: changed objects are tinted, objects missing from this variation are "
      "outlines you can select.", "hide variation overlay", KF_VAROVERLAY, "tint absent" },
    // #endregion

    // #region Selecting and requests
    { S_SELECT, "Selecting", "{LMB}", 0, KM_SPECTATOR, 0, 0, 0, 1, "select",
      "Select the object under the crosshair. The HUD shows its group and its line in the map file." },
    { S_SELECT, "Selecting", "{SHIFT+LMB}", SH, KM_ANY_VIEW, 0, 0, 0, 0, "add / remove",
      "Add the object you point at to the selection, or take it out." },
    { S_SELECT, "Selecting", "{CTRL+LMB}", CT, KM_ANY_VIEW, 0, 0, 0, 0, "select its group",
      "Select the whole group the object belongs to." },
    { S_SELECT, "Selecting", "{CTRL+SHIFT+LMB}", CT | SH, KM_ANY_VIEW, 0, 0, 0, 0, "add its group",
      "Add the object's whole group to the selection." },
    { S_SELECT, "Selecting", "{RMB}", 0, KM_SPECTATOR, KF_SELECTION, 0, 0, 2, "clear selection",
      "Clear the selection." },
    { S_SELECT, "Requests", "{ENTER}", 0, KM_ANY_VIEW | KM_SNIP | KM_PEN | KM_VOLUME, 0, KF_DRAFT, KB_EDITING, 1, "request",
      "Write a request for the AI in the prompt box. The selection, regions, strokes and volumes go with it.",
      NULL, 0, "prompt" },
    { S_SELECT, "Requests", "{K}", 0, KM_ANY_VIEW | KM_VOLUME, KF_REQUESTS, 0, KB_EDITING, 3, "clear done request",
      "Take the newest finished request off the list (or close its terminal)." },
    { S_SELECT, "Requests", "{SHIFT+K}", SH, KM_ANY_VIEW | KM_VOLUME, KF_REQUESTS, 0, KB_EDITING, 0, "clear all done",
      "Take every finished request off the list." },
    { S_SELECT, "Requests", "{CTRL+K}", CT, KM_ANY_VIEW | KM_VOLUME, KF_REQUESTS, 0, KB_EDITING, 0, "close request n",
      "Close one request: press CTRL+K, then its number in the request list within 3 seconds (0 alone is 10; type "
      "all digits of a longer number, ENTER ends it early). A queued request is cancelled and a finished one leaves "
      "the list; a running one stops when you type its number once more.",
      NULL, 0, "cancel" },
    { S_SELECT, "Requests", "{CTRL+SHIFT+K}", CT | SH, KM_ANY_VIEW | KM_VOLUME, 0, 0, KB_EDITING, 0, "close coordinator",
      "Close the coordinator's terminal, the session that works through the requests. With requests still open, "
      "press it twice." },
    { S_SELECT, "In the prompt box", "{ENTER}", 0, KM_PROMPT, 0, 0, KB_EDITING, 0, NULL,
      "Send the request. With unsaved edits it is not sent: save them first, or use CTRL+S." },
    { S_SELECT, "In the prompt box", "{CTRL+S}", CT, KM_PROMPT, 0, 0, KB_EDITING, 0, NULL,
      "Save the edits, then send the request." },
    { S_SELECT, "In the prompt box", "{SHIFT+ENTER}", SH, KM_PROMPT, 0, 0, KB_EDITING, 0, NULL,
      "Start a new line." },
    { S_SELECT, "In the prompt box", "{CTRL+V}", CT, KM_PROMPT, 0, 0, KB_EDITING, 0, NULL,
      "Paste." },
    { S_SELECT, "In the prompt box", "{ESC}", 0, KM_PROMPT, 0, 0, KB_EDITING, 0, NULL,
      "Close the box without sending. The text is thrown away." },
    // #endregion

    // #region Snip and volumes
    { S_SNIP, "Snip mode", "{C}", 0, KM_ANY_VIEW | KM_VOLUME, 0, 0, 0, 2, "snip",
      "Start snip mode: the camera stops and you mark parts of the screen for a request. Edit mode and volume "
      "mode end.", NULL, 0, "regions" },
    { S_SNIP, "Snip mode", "{LMB} drag", 0, KM_SNIP, 0, 0, 0, 1, "mark a region",
      "Drag out a region. It replaces the regions you had." },
    { S_SNIP, "Snip mode", "{SHIFT+LMB} drag", SH, KM_SNIP, 0, 0, 0, 0, "add a region",
      "Drag out one more region." },
    { S_SNIP, "Snip mode", "{D}", 0, KM_SNIP | KM_PEN, 0, 0, 0, 1, "pen on / off",
      "Turn the pen on or off. With the pen a drag draws a stroke (S1, S2 …) that goes with the request." },
    { S_SNIP, "Snip mode", "{ESC} / {C} / {RMB}", 0, KM_SNIP | KM_PEN, 0, 0, 0, 1, "leave snip",
      "Leave snip mode. The regions and strokes are dropped." },
    { S_SNIP, "The pen", "{LMB} drag", 0, KM_PEN, 0, 0, 0, 1, "draw",
      "Draw a stroke." },
    { S_SNIP, "The pen", "{1} .. {4}", 0, KM_PEN, 0, 0, 0, 2, "colour",
      "Pick the colour: 1 red, 2 yellow, 3 blue, 4 white." },
    { S_SNIP, "The pen", "{F}", 0, KM_PEN, 0, 0, 0, 3, "free hand",
      "Draw free hand." },
    { S_SNIP, "The pen", "{L}", 0, KM_PEN, 0, 0, 0, 3, "line",
      "Draw straight lines." },
    { S_SNIP, "The pen", "{A}", 0, KM_PEN, 0, 0, 0, 3, "arrow",
      "Draw arrows." },
    { S_SNIP, "The pen", "{O}", 0, KM_PEN, 0, 0, 0, 3, "circle",
      "Draw circles." },
    { S_SNIP, "The pen", "{BACKSPACE}", 0, KM_PEN, KF_STROKES, 0, 0, 2, "remove stroke",
      "Remove the last stroke." },
    { S_SNIP, "The pen", "{SHIFT+BACKSPACE}", SH, KM_PEN, KF_STROKES, 0, 0, 0, "remove all strokes",
      "Remove every stroke." },
    { S_SNIP, "Volume mode", "{V}", 0, KM_ANY_VIEW | KM_BARRIER, 0, 0, 0, 2, "volume",
      "Start volume mode: mark boxes in the scene for a request. Edit mode ends." },
    { S_SNIP, "Volume mode", "{SHIFT+V}", SH, VIEWS, 0, 0, 0, 0, "volume around it",
      "Make a volume around the selection, or around the object under the crosshair when nothing is "
      "selected." },
    { S_SNIP, "Volume mode", "{LMB}", 0, KM_VOLUME | KM_BARRIER, 0, KF_DRAFT, 0, 1, "first corner",
      "Put the first corner on the surface you point at (on the sky: on the work plane)." },
    { S_SNIP, "Volume mode", "{LMB}", 0, KM_VOLUME | KM_BARRIER, KF_DRAFT, 0, 0, 1, "next step",
      "Put the opposite corner. Then set the height with the mouse or the wheel and press LMB again to add "
      "the box." },
    { S_SNIP, "Volume mode", "{ENTER}", 0, KM_VOLUME | KM_BARRIER, KF_DRAFT, 0, 0, 2, "add",
      "Add the box once its height is set." },
    { S_SNIP, "Volume mode", "{SHIFT+wheel}", SH, KM_VOLUME | KM_BARRIER, KF_DRAFT, 0, 0, 0, "height 4x faster",
      "Set the height four times faster." },
    { S_SNIP, "Volume mode", "{ALT+LMB}", AL, KM_VOLUME | KM_BARRIER, 0, 0, 0, 0, "corner on the plane",
      "Put the corner on the work plane, in the air. A click on the sky does this anyway." },
    { S_SNIP, "Volume mode", "{CTRL}", CT, KM_VOLUME | KM_BARRIER, 0, 0, 0, 0, "no snapping",
      "Place corners without snapping while held." },
    { S_SNIP, "Volume mode", "{N}", 0, KM_VOLUME | KM_BARRIER, 0, 0, 0, 3, "snap step",
      "Change the snap step: 0.1, 0.25, 0.5, 1 or 2 m (the same step as in edit mode)." },
    { S_SNIP, "Volume mode", "{PGUP} {PGDN}", 0, KM_BARRIER, 0, KF_DRAFT, 0, 0, "move the plane",
      "Raise or lower the work plane one snap step, when the first corner would land on it (the sky under "
      "the crosshair, or ALT held)." },
    { S_SNIP, "Volume mode", "{PGUP} {PGDN}", 0, KM_VOLUME, 0, 0, 0, 0, "up / down",
      "Raise or lower the active volume one snap step. Before a first corner that would land on the work plane "
      "(the sky under the crosshair, or ALT held), they move the plane instead." },
    { S_SNIP, "Volume mode", "{ESC} / {RMB}", 0, KM_VOLUME | KM_BARRIER, KF_DRAFT, 0, 0, 2, "cancel the box",
      "Cancel the box you are making." },
    { S_SNIP, "Volume mode", "{ESC} / {RMB} / {V}", 0, KM_VOLUME, 0, KF_DRAFT, 0, 3, "leave volumes",
      "Leave volume mode." },
    { S_SNIP, "The active volume", "{[} {]}", 0, KM_VOLUME, KF_VOLUMES, 0, 0, 3, "other volume",
      "Make the previous or next volume the active one." },
    { S_SNIP, "The active volume", "arrows", 0, KM_VOLUME, KF_VOLUMES, 0, 0, 3, "move volume",
      "Move the active volume one snap step. UP moves it away from you." },
    { S_SNIP, "The active volume", "{ALT} + arrows", AL, KM_VOLUME, KF_VOLUMES, 0, 0, 0, "grow a side",
      "Grow the active volume on that side (PGUP / PGDN: the top or bottom)." },
    { S_SNIP, "The active volume", "{ALT+SHIFT} + arrows", AL | SH, KM_VOLUME, KF_VOLUMES, 0, 0, 0, "shrink a side",
      "Shrink the active volume on that side." },
    { S_SNIP, "The active volume", "{DELETE}", 0, KM_VOLUME, KF_VOLUMES, 0, 0, 0, "remove volume",
      "Remove the active volume." },
    { S_SNIP, "The active volume", "{SHIFT+DELETE}", SH, KM_VOLUME, KF_VOLUMES, 0, 0, 0, "remove all volumes",
      "Remove every volume." },
    { S_SNIP, "The active volume", "{X}", 0, KM_VOLUME, KF_VOLUMES, 0, KB_EDITING, 0, "3D snip",
      "Mark the active volume as a 3D snip, or unmark it: the request then gets images of only what is "
      "inside it." },
    { S_SNIP, "The active volume", "{H}", 0, KM_VOLUME, KF_VOLUMES, 0, KB_EDITING, 0, "barrier here",
      "Add a barrier (an invisible wall) where the active volume is. The volume stays." },
    { S_SNIP, "Placing a barrier", "{ESC} / {RMB}", 0, KM_BARRIER, 0, KF_DRAFT, 0, 2, "cancel the barrier",
      "Stop placing the barrier and go back to edit mode." },
    // #endregion

    // #region Edit mode
    { S_EDIT, "", "{M}", 0, KM_SPECTATOR | KM_VOLUME, 0, 0, 0, 1, "edit mode",
      "Start edit mode: select with the mouse, then move, turn, copy or remove what you selected." },
    { S_EDIT, "", "{M} / {ESC}", 0, KM_EDIT, 0, 0, 0, 3, "leave edit mode",
      "Leave edit mode. With unsaved edits the first press only warns; press again within 3 seconds to leave." },
    { S_EDIT, "", "hold {RMB}", 0, KM_EDIT, 0, 0, 0, 2, "fly",
      "Fly while held: the mouse looks, W A S D / E / Q / SPACE move, the wheel sets the speed." },
    { S_EDIT, "", "{LMB}", 0, KM_EDIT, 0, 0, 0, 1, "select",
      "Select the object under the cursor." },
    { S_EDIT, "", "{RMB} click", 0, KM_EDIT, KF_SELECTION, 0, 0, 0, "clear selection",
      "Clear the selection with a short click." },
    { S_EDIT, "", "{LMB} on a note", 0, KM_EDIT, KF_NOTES, 0, 0, 0, NULL,
      "Select the note (only while notes are shown, U)." },
    { S_EDIT, "With objects selected", "{G}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 1, "grab",
      "Move the selection with the mouse." },
    { S_EDIT, "With objects selected", "{ALT+R}", AL, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 2, "rotate",
      "Turn the selection with the mouse." },
    { S_EDIT, "With objects selected", "{S}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 2, "scale",
      "Scale the selection with the mouse." },
    { S_EDIT, "With objects selected", "{R}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 2, "turn 90°",
      "Turn 90° about the vertical. Each object turns about its own centre or pivot, a whole group about the "
      "group's pivot." },
    { S_EDIT, "With objects selected", "{SHIFT+R}", SH, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "turn -90°",
      "Turn 90° the other way." },
    { S_EDIT, "With objects selected", "{ALT+SHIFT+R}", AL | SH, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "reset rotation",
      "Take the rotation off." },
    { S_EDIT, "With objects selected", "arrows", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "move a step",
      "Move the selection one grid step (it lands on the grid). UP moves it away from you." },
    { S_EDIT, "With objects selected", "{PGUP} {PGDN}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "up / down a step",
      "Move the selection one snap step up or down." },
    { S_EDIT, "With objects selected", "{CTRL} + arrows", CT, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "exact step",
      "Move exactly one step, without snapping to the grid." },
    { S_EDIT, "With objects selected", "{DELETE}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 3, "remove",
      "Remove the selection." },
    { S_EDIT, "With objects selected", "{CTRL+D}", CT, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "duplicate",
      "Copy the selection beside itself. Whole groups become new groups named \"<name> 2\"." },
    { S_EDIT, "With objects selected", "{CTRL+I}", CT, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "give an id",
      "Give the selected line an id, a number requests and game code can name it by. A whole group gets the "
      "group's id; lines of several statements each get the next free id.", "give the group an id", KF_GROUP },
    { S_EDIT, "With objects selected", "{J}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 3, "set pivot",
      "Put the pivot, the point it turns about, at the corner, edge or face nearest the cursor (a whole group: "
      "the group's pivot).", "set the group's pivot", KF_GROUP },
    { S_EDIT, "With objects selected", "{SHIFT+J}", SH, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "remove pivot",
      "Remove the pivot." },
    { S_EDIT, "With objects selected", "{T}", 0, KM_EDIT, KF_SELECTION, KF_NOTE, 0, 0, "movable",
      "Mark the selected lines as movable, so game code can move them; if all of them are, unmark them." },
    { S_EDIT, "With a note selected", "{G}", 0, KM_EDIT, KF_NOTE, 0, 0, 1, "move the note",
      "Move the note with the mouse: X / Y / Z lock an axis, CTRL snaps, LMB or ENTER apply, RMB or ESC "
      "cancel." },
    { S_EDIT, "With a note selected", "arrows", 0, KM_EDIT, KF_NOTE, 0, 0, 0, "move a step",
      "Move the note one snap step." },
    { S_EDIT, "With a note selected", "{DELETE}", 0, KM_EDIT, KF_NOTE, 0, 0, 3, "remove the note",
      "Remove the note." },
    { S_EDIT, "With a note selected", "{CTRL+D}", CT, KM_EDIT, KF_NOTE, 0, 0, 0, "duplicate the note",
      "Copy the note." },
    { S_EDIT, "With a note selected", "{CTRL+I}", CT, KM_EDIT, KF_NOTE, 0, 0, 0, "give it an id",
      "Give the note an id." },
    { S_EDIT, "With a note selected", "{SHIFT+U}", SH, KM_EDIT, KF_NOTE, 0, 0, 0, "edit the text",
      "Change the note's text: type, then ENTER." },
    { S_EDIT, "Adding", "{I}", 0, KM_EDIT, 0, 0, 0, 2, "add a model",
      "Open the model picker to add a shape or a model at the cursor." },
    { S_EDIT, "Adding", "{H}", 0, KM_EDIT, 0, 0, 0, 3, "add a barrier",
      "Start placing a barrier, an invisible wall, with the same clicks as a volume." },
    { S_EDIT, "Adding", "{SHIFT+U}", SH, KM_EDIT, 0, KF_NOTE, 0, 0, "add a note",
      "Add a note at the cursor: type its text, then ENTER." },
    { S_EDIT, "Adding", "{ALT+SHIFT+U}", AL | SH, KM_EDIT, 0, KF_NOTE, 0, 0, "note on the plane",
      "Add a note on the work plane, in the air." },
    { S_EDIT, "Snapping", "{N}", 0, KM_EDIT, 0, 0, 0, 0, "snap step",
      "Change the snap step: 0.1, 0.25, 0.5, 1 or 2 m." },
    { S_EDIT, "Snapping", "{SHIFT+N}", SH, KM_EDIT, 0, 0, 0, 0, "angle snap",
      "Change the angle snap: 1, 5, 15, 45 or 90°." },
    { S_EDIT, "Saving and undo", "{CTRL+S}", CT, KM_ANY_VIEW | KM_VOLUME, 0, 0, 0, 0, "save",
      "Save the edits to the map file." },
    { S_EDIT, "Saving and undo", "{CTRL+Z}", CT, KM_ANY_VIEW | KM_VOLUME, 0, 0, 0, 0, "undo",
      "Undo the last edit." },
    { S_EDIT, "Saving and undo", "{CTRL+SHIFT+Z}", CT | SH, KM_ANY_VIEW | KM_VOLUME, 0, 0, 0, 0, "redo",
      "Redo the edit you undid." },
    { S_EDIT, "Saving and undo", "{CTRL+Y}", CT, KM_ANY_VIEW | KM_VOLUME, 0, 0, 0, 0, "redo",
      "Redo, like CTRL+SHIFT+Z." },
    { S_EDIT, "Saving and undo", "{CTRL+SHIFT+DELETE}", CT | SH, KM_ANY_VIEW | KM_VOLUME, KF_FAILED_EDITS, 0, 0, 2,
      "clear failed edits",
      "Clear the red list of edits that could not be applied after the map file changed." },
    // #endregion

    // #region Grab, rotate, scale
    { S_MODAL, "", "the mouse", 0, KM_MODAL, 0, 0, 0, 0, NULL,
      "Set the value: grab follows the cursor, rotate turns, scale grows with the distance from the pivot." },
    { S_MODAL, "", "{X} {Y} {Z}", 0, KM_MODAL, 0, 0, 0, 1, "lock an axis",
      "Lock to that axis. Press it again for the object's own axis, a third time to unlock." },
    { S_MODAL, "", "{SHIFT+X} {SHIFT+Y} {SHIFT+Z}", SH, KM_MODAL, 0, 0, 0, 0, "lock a plane",
      "Lock to the plane of the other two axes." },
    { S_MODAL, "", "{0} .. {9} {.} {-}", 0, KM_MODAL, 0, 0, 0, 2, "type a value",
      "Type an exact value: metres, degrees or a scale factor. MINUS flips the sign, BACKSPACE deletes.", NULL, 0,
      "digits backspace" },
    { S_MODAL, "", "{CTRL}", CT, KM_MODAL, 0, 0, 0, 0, "snap",
      "Snap while held: to the snap step (set with N), to the angle snap (set with SHIFT+N), or a scale in steps of 0.1." },
    { S_MODAL, "", "{SHIFT}", SH, KM_MODAL, 0, 0, 0, 0, "10x finer",
      "Make the mouse ten times finer while held." },
    { S_MODAL, "", "{G} {R} {S}", 0, KM_MODAL, 0, 0, 0, 3, "grab / rotate / scale",
      "Switch to grab, rotate or scale, starting again from where the objects were." },
    { S_MODAL, "", "{LMB} / {ENTER}", 0, KM_MODAL, 0, 0, 0, 1, "apply",
      "Apply. One undo takes it back." },
    { S_MODAL, "", "{RMB} / {ESC}", 0, KM_MODAL, 0, 0, 0, 1, "cancel",
      "Cancel: everything goes back to where it was." },
    // #endregion

    // #region Rotate gizmo
    { S_GIZMO, "", "{LMB} drag a ring", 0, KM_EDIT, KF_GIZMO, 0, 0, 0, NULL,
      "Turn about that ring's axis (X red, Y green, Z blue). Letting go applies." },
    { S_GIZMO, "", "{LMB} drag the white ring", 0, KM_EDIT, KF_GIZMO, 0, 0, 0, NULL,
      "Turn about the axis you look along.", NULL, 0, "dial view axis" },
    { S_GIZMO, "", "{LMB} drag inside", 0, KM_EDIT, KF_GIZMO, 0, 0, 0, NULL,
      "Turn freely, like rolling a ball.", NULL, 0, "trackball" },
    { S_GIZMO, "", "{LMB} click a ring", 0, KM_EDIT, KF_GIZMO, 0, 0, 0, NULL,
      "Start a turn that stays open: the mouse turns, LMB or ENTER apply, RMB or ESC cancel." },
    { S_GIZMO, "", "while turning", 0, KM_MODAL, 0, 0, 0, 0, NULL,
      "Hold CTRL to snap to the angle snap or SHIFT to turn ten times finer, or type the angle (after a drag "
      "inside the ball: about the screen's vertical).", NULL, 0, "digits" },
    { S_GIZMO, "", "{L}", 0, KM_EDIT, 0, 0, 0, 0, "gizmo axes",
      "Switch the gizmo between the world's axes and the object's own.", NULL, 0, "global local" },
    // #endregion

    // #region Draw mode (the tool keys: drawkeys.c, docs/painting.md 18.3; keep these rows in step with it)
    { S_DRAW, "", "{B}", 0, VIEWS, 0, 0, 0, 2, "draw",
      "Start draw mode: paint on the surfaces. Edit mode and volume mode end." },
    { S_DRAW, "", "{ESC}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Cancel the shape you are drawing; else leave draw mode. With unsaved edits the first ESC only warns." },
    { S_DRAW, "", "{TAB}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Hide or show the draw panel." },
    { S_DRAW, "Tools", "{B}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the pencil." },
    { S_DRAW, "Tools", "{E}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the eraser." },
    { S_DRAW, "Tools", "{S}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the spray." },
    { S_DRAW, "Tools", "{G}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the paint bucket." },
    { S_DRAW, "Tools", "{SHIFT+G}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the gradient." },
    { S_DRAW, "Tools", "{L}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the line." },
    { S_DRAW, "Tools", "{SHIFT+L}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the curve." },
    { S_DRAW, "Tools", "{U}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pick the rectangle; press again to switch between outline and filled." },
    { S_DRAW, "Tools", "{SHIFT+U}", SH, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pick the ellipse; press again to switch between outline and filled." },
    { S_DRAW, "Tools", "{D}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the contour: draw an outline that fills." },
    { S_DRAW, "Tools", "{SHIFT+D}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the polygon: click its corners." },
    { S_DRAW, "Tools", "{M}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the rectangular marquee (select a rectangle)." },
    { S_DRAW, "Tools", "{SHIFT+M}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the elliptical marquee (select an ellipse)." },
    { S_DRAW, "Tools", "{Q}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the lasso (select free hand)." },
    { S_DRAW, "Tools", "{SHIFT+Q}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the polygonal lasso (select by corners)." },
    { S_DRAW, "Tools", "{W}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick the magic wand (select by colour)." },
    { S_DRAW, "Tools", "{V}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick move: move the selected pixels." },
    { S_DRAW, "Tools", "{R}", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pick blur." },
    { S_DRAW, "Tools", "{SHIFT+R}", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pick jumble: shuffle nearby pixels." },
    { S_DRAW, "Tools", "{I}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pick the eyedropper; press again to switch between the screen's colour and the paint's." },
    { S_DRAW, "Painting", "{LMB} drag", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Use the tool on the surface under the cursor (the bucket fills the face's rectangle or the UV island)." },
    { S_DRAW, "Painting", "{RMB} drag", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Use the tool with the background colour." },
    { S_DRAW, "Painting", "{ALT+LMB}", AL, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pick a colour for one click: the paint's, where it is opaque, else what the surface shows." },
    { S_DRAW, "Painting", "{SHIFT+LMB}", SH, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pencil and eraser: draw a straight line from the last point. Selections: add to the selection." },
    { S_DRAW, "Painting", "{SHIFT+ALT+LMB}", SH | AL, KM_DRAW, 0, 0, 0, 0, NULL,
      "Selections: keep only where the old and new selection overlap." },
    { S_DRAW, "Painting", "{X}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Swap the foreground and background colours." },
    { S_DRAW, "Painting", "{1} .. {5}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Pick a pen: 1 round, 2 square, 3 soft pencil, 4 eraser, 5 bucket that fills the whole region. (The effect "
      "toggles 1 .. 6 don't work in draw mode.)" },
    { S_DRAW, "Painting", "{[} {]}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Make the brush smaller or larger (1 to 256 texels)." },
    { S_DRAW, "Painting", "{CTRL+wheel}", CT, KM_DRAW, 0, 0, 0, 0, NULL,
      "Change the brush size." },
    { S_DRAW, "Painting", "{SHIFT+wheel}", SH, KM_DRAW, 0, 0, 0, 0, NULL,
      "Change the foreground colour's opacity in steps of 8." },
    { S_DRAW, "Selections", "{CTRL+A}", CT, KM_DRAW, 0, 0, 0, 0, NULL,
      "Select all of the region under the cursor." },
    { S_DRAW, "Selections", "{CTRL+D}", CT, KM_DRAW, 0, 0, 0, 0, NULL, "Deselect." },
    { S_DRAW, "Selections", "{CTRL+SHIFT+D}", CT | SH, KM_DRAW, 0, 0, 0, 0, NULL, "Select again what was selected last." },
    { S_DRAW, "Selections", "{CTRL+SHIFT+I}", CT | SH, KM_DRAW, 0, 0, 0, 0, NULL, "Invert the selection." },
    { S_DRAW, "Selections", "{ENTER}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Close the polygon or polygonal lasso, or end the curve." },
    { S_DRAW, "Moving the camera", "{wheel}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Move toward or away from the point under the cursor." },
    { S_DRAW, "Moving the camera", "{MMB} drag", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Orbit around the point under the cursor." },
    { S_DRAW, "Moving the camera", "{SPACE+LMB} drag", 0, KM_DRAW, 0, 0, 0, 0, NULL, "Pan." },
    { S_DRAW, "Moving the camera", "{SHIFT+MMB} drag", SH, KM_DRAW, 0, 0, 0, 0, NULL, "Pan." },
    { S_DRAW, "Moving the camera", "{LEFT} {RIGHT}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Fly to the previous or next viewpoint (the keyboard doesn't fly in draw mode)." },
    { S_DRAW, "Moving the camera", "{P}", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Copy the camera's place to the clipboard as command-line options (--pos / --look), and print it." },
    { S_DRAW, "The panel", "the panel", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Set the surface the cursor rested on: drag a slider, or click a field and type (ENTER or a click "
      "elsewhere applies, ESC cancels)." },
    { S_DRAW, "The panel", "{wheel} over the panel", 0, KM_DRAW, 0, 0, 0, 0, NULL,
      "Scroll the panel; over a slider or a field, step its value." },
    { S_DRAW, "Saving and undo", "{CTRL+S}", CT, KM_DRAW, 0, 0, 0, 0, NULL,
      "Save the paint, its unwraps and licence rows, and the map." },
    { S_DRAW, "Saving and undo", "{CTRL+Z}", CT, KM_DRAW, 0, 0, 0, 0, NULL,
      "Undo the last stroke or edit (one history with edit mode)." },
    { S_DRAW, "Saving and undo", "{CTRL+SHIFT+Z}", CT | SH, KM_DRAW, 0, 0, 0, 0, NULL, "Redo." },
    { S_DRAW, "Saving and undo", "{CTRL+Y}", CT, KM_DRAW, 0, 0, 0, 0, NULL, "Redo, like CTRL+SHIFT+Z." },
    { S_DRAW, "Saving and undo", "{CTRL+SHIFT+DELETE}", CT | SH, KM_DRAW, KF_FAILED_EDITS, 0, 0, 0, NULL,
      "Clear the red list of edits that could not be applied after the map file changed." },
    // #endregion

    // #region Panels and views
    { S_PANELS, "Anywhere", "{F1}", 0, ANYWHERE | KM_DRAW, 0, 0, 0, 0, "fewer hints",
      "Step through the HUD: with the key hints, without them, hidden, and back.", NULL, 0, "hide show hud" },
    { S_PANELS, "Anywhere", "{ESC}", 0, KM_WALK | KM_SPECTATOR, 0, 0, 0, 1, "keybindings",
      "Open the keybindings, when there is nothing else to close.", NULL, 0, "menu" },
    { S_PANELS, "Anywhere", "{1} .. {6}", 0, KM_WALK | VIEWS, 0, 0, 0, 0, "effects",
      "Turn an effect on or off: 1 volumetric fog, 2 distance fog, 3 SSAO, 4 SSIL, 5 bloom, 6 sun. Each starts "
      "as the map sets it.", NULL, 0, "toggle" },
    { S_PANELS, "Anywhere", "{L}", 0, KM_WALK | KM_SPECTATOR | KM_SNIP | KM_VOLUME, 0, 0, 0, 0, "flashlight",
      "Turn the flashlight on or off: a small light from the camera, where it looks, for dark places. Not part "
      "of the map; not in edit or draw mode.", NULL, 0, "torch lamp dark light" },
    { S_PANELS, "Anywhere", "{SHIFT+L}", SH, KM_WALK | KM_SPECTATOR | KM_SNIP | KM_VOLUME, 0, 0, 0, 0, "night vision",
      "Turn night vision on or off: a green view that amplifies the light there is and shows the shapes of "
      "unlit places. Not part of the map; not in edit or draw mode.", NULL, 0, "dark green" },
    { S_PANELS, "Anywhere", "{F2}", 0, ANYWHERE | KM_DRAW, 0, 0, 0, 0, "settings",
      "Open the graphics settings." },
    { S_PANELS, "Anywhere", "{F7}", 0, ANYWHERE | KM_DRAW, 0, 0, 0, 0, "map behaviour",
      "Turn the behaviour of the map's own code on (doors, platforms: runtime/map.c), or off: the map is then "
      "back as it is written. Its effects and text always run.", NULL, 0, "code run play" },
    { S_PANELS, "Anywhere", "{F8}", 0, ANYWHERE | KM_DRAW, 0, 0, KB_EDITING, 0, "accept map code",
      "Accept the map's own code as it is now, so the editor builds and runs it. Read runtime/ first.", NULL, 0, "trust" },
    { S_PANELS, "Anywhere", "{SHIFT+F8}", SH, ANYWHERE | KM_DRAW, 0, 0, KB_EDITING, 0, "accept, and changes",
      "Accept the map's own code and every change of it while this editor runs: for writing map code.", NULL, 0, "trust" },
    { S_PANELS, "Anywhere", "{F9}", 0, ANYWHERE | KM_DRAW, 0, 0, KB_EDITING, 0, "export",
      "Export the map as a stand-alone C program, into export/<map>-<time>/ (not while the map has an error)." },
    { S_PANELS, "Anywhere", "{F12}", 0, ANYWHERE | KM_DRAW, 0, 0, 0, 0, "screenshot",
      "Save a screenshot in screenshots/." },
    { S_PANELS, "Views", "{F3}", 0, VIEWS, 0, 0, 0, 0, "inspector",
      "Outline the objects by material, by shader or by how they are drawn, or turn the outlines off." },
    { S_PANELS, "Views", "{SHIFT+F3}", SH, VIEWS, 0, 0, 0, 0, "inspector panel",
      "Open the inspector panel: what each outline colour means." },
    { S_PANELS, "Views", "{F4}", 0, VIEWS, 0, 0, 0, 0, "buffer view",
      "Show one of the renderer's buffers instead of the image: albedo, normal, ORM, SSAO, SSIL and more." },
    { S_PANELS, "Views", "{SHIFT+F4}", SH, VIEWS, 0, 0, 0, 0, "previous buffer",
      "Show the previous buffer." },
    { S_PANELS, "Lists", "{F5}", 0, VIEWS, 0, 0, 0, 0, "ids",
      "Open the id panel: every line with an id." },
    { S_PANELS, "Lists", "{F6}", 0, VIEWS, 0, 0, 0, 0, "groups",
      "Open the groups panel: every group of the map." },
    { S_PANELS, "In any list", "type", 0, KM_LISTS, 0, 0, 0, 0, NULL,
      "Filter the list. CTRL+BACKSPACE clears the filter.", NULL, 0, "filter" },
    { S_PANELS, "In any list", "{UP} {DOWN}", 0, KM_LISTS, 0, 0, 0, 0, NULL,
      "Select the row above or below (PGUP / PGDN a page, HOME / END the first or last)." },
    { S_PANELS, "In the graphics settings", "{UP} {DOWN}", 0, KM_SETTINGS, 0, 0, 0, 0, NULL,
      "Select a row (the mouse selects too)." },
    { S_PANELS, "In the graphics settings", "{LEFT} {RIGHT}", 0, KM_SETTINGS, 0, 0, 0, 0, NULL,
      "Change the value (a click or the wheel too)." },
    { S_PANELS, "In the graphics settings", "{ENTER}", 0, KM_SETTINGS, 0, 0, 0, 0, NULL,
      "Step the value, or press the Reset or Close button." },
    { S_PANELS, "In the graphics settings", "{ESC} / {F2}", 0, KM_SETTINGS, 0, 0, 0, 0, NULL,
      "Close the settings." },
    { S_PANELS, "In the inspector panel", "{SPACE}", 0, KM_INSPECT, 0, 0, 0, 0, NULL,
      "Hide or show the selected kind's outlines." },
    { S_PANELS, "In the inspector panel", "{I}", 0, KM_INSPECT, 0, 0, 0, 0, NULL,
      "Show only the selected kind's outlines (CTRL+I while you type a filter)." },
    { S_PANELS, "In the inspector panel", "{ESC}", 0, KM_INSPECT, 0, 0, 0, 0, NULL,
      "Close the panel." },
    { S_PANELS, "In the id panel", "{ENTER}", 0, KM_IDS, 0, 0, 0, 0, NULL,
      "Fly to the line and select it." },
    { S_PANELS, "In the id panel", "{DELETE}", 0, KM_IDS, 0, 0, KB_EDITING, 0, NULL,
      "Remove the id (on a group: the group's id)." },
    { S_PANELS, "In the id panel", "{SHIFT+DELETE}", SH, KM_IDS, 0, 0, KB_EDITING, 0, NULL,
      "Remove the objects of that line." },
    { S_PANELS, "In the id panel", "{CTRL+I}", CT, KM_IDS, 0, 0, KB_EDITING, 0, NULL,
      "Give the selection an id." },
    { S_PANELS, "In the id panel", "{ESC} / {F5}", 0, KM_IDS, 0, 0, 0, 0, NULL,
      "Close the panel." },
    { S_PANELS, "In the groups panel", "{ENTER}", 0, KM_GROUPS, 0, 0, 0, 0, NULL,
      "Fly to the group and select it." },
    { S_PANELS, "In the groups panel", "{CTRL+R}", CT, KM_GROUPS, 0, 0, KB_EDITING, 0, NULL,
      "Rename the group." },
    { S_PANELS, "In the groups panel", "{DELETE}", 0, KM_GROUPS, 0, 0, KB_EDITING, 0, NULL,
      "Delete the group: press twice within 3 seconds." },
    { S_PANELS, "In the groups panel", "{CTRL+D}", CT, KM_GROUPS, 0, 0, KB_EDITING, 0, NULL,
      "Copy the group as a new group." },
    { S_PANELS, "In the groups panel", "{CTRL+N}", CT, KM_GROUPS, 0, 0, KB_EDITING, 0, NULL,
      "Make a new group of the selection." },
    { S_PANELS, "In the groups panel", "{CTRL+G}", CT, KM_GROUPS, 0, 0, KB_EDITING, 0, NULL,
      "Put the selection into the group." },
    { S_PANELS, "In the groups panel", "{CTRL+Y}", CT, KM_GROUPS, KF_VARIATIONS, 0, 0, 0, NULL,
      "Show the group as it is in the next variation (or following the map)." },
    { S_PANELS, "In the groups panel", "{CTRL+SHIFT+Y}", CT | SH, KM_GROUPS, KF_VARIATIONS, 0, 0, 0, NULL,
      "Show the group as it is in the previous variation." },
    { S_PANELS, "In the groups panel", "{ESC} / {F6}", 0, KM_GROUPS, 0, 0, 0, 0, NULL,
      "Close the panel." },
    { S_PANELS, "In the model picker", "{ENTER}", 0, KM_PICKER, 0, 0, KB_EDITING, 0, NULL,
      "Place the shape or model at the cursor." },
    { S_PANELS, "In the model picker", "{ALT+ENTER}", AL, KM_PICKER, 0, 0, KB_EDITING, 0, NULL,
      "Place a shape on the work plane (models always need a surface)." },
    { S_PANELS, "In the model picker", "{ESC} / {I}", 0, KM_PICKER, 0, 0, KB_EDITING, 0, NULL,
      "Close the picker (I only while nothing is typed)." },
    { S_PANELS, "In the list of variations", "{ENTER}", 0, KM_VARLIST, 0, 0, 0, 0, NULL,
      "Show that variation (with objects selected: on them)." },
    { S_PANELS, "In the list of variations", "{ESC}", 0, KM_VARLIST, 0, 0, 0, 0, NULL,
      "Close the list." },
    // #endregion
};
#define ROW_COUNT ((int)(sizeof(ROWS) / sizeof(ROWS[0])))

int KeyRowCount(void) { return ROW_COUNT; }
const KeyRow *KeyRowAt(int i) { return i >= 0 && i < ROW_COUNT ? &ROWS[i] : NULL; }
int KeySectionCount(void) { return SECTION_COUNT; }
const char *KeySectionName(int s) { return s >= 0 && s < SECTION_COUNT ? SECTIONS[s] : NULL; }
bool KeySectionEditing(int s) { return s >= 0 && s < SECTION_COUNT && SECTION_EDITING[s]; }

bool KeyRowInBuild(const KeyRow *r, bool editing)
{
    if (editing) return r->only != KB_VIEWING;
    return r->only != KB_EDITING && !KeySectionEditing(r->section);
}

bool KeyRowApplies(const KeyRow *r, const KeyContext *c)
{
    return KeyRowInBuild(r, c->editing)
        && (r->modes & c->mode) != 0
        && (c->facts & r->need) == r->need
        && (c->facts & r->unless) == 0;
}

bool KeyRowInStrip(const KeyRow *r, const KeyContext *c)
{
    if (!r->hint || !r->hint[0] || !KeyRowApplies(r, c)) return false;
    return c->mods ? r->mod == c->mods : r->rank > 0;
}

const char *KeyRowHint(const KeyRow *r, const KeyContext *c)
{
    return r->hintOn && (c->facts & r->onFact) ? r->hintOn : r->hint;
}
