# `src/varview.c`: the editor's view of variations

Phase 3 of the variations round ([variations.md](../variations.md) §8.1, §8.2): what the editor shows of a map's variations and how it changes the one on screen. Edits of variation data (the variant ops, requests) are `mapedit.c` / `editmode.c` / `launcher.c`'s; switching itself is the runtime's (`MS_SetVariation`, `MS_SetGroupVariation`).

## The variation on screen

A view setting: the runtime's own number (`MS_GetVariation`), never a copy in the editor and never written to the map. The editor starts in the one `--variation` loaded (`MS_LoadOptions.variation`); a hot reload or live edit keeps it inside the runtime (the HUD reads `MS_GetVariation` every frame, so it follows whatever the runtime holds after a reload); a renderer restart (a new shadow map size) sets `loadOpt.variation` to the one on screen first.

| Key (spectator and edit mode, not draw mode; `main.c`) | Does |
|---|---|
| Y / SHIFT+Y | `VarViewStep(+1 / -1)`: the next / previous number, wrapping |
| ALT+Y | `VarViewOpenList`: the list (below) |
| SHIFT+O | the overlay on / off (`gfx.variationOverlay`, the setting `variation_overlay`, saved at once; default off); a `--shot`'s own flag is `--show-variations` |
| F2, the *Variation* row | the same step (`PANEL_VARIATION`, `settingspanel.c`); only on a map with variations |
| F6, CTRL+Y / CTRL+SHIFT+Y | the highlighted group's variation for viewing (`VarViewSetGroup`; [groupspanel.md](groupspanel.md)) |

A switch that took (code 0) makes `main.c` re-apply the environment exactly as after a reload (`ApplyEnvironment`: the map's environment, quality settings, `--fx`, the 1–6 toggles, the render resolution) and remap the selection (`designer.version` reset); `VarView.generation` counts switches for `FrameKey` (with `MS_GetVariation`). A refused one (code 1: `MS_SetVariation` returns false, as its stub does until run-time switching is built) copies `MS_LastError()` behind what was tried ("can't show variation 1: …") into `VarView.error`, which the HUD line shows in `UI_ERROR` for 6 s. Nothing else is done about it: no reload as a workaround.

## The HUD line

`VarViewDrawHud`, the first line under the status line in spectator and edit mode, only on a map with variations: `variation: winter » thaw (2 of 3)` (its path from the outermost parent, `»` because the UI font has no `›`; its number of the highest number), drawn with `UiHudText` (map data never goes through hint markup), then the refusal mark. With the overlay on a second line is its legend: a mark per colour.

## The list (ALT+Y)

The shared `UiList` (`ui.h`) over the map's variations: number, path, what the variation changes itself (`MS_Variation` counts: variants, only, except, swaps, env keys; 0: "the map as written"), an `on screen` mark (`UI_OK`). Typing filters by path or number; ENTER switches (`VarViewSet`) and closes, ESC closes. It opens on the row on screen, takes every key while open (and two frames after), frees the cursor and steps the inspector aside as the other lists do.

**With objects selected** (`VarViewOpenList(vv, designer.selected, count)`, added after the round at the developer's request) the list is for them: their entities go into `VarView.targets`, the title says how many, the first row is *follow* (`MS_VARIATION_FOLLOW`: their group's variation, else the map's) and the row of their common own variation is marked `now` (*follow* when they differ). ENTER sets it for all of them in one rebuild (`VarViewSetTargets` → `MS_SetEntityVariations`; `VarViewListUpdate` returns 3: the environment is the map's and needs no re-apply). `VarViewVariesText` starts with `shown in <path> (its own); ` for an entity with its own variation (the crosshair line and the id panel). After any switch `main.c` keeps the selection's indices (`DesignerAdoptVersion`: object indices are the same in every variation) instead of remapping it by geometry, which lost objects that moved in the new variation.

## The overlay (SHIFT+O)

Per entity the OR of `MS_EntityVaries` over **every** variation (not only the one on screen: the overlay shows what the map varies, wherever you are) plus the `except` prefix (`MS_EntityPresenceKind`), rebuilt into `VarView.bits` / `ents` when the scene or its version changes. Each entity with any bit is drawn by `VarViewDrawOverlay` in the designer's 3D overlay pass (`DesignerBeginOverlay3D`, `DesignerDrawObjTint` / `DesignerDrawObjWires`: the selection's outlines), in one colour chosen by priority: `only` green / `except` red, else geometry orange, shadow violet, look blue (module constants `VAR_*`, scene-side colours, not UI tokens); a material changed by a swap or `in … material` adds a thin cyan outline (alone when nothing else varies). Lights are 0.4 m cubes. Present objects: a translucent tint (depth-tested, no depth writes) and the outline; objects the variation on screen leaves out (`MS_EntityPresent` false): a faint outline on top of everything.

While it is on, `DesignerShowAbsent` makes the designer's pick take absent objects too: the nearest whose bounds (`MS_ObjectBounds`: where it would be) the ray enters in front of the visible hit (lights aside, barriers only with the barrier overlay), so they are pointed at, selected and edited like any object. The runtime's raycasts skip them (Stream A), so this is the editor's own test, by bounds, not triangles.

`VarViewDrawLabel` (2D, after the gizmo and the crosshair): for the object under the crosshair (or the edit mode's cursor) with variation data, a panel beside its hit point with one line per variation that changes it, `name: what` from `MS_EntityVariantText` (the variant's keys, with the model file, shape kind, shadow and material values; `present` / `absent`; a group key; "material swapped or changed"), made when the hovered entity or the scene version changes.

**Not drawn:** a moved or resized object's base place as a dashed outline. The runtime overwrites the base records with the loaded variation's (`ResolveVariation`, Stream A) and keeps no copy, so the base bounds of a varied object are not available cheaply; this waits for Phase 2's copy of the map as written.

## Words for other modules

`VarViewVariesText(entity, prefix)` (the crosshair line `varies: …` in `DesignerDrawHud`, the id panel's column), `VarViewGroupText(name)` (the groups panel's column), `VarViewPath(v)`, `VarViewEntityOf(obj)`. They return one shared scratch string that only grows (freed by `VarViewFree`), so drawing allocates nothing once it has grown; valid until the next call.

## Flags

`--variation <n|name>` starts the editor in it; `--show-variations` draws the overlay into a `--shot` (its legend and label with `--shot-hud`); `--input-script` drives Y, ALT+Y, SHIFT+O and the list in a shot.
