# Reflection probes

Reflections that stay when the camera turns. Screen-space reflections (SSR, `env ssr.*`) can only show what is on the screen: looking down at
a wet street, the signs above it are outside the picture and their reflections go. A probe is a picture of its surroundings in all
directions, taken once from a fixed point. This page describes the statement, the capture, the lookup, and why it is built so. The code: `runtime/monolith_scene.c`, region "Reflection
probes", and R3D patch 64.

A pixel's reflection comes from the first of these that has something:

1. SSR, where its ray hits something on the screen (it fades out toward the screen's border);
2. the probes whose box the pixel is in;
3. the ambient map made from the sky.

## 1. The statement

```
probe x y z sx sy sz [eye <dx> <dy> <dz>] [rot <yaw> <pitch> <roll>] [fade <m>]
```

| Key | Unit, range | Default | Meaning |
|---|---|---|---|
| `x y z` | m | required | the middle of the box's **floor** (as `block` and `fogbank`) |
| `sx sy sz` | m, above 0 | required | the box's full size: the room, or the piece of street between the house fronts |
| `eye` | m, inside the box | 0, half of `sy` but at most 1.7, 0 | where the picture is taken, from the middle of the floor |
| `rot` | degrees | 0 0 0 | turns the box about the middle of its floor, in `box … rot`'s order |
| `fade` | m, 0 to 100 | 0.5 | how far outside the box the probe fades out |

The box says which surfaces use the probe: make it the room, floor and walls included, or a piece of the street from front to front.

**A probe is an entity, like a light and a fog bank:** `id`, `group`, `repeat`, `only` / `except`, `variant` work on it, and it may stand in a part file.
It has no collider, casts no shadow, isn't hit by a raycast and doesn't widen `MS_Scene.bounds`. A new statement changes how no existing map reads,
so the map format's version stays; `CM_VERSION` goes up.

There is no `interior` key: the capture shows the sky only where the sky can be seen from the point.

## 2. The capture

R3D has a capture of its own (`R3D_PushProbe` with `updateProbe`). It isn't used, because it draws the scene in the forward shader:

- a mesh gets 16 lights there (32 at most), and merged boxes are one mesh per 32 m cell: on a street with hundreds of sign lamps most would be missing;
- it draws what was pushed for the camera: the camera's sun shadow maps, its mesh levels, and only the chunks streamed in around it;
- it has no distance or volumetric fog.

**Instead a probe is taken with six ordinary frames** from its point, 90 degrees each, one per cube face. They go through `MS_PushLights` and
`MS_DrawGeometry` with the probe as the eye, so lights, sun shadows, fog, fog banks, emissive surfaces, levels and streaming are right by construction. R3D
takes the scene's colour before bloom, tonemap and anti-aliasing, scales it into the face and skips the rest of the frame. After the sixth face it
filters the cubemap for each roughness, as it does for the ambient map.

- **Left out of a capture:** SSR, SSAO and SSIL (they depend on the view and would show the borders between faces), the other probes (so the order of the
  captures doesn't matter; mirrors in mirrors show the sky's ambient map), movable units (they would leave a picture of themselves behind), the
  editor's overlays and the effects of the map's own code.
- **When:** after a load, and again after whatever changes the picture: hot reload, a live edit, a variation switch, the sky, the lights, a graphics setting that changes the
  scene. The key is the scene's version, as for the other static caches, without the version steps of moved units.
- **Spread over frames:** one face per frame, the probes nearest to the eye first. Until its first capture is done a probe doesn't count, and it fades in over a quarter of a second; a
  probe being taken again keeps its old picture until the new one is complete. In the first frame after a load, and after `MS_StreamSettle` (`--shot`, standing bench
  views), the nearest 16 are taken at once.

## 3. The lookup

**Parallax correction.** A cubemap looked up by direction alone puts everything infinitely far away, and in a room every reflection sits in the wrong place. So
the reflected ray is followed from the pixel to the probe's walls, and the cubemap is read in the direction from the probe's eye to that point. It is exact for
what lies on the walls, and off for what stands in front of them.

The walls are the box's sides. A box that covers a piece of a street has open ends, though, and a sign behind one would show twice as near as it is. So before a
capture 25 rays go from the eye through each side; where most of them meet nothing there, the wall is put where they do meet something (the median).

**Blending.** Each probe has a weight: 1 inside its box, falling to 0 over `fade` outside it. Where boxes overlap **the smaller one covers the larger**
(of two equal ones the first in the map); what no probe covers comes from the ambient map. So a large box can serve a whole street and small ones the
places where the reflection is looked at closely. The weight depends on the world position only, so nothing changes when the camera turns.

**SSR near the surface only.** What SSR shows vanishes when the reflected thing leaves the screen, and a probe's picture never matches it exactly, so a
handover between the two is seen as the camera turns. Where a probe covers a surface, SSR therefore gives only what stands within 0.5 m of the
reflecting point (a tyre, a kerb, a foot), and nothing beyond 2 m: the rest comes from the probe at every angle. Things that move and are farther away
aren't reflected there, and a still one in the middle of a large box (a parked car's lights) shows where the box's walls put it, not exactly below it.
Outside the probes, and on a map without them, SSR is as it was. SSR is weighed with the probe's Fresnel term while probes count.

