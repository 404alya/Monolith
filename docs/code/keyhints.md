# keytable.c, keyhints.c: the key table and the HUD's key-hint strip

One table of the editor's keys (`src/keytable.c`, `keytable.h`) feeds three views: the keybindings
panel behind **ESC** (`src/keyspanel.c`), the key-hint strip on the HUD (`src/keyhints.c`), which
lists the keys that do something *now*, and [../keys.md](../keys.md), the list for people, written
from the table by its unit test. Because all of them read the same rows, a key can't be documented in
one and missing from another. The table is pure data (no window, no scene), like `src/drawkeys.c` for
the draw mode's tools; draw mode keeps its own tool table and panel (its rows here only describe them:
keep them in step with `drawkeys.c`).

## Rows

```c
typedef struct {
    int section;            // the panel's section (its tab)
    const char *sub;        // the sub-heading inside the section ("" none): the state the key needs
    const char *keys;       // UiHints markup of the caps: "{CTRL+LMB}", "{1} .. {6}", "hold {RMB}"
    unsigned char mod;      // KMOD_* the key needs held (the caps name them; the test checks it)
    unsigned modes;         // KM_* where it works
    unsigned need, unless;  // KF_* facts it needs all of / none of
    unsigned char only;     // KB_EDITING (the Linux editor only) / KB_VIEWING / 0
    unsigned char rank;     // the strip shows it with no modifier held: 1 first, 2, 3 (0: never)
    const char *hint;       // the strip's words (<= KEY_HINT_MAX = 24 bytes); NULL: panel only
    const char *action;     // the panel's text: what happens, starting with a verb
    const char *hintOn;     // the strip's words while `onFact` holds ("hide barriers"); NULL none
    unsigned onFact;
    const char *words;      // extra search words (names the text no longer uses: "WASD", "follow")
} KeyRow;
```

The rules for a row: one key, or a direction pair (`{LEFT} {RIGHT}`, `{PGUP} {PGDN}`), per row; a
key and its SHIFT form are two rows, so the strip's SHIFT view lists exactly the SHIFT half. The
condition a key needs goes into the sub-heading (or the row's facts), not into the sentence. The
panel's text and the strip's words are written together, so they say the same thing.

- **Modes** (`KM_*`, exactly one per frame): walk (flying is a fact), spectator, edit, modal (grab /
  rotate / scale, a gizmo turn, a note's move), snip, pen, volume, barrier placement, the model
  picker, prompt (any typing), settings, the id panel, the groups panel, the inspector panel, the
  list of variations, draw.
- **Facts** (`KF_*`): flying, objects selected, a whole group, a note selected, the map has
  variations, barriers / notes / the variation overlay shown, a request listed, a finished request
  to fly back to, failed edits listed, an active volume, pen strokes, a placement draft (a corner
  down), the rotate gizmo shown, the map has barriers / notes (O and U are hinted only then).

## Context

`KeyContext { mode, facts, mods, editing }`. `main.c` fills a `KeyHintsState` of plain answers every
frame (panels open, modes, selection, overlays, launcher, edit state), and `KeyHintsContext` turns it
into the context: the mode by precedence (a panel, then walk / draw, then the modal, typing,
placement, snip / pen, volume, edit, spectator), the facts, and the modifiers held (`IsKeyDown`, so an
`--input-script` `down CTRL` drives it). `KeyRowApplies(row, ctx)`: the build, the mode and the facts
match. `KeyRowInStrip(row, ctx)`: it applies, has a hint, and with no modifier held it has a rank;
with modifiers held its `mod` is exactly those (Blender's status bar). `KeyRowHint` picks `hintOn`
while its fact holds.

## The strip

`KeyHintsDraw`: only in walk, spectator, edit mode and the modal. The rows in rank order (then table
order; with a modifier held, table order), as `{KEY} words` items with `|` separators, on at most two
`UI_HUD_LINE` lines in the left half of the screen, the lower edge 6 px above the map message line;
an item that doesn't fit is dropped (a later, shorter one may still fit). A measuring pass and a
drawing pass lay out the same items: nothing is allocated or stored.

`main.c` draws it with the HUD (F1) when the setting is on (`gfx.keyHints`, settings key `key_hints`,
default on; in a `--shot` only with `--key-hints`), not while the keybindings menu or panel is open and
not while a spectator toast is up (it makes way, as it does for the snip / pen / volume / barrier help
bars, whose modes it doesn't show in). **F1** steps through the HUD: with the hints → without them
(saved) → hidden → all of it again.

## Checks

`./build.sh test keytable` (`tests/unit/keytable_test.c`): every row has a valid section, a mode and a
description; hints fit; a ranked row has a hint; the caps' modifiers equal `mod`; no two rows give the
same key the same job (a shared cap and modifier, an overlapping mode and build, facts that can hold
together); every section has rows in each build it is shown in; and `docs/keys.md` equals what the
table makes (`./build.sh test keytable -- --write` rewrites it).

## Known key collisions (2026-12-11, not changed)

A survey of the input code for the rewrite found keys that do two things in one frame. No key's
behaviour was changed in that round; they wait for the developer:

1. Volume mode, **CTRL+SHIFT+DELETE**: `VolumeInput` doesn't check CTRL, so it clears every volume
   (`designer.c`, the DELETE keys) while `EditModeUpdate` clears the failed-edits list.
2. **ESC** while **CTRL+K** waits for a number: it cancels the wait and, in the same frame, leaves edit
   mode, volume mode or draw mode (or cancels a shape).
3. Draw mode, **CTRL+K** then **1**–**5**: the digit closes request n and also switches the pen.
4. Barrier placement, **RMB**: the press cancels the barrier and a short click's release then also
   clears the selection.
5. Barrier placement, **V** / **C**: V silently ends the barrier; C ends it and starts snip mode.
