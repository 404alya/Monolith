# Painting

Draw mode (**B**) lets you paint marks, signs, decals and pixel art straight onto boxes, shapes and models of the open map, without a request. The tools, keys and colour picker follow Aseprite. Linux editor only.

Paint is a layer over the material: an object keeps its look (shader, textures, glow) everywhere you haven't painted, and a map nobody painted is drawn exactly as before.

## Paint on a wall

1. Open a map and press **Tab** for spectator mode.
2. Press **B**. The draw panel appears on the left and the cursor is free.
3. Aim at the wall. The panel's top line says what the cursor rests on and where its paint goes ("box line 120 #3, face +z: concrete atlas 1024x512 ..."), or why it can't be painted. A ring on the surface shows the texels the brush will cover.
4. Pick a colour in the panel (or press **X** to swap foreground and background). The brush is the pencil with size 4 to start.
5. Drag with the left button to paint with the foreground colour. The right button paints with the background colour.
6. Press **Ctrl+S** to save. **Ctrl+Z** undoes a stroke.
7. Press **Esc** to leave draw mode (with unsaved paint, the first press only reminds you).

The first stroke on a face allocates a rectangle for it, as one undoable edit: a `paint` line at the end of the map (under `# paint (draw mode)`), the material's `paint` key, and an `id` on the object's line. A stroke that runs over onto another face of the same box gives that face its rectangle too (still one undo step).

## Moving the camera

The mouse moves the camera, since the keyboard letters belong to the tools.

| Input | Action |
|---|---|
| wheel | move toward / away from the point under the cursor |
| middle-drag | orbit around that point |
| **Space** + drag, or **Shift** + middle-drag | pan |
| **←** / **→**, **P** | fly to a viewpoint; print the view |

WASD does not fly in draw mode. The edit, volume and snip modes (**M**, **V**, **C**) are reached from spectator mode: leave draw mode first.

## Tools

Each tool works on one face's rectangle (or one model part) and is one undo step. Press **Shift** with the key for the second tool.