**Which probes are active.** The shader takes up to 16 at once; the map may have any number. The 16 that matter most from the eye are used, wherever
it looks, so turning the camera changes nothing: a box counts as far away as its distance divided by its size, so small ones give way to a street's
large ones. The last of them fade out before another takes their place. With 16 or fewer, all count fully.

**Transparent surfaces** (glass, water) use the same function in the forward shader.

**Where to put them.** A picture is right for what is seen from near its eye. A shop window 15 m from the eye is a few pixels wide in it and seen from
the side: on the pavement in front of the window its reflection is a blur, sharp only while SSR shows it, and changes as the camera looks down. So give
a wet pavement a row of small boxes along the shop fronts (5 m wide, 8 m long) besides the street's large ones, a room its own box.

Tried and dropped: storing each pixel's distance in the picture and following the ray to it (three steps toward the surface seen, or a march of
twelve). Beside the boxes' walls it gained nothing here and added false edges where near and far things meet.

## 4. Memory

| Face size | One probe (six faces, RGBA16F, all mip levels) |
|---|---|
| 128 px (the ambient map's size) | 1.0 MB |
| 256 px | 4.2 MB |

Probes have 256 px faces. They share the ambient map's texture array: with probes its faces grow to 256 px, and the ambient map is the same 128 px chain, one
level further down. That costs no extra texture unit (WebGL has none left) and leaves the ambient map as it is. A map without probes allocates nothing.

At most 32 pictures are kept (134 MB). A map with more probes gives them to those that matter most, in the same order.

## 5. Settings

A row **Reflection probes** (`probes = on / off`), next to SSR, which stays a row of its own: the two are independent, and either works alone.

| | potato | low | medium | high | ultra |
|---|---|---|---|---|---|
| probes | off | on | on | on | on |

A probe costs only where a map has one, so an existing map's picture and cost don't change with any preset.

**Frame reuse:** a frame isn't reused while a capture or a fade-in is still under way; the setting and the scene's version are in `FrameKey`.

**Cost** (RTX 4050 Laptop, 1920 x 1006, a street with nine probes, all in reach; three interleaved pairs of full runs):

| | Frame | Where |
|---|---|---|
| probes beside SSR (ultra) | +0.4 ms (+4 %) | ambient +0.18 ms, compose +0.09 ms |
| probes in place of SSR (ultra) | -0.6 ms (-6 %) | ambient +0.20 ms, no SSR pass |
| probes in low, which has no SSR | +0.26 ms (+5 %) | ambient +0.20 ms |
| a map without probes | none | it runs the ambient program without them |

Taking the nine right after a load adds half a second to it; later a probe is spread over six frames.

Built without `MS_PATCHED_R3D` the runtime reads the statement and draws no probes.
