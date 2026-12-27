# Fog banks

Separate, soft patches of mist that a map places with a line of text: over a lake, in a valley, around a ruin. This page is the
design: the statement, the renderer's pass, and why it is built so.

| Wanted | Use |
|---|---|
| the whole view fades into haze with the distance | `env fog.*` (distance fog), `fogzone` to change it by place |
| thin haze everywhere, with light shafts | `env volumetricFog.*` |
| mist with a place and a shape, clear air around it | `fogbank` |

## 1. The statement

```
fogbank x y z sx sy sz density <d> [rot <yaw> <pitch> <roll>] [color <r> <g> <b>] [soft <s>]
        [noise <amount> <size>] [drift <vx> <vy> <vz>]
```

| Key | Unit, range | Default | Meaning |
|---|---|---|---|
| `x y z` | m | required | the middle of the bank's **floor** (as `block`): on a lake, `y` is the water's height |
| `sx sy sz` | m, above 0 | required | its full size; the footprint is an ellipse in `sx` x `sz` |
| `density` | 1/m, 0 to 10 | required | extinction in its thickest part: 0.05 lets trees 20 m behind show through, 0.3 hides them |
| `rot` | degrees | 0 0 0 | turns it about the middle of its floor, in `box … rot`'s order |
| `color` | sRGB 0 to 255 | 236 240 244 | what the mist scatters (its albedo), not a glow |
| `soft` | 0 to 1 | 0.6 | how much of the radius the edge fades over: 1 from the middle outwards, 0 only the last few per cent |
| `noise` | 0 to 1, m (0.1 to 1000) | 0.7, about a third of the smaller footprint side (2 to 40) | how far patches are eaten out of it, and how large they are |
| `drift` | m/s | 0 0 0 | how fast the patches move through the bank. The bank itself stays where it is |

`fogbank 0 0 -40 60 7 25 density 0.12` alone is a finished bank.

**A bank is an entity, like a light:** `id`, `group`, `repeat`, `only` / `except`, `variant` work on it, and it may stand in
a part file. Its line takes no `pivot` or `movable` (as a light's doesn't); a group's pivot turns the banks in the group along. That is what makes every edit op, group op, dump and variation cover it without a second set of rules. It has
no collider, casts no shadow, isn't hit by a raycast through the level, and doesn't widen `MS_Scene.bounds` (the shadow and volume caches
are fitted to those). A new statement changes how no existing map reads, so the map format's version stays; `CM_VERSION` goes up.

## 2. The renderer's interface

Each frame, between `R3D_Begin` and `R3D_End`, the runtime calls `R3D_PushFogBanks(banks, count, steps)`. R3D copies the array and forgets
it after `R3D_End`. The runtime works out each bank's noise offset (`drift` x the effect clock) in double precision, modulo the noise's
period, so nothing jumps after hours of play.

R3D culls the banks against the camera's view and writes those left into an RGBA32F texture, six texels each. The texture grows as needed: there
is no limit on the number, and WebGL 2, which has no storage buffers, reads it the same way. With no bank in view nothing is drawn, uploaded
or allocated. The render targets, the noise volume (64³, one byte a texel, made on the CPU) and the shaders are made when the first bank is
seen.

## 3. The passes

1. **March** (`deferred/fogbank.frag`, half resolution): only in the banks' screen rectangle, and only between the points where the ray
   enters and leaves a bank. It writes the light toward the eye and the transmittance, and in a second target the first, last and mean
   distance of what it met. It stops when less than 1 % gets through. A step outside every bank's shape reads no noise, and a bank that is
   alone in its group is read from the texture once a pixel instead of once a step.
2. **Compose** (`deferred/fogbank_compose.frag`, full resolution): `scene = light + scene x transmittance`, upsampled with depth like the volumetric fog.

They run after the distance and volumetric fog and before the forward pass. Those two passes stay as they are, and banks also work without them.

**Banks over each other.** Banks whose boxes touch are marched together, their densities added at every step, so there is no order to flip.
Groups that don't touch are blended back to front; two separate boxes always have a plane between them, and the side the
eye is on decides, so the order can change only while neither covers the other. A ring of groups covering each other is
marched as one.

**With the other fogs.** Light from a bank at distance *t* is dimmed by the haze up to *t*, and the haze in front of it stays: per step
`a (L K(t) + H(t))`, where *a* is the step's opacity, *K* what the haze lets through up to *t* and *H* the haze's own light up to *t*. A
far bank therefore fades into the haze's colour and never glows through it.

**With transparent surfaces.** Water, glass and unlit materials are drawn after the banks. With banks in view they use a variant of their
shader (`FOG_BANKS`) that reads the two targets and fogs the surface by the part of the bank in front of it. Maps without banks never
compile or use the variant.

**Every term** depends on the world position and the view ray. Only the start offset of the steps is per pixel, a fixed pattern, so a still camera
gives a still image.

**The shape** is the upper half of an ellipsoid: full in the middle, 0 at the border (`soft` sets how far inside it starts to thin),
densest at the bottom and thinning out softly upwards, so the visible mist ends well below `sy`. The lowest 4 % of the height fade in: the
floor is no hard sheet. The noise takes patches away, first where the bank is thin. A second, wider noise makes swells: between
them the bank lies lower. Neither ever adds anything outside the bank. Patches are half as high as wide. The noise volume holds ranks
instead of raw gradient noise, which keeps so close to its mean that no patch would show.

## 4. Light

- **The sun,** with its shadow maps: shafts and tree shadows fall through a bank. The maps are read at every step: at every
  second one the start offsets show as stripes in a thick bank. Forward scattering brightens banks
  seen against the sun. The bank's own shade is estimated from the way left to its border and one noise lookup toward the sun.
  Light scattered in from the lit mist around keeps a shadowed part at 30 % of the sun's share.
- **The ambient light** of the map's sky, from above and below.
- **Lamps don't light banks.** Each would add its distance, cone and usually a shadow lookup to every step: about the sun's share of
  the march again per lamp, over the pixels where its range meets a bank. The way to add them would be one additive march per lamp,
  as the volumetric fog does.

## 5. Settings

| | potato | low | medium | high | ultra |
|---|---|---|---|---|---|
| steps through a bank | 6 | 8 | 10 | 14 | 18 |

Banks are part of what the map shows, not an effect: a preset makes them coarser, never absent. Key `1`, `--off 1` and
`volumetricFog` in the settings act on the volumetric fog only.

A bank with `drift` changes the picture while the camera stands still, so frame reuse is off while one is in the map, as with map code that animates.

## 6. Editing

The edit mode's operations and the edit script (`--apply-edits`, `--edit-script`; [code/mapedit.md](code/mapedit.md)) work on banks: `move`,
`turn`, `scale`, `size`, `duplicate`, `remove`, ids, groups, `variant`, `presence`. A bank turns and scales about the middle of its floor, and
`size` keeps the floor. Two commands are its own: `fogbank-add` writes a new line, `fogbank-set` changes the keys of selected lines.
A bank has no surface, so a click in the view can't select it: select its line, its id or its group. Selected,
it shows its box, and the edit mode moves, turns and scales it like any object.
`--dump-scene` and `--dump-scene-diff` list a `fogbank` line per bank.

Built without `MS_PATCHED_R3D` the runtime reads the statement and draws no banks.