| Key | Tool |
|---|---|
| **B** | pencil: round, square (pixel-exact) or soft brush |
| **E** | eraser (makes the paint transparent again) |
| **S** | spray |
| **G** / **Shift+G** | paint bucket (contiguous, global by colour with a tolerance, or the whole face) / gradient (foreground to background, linear or radial) |
| **L** / **Shift+L** | line (Shift while dragging: 45° steps) / curve (drag the line, then click twice for its bends) |
| **U** / **Shift+U** | rectangle / ellipse; press again for the filled one (Shift while dragging: square / circle) |
| **D** / **Shift+D** | contour (a freehand filled shape) / polygon (clicks; click the first point or **Enter** to close) |
| **I** | eyedropper: the colour as you see it on screen (**I** again: the paint or surface colour instead) |
| **R** / **Shift+R** | blur / jumble |
| **V** | move the selected pixels (no selection: the whole face's paint) |

Selection tools: **M** / **Shift+M** rectangle / ellipse marquee, **Q** / **Shift+Q** lasso / polygonal lasso, **W** magic wand. **Shift** adds to the selection, **Alt** subtracts, **Shift+Alt** intersects. While a selection exists, every tool paints only inside it. A selection is never saved and never an undo step; it is dropped when you leave draw mode.

Not available: Aseprite's zoom and hand (the mouse moves the camera instead), slice, text, layers and frames.

## Keys

| Input | Action |
|---|---|
| left / right drag | use the tool with the foreground / background colour |
| **Shift**+click | pencil, eraser: a straight line from the last point |
| **Alt**+click | pick the colour: the paint where it is opaque, else what the surface shows |
| **1**–**5** | pencil round, square, soft; eraser; fill the whole face (the effect toggles wait while draw mode is on) |
| **[** / **]**, **Ctrl**+wheel | brush size, 1 to 256 texels |
| **Shift**+wheel | brush alpha |
| **X** | swap foreground and background colour |
| **Ctrl+A** / **Ctrl+D** | select the whole face under the cursor / deselect |
| **Ctrl+Shift+D** / **Ctrl+Shift+I** | reselect / invert the selection |
| **Enter** | close the polygon or lasso, end the curve |
| **Tab** | hide / show the panel |
| **Ctrl+Z** / **Ctrl+Shift+Z** | undo / redo strokes, in the same history as manual edits (also **Ctrl+Y**) |
| **Ctrl+S** | save |
| **Esc** | cancel the shape being drawn; else leave draw mode |

## The panel

The panel shows what the cursor last rested on and has these sections:

- **Target**: the object, the face or model part, the atlas and rectangle, or the reason it can't be painted.
- **Tools**: a grid of tool buttons and the options of the selected one (brush shape, size, hardness, pixel-perfect, spray width and speed, bucket mode and tolerance, gradient type, eyedropper source).
- **Colour**: a saturation / value square, a hue strip and an alpha strip, or a hex value (`#C83232` or `#C8323280`); click the background swatch to swap; the last colours are one click away. The palette row keeps your colours: `+` adds the foreground colour, **Shift**+click removes one, right click picks into the background.
- **Density** (or **Grid**, below): texels per metre of the paint on the target, with **Resize to density** and **Clear paint**. **Pixel look** switches the atlas to nearest-neighbour filtering so texels stay sharp.
- **Faces** (boxes and shapes): one button per face or part, each with a group number. Faces with the same number share one rectangle, so a stroke can run across them. **Apply** rewrites the target; **All separate** and **Sides together** set the buttons.

Drag a slider or click a number to type it (**Enter** or a click elsewhere applies, **Esc** cancels). Your choices (tool, brush, colours, palette, panel shown) are kept per map in `draw.ini` inside the package folder.

## Shapes and models

A shape is painted like a box, each part with a rectangle of its own: a cube's six faces, a sphere's `surface`, a cylinder's and capsule's `side`, `top` and `bottom`, a cone's `side` and `bottom`, a plane's `top` and `bottom`. The target line names the part ("cylinder side, line 12"). A round side's paint wraps once around it, and a stroke can cross the seam at the back without lifting the mouse.

A model part drawn with its own material paints into `textures/paint/<file>_s<N>.png`. A model whose texture coordinates can't carry paint (tiled, overlapping, a palette) gets an automatic unwrap on its first stroke, saved as a `.paintuv` file beside the model; this takes a moment on a big mesh. A model without a licence row in `ASSETS.md` can't be unwrapped.

## The paint grid

A map with a pixel-art look declares the grid its pixels lie on: `env paint.grid 24` (24 texels per metre) for the map, or `paint_grid 20` on one material (`paint_grid 0`: none); the map's `MAP.md` says which. On such a material the panel's section is **Grid** with no density slider: a paint texel is one pixel of the map's grid, and the texels of neighbouring boxes of that material meet where the boxes meet. Brush size 1 paints exactly one pixel. The first stroke into a new atlas on a grid also writes `paint_filter nearest` so the pixels stay sharp. **Fit to grid** gives a rectangle its cells again after a box was moved or resized.

## Saving and licences

**Ctrl+S** writes each changed atlas as a PNG under the package's `textures/paint/` (named `<material>.png`), each new unwrap beside its model, their `ASSETS.md` rows and sidecars, then the map. An atlas is recorded as made in monolith (painted by hand), CC0; an unwrap keeps its model's licence and attribution. A request needs everything saved first. Closing the editor with unsaved paint writes the atlases next to the unsaved map under `unsaved/`. If the map or an atlas changes on disk, your unsaved strokes are painted again on top.

## Paint in a game

A game built on the scene runtime can paint too, while it runs: marks, blood, scorches, footprints, pixel art. It loads the map with the `runtimePaint` option and calls `MS_PaintAt` (a point and the surface's normal) or `MS_PaintHit` (a hit it already has) with a brush: a size in metres or texels, a rotation, a colour, a disc, a square or an image, and a blend (over, replace, erase back to the map's own paint, multiply). The paint lands exactly on the surface it hits, cut at its edges, lit like it, and on the map's paint grid where it has one. It stays until the game calls `MS_PaintClearRuntime`, and it is never saved: the map and its atlases on disk don't change. A scene loaded without the option looks and runs exactly as before; with it, nothing changes until something is painted, and each material costs a little more only once it has paint.

A map can keep a material out of it: `paint_runtime off` on the material, or `env paint.runtime 0` for the whole map (then `paint_runtime on` on the materials a game may paint). Some surfaces can't take paint in a game: a model part whose texture coordinates can't carry paint and that has no `.paintuv` file (the unwrap is only made in the editor), the boxes of a movable object, a face longer than 2048 texels at its grid or density (a big ground plane), and the surfaces of the Limits below. Each call says why with its result. In monolith, `--runtime-paint` loads a map this way for shots and tests (`docs/command-line.md`); draw mode is off then.

## Limits

Paint is stored in a *paint atlas*: one PNG per material, in which each painted face or model part has a rectangle of texels (texture pixels). Paint can't go on lights, the sky, skinned (skeleton) models, or a material whose shader already uses three or more textures. Only the colour (albedo) is painted. A rectangle is at most 2048 texels on a side, an atlas at most 4096 x 4096 ("the paint atlas of <material> is full at 4096x4096: lower the density").

Full reference: [docs/painting.md](../docs/painting.md), [docs/code/drawmode.md](../docs/code/drawmode.md)
