# Texture packs and texture streaming

Design note (2026-12-31). Streaming of box geometry (level 0) is described in the `auto-lod` skill and `docs/architecture.md`; this page is about textures. Loading a map in areas is not planned: no map needs it.

## 1. What it is for

Measured on an RTX 4050 Laptop (6 GB), 1600 x 900, single load runs on a busy machine:

| | brick_works | generated 4 x 4 km map |
|---|---:|---:|
| Textures, of all video memory (MiB) | 1413 of 1918 | 4808 of 5575 |
| Time spent on textures, of the load (s) | about 33 of 33 | about 122 of 260 |

- **Texture pack:** the textures as the GPU takes them (BC7, all mip levels) in one file. A load reads and uploads, it unpacks and compresses nothing.
- **Texture streaming:** needs a pack. Only the mip levels that can be seen are in video memory. Off by default.
- **Models are not streamed:** all meshes of brick_works, boxes included, are 73 MiB. Their textures are what is large.

## 2. The texture pack, `<name>.mapt`

- **Beside the compiled map, not inside it.** A `.mapb` is read as one block and may have at most 256 MB; brick_works' textures are 1.4 GiB.
- **Written by a program with a GPU:** BC7 is made by a shader (`compress_bc7`), and `--compile` has no OpenGL. New mode `--pack-textures <out.mapt> --map <package>` (hidden window). `--export … --texture-pack` adds it to an export. Without the flag an export is byte for byte as before: the pack can be larger than the source images.
- **The same bytes a load makes today:** the pack stores what `compress_bc7` returned, read back. So a picture with a pack equals one without it. The bytes alone aren't enough for that: draws are sorted by their textures' OpenGL names, so the upload also takes names as a compressing load does ([texture_pack.md](../submodules/mr3d/docs/texture_pack.md)).
- **Only textures that a load compresses** are in it. `filter nearest`, data samplers, paint atlases and images under 128 px load as today.
- **Phones and browsers** have no BC7 and ignore the pack; their exports leave it out. ASTC or ETC2 would need an encoder of our own: later.

Layout, little-endian, checked like a compiled map (magic, version, file size, every offset and size before use); in full: [texture_pack.md](../submodules/mr3d/docs/texture_pack.md):

| Part | Content |
|---|---|
| header | magic, `R3D_TEXTURE_PACK_VERSION`, byte-order tag, entry count, offsets, file size, hash of the header and index |
| data | per texture its levels, **smallest first**: the small levels are one read, each larger one is the next piece |
| index | per texture: key (string), colour or not, solid or not, width, height, level count, the image's pixel format, its source files' size and FNV-1a 64 hash, offset of each level (its size follows from the texture's) |

The index is last, so the writer needs only one texture in memory at a time.

**Key:** a map texture is its package path. A model's texture is the model's package path, the map kind and the names of the images it is composed of (an ORM texture has up to three; how they are combined is part of the kind). One image used as colour and as data is two entries. Wrap and filter are not part of it: they are set on the texture.

**Out of date:** an entry counts only when its source has the stored size; the editor also compares the hash. If not, that texture loads from its image, with one log line. A missing or damaged pack is never an error of the map: it logs why and everything loads as today.

## 3. Changing a texture's size

Tried on the same machine, 40 BC7 textures of 4096 px:

| Way | Result |
|---|---|
| Levels freed with a 0 x 0 upload, `BASE_LEVEL` raised | gives no memory back (stays 880 MB) |
| **All levels defined again under the same name, starting at a smaller size** | 888 MB down to 24 MB, no error |
| Upload from ordinary memory | up to 73 ms for one texture |
| **Upload from a mapped buffer that a worker thread fills**, into a texture of the same size | under 0.1 ms for the calls in most runs (worst 2.4 ms); about 3 ms of GPU time, worst 29 ms |

Two things the finished loader had to get right on NVIDIA's driver (measured in flights over brick_works):

- **Define the smallest level first.** Under the same name, a change to another size takes 1.1 to 1.6 ms of calls when level 0 goes first, 0.15 ms in the other order (`r3d_image_update_bc7`).
- **Keep the staging buffers, in ordinary memory.** Creating or orphaning one takes up to 18 ms, so they are made when a load settles, keep 24 MB and are mapped unsynchronized once their fence has passed. With the usage `GL_STREAM_DRAW` the driver put them into video memory and took 180 ms to move them out at the first upload; `GL_STREAM_READ` begins in ordinary memory.

So a texture keeps its OpenGL name. Materials, aliases, variations and map code hold that name and never notice. Because the GPU time of a 4096 px level is large, a frame uploads at most `JOB_BYTES` (4 MiB; one larger texture alone). Every change uploads all levels the texture has then, also when it loses some.

A texture can only start at a level to which its size halves exactly (1000 px: 500, 250, 125). At any other the graphics card would work out other levels than for the whole texture.

**Level numbers shift** when a texture starts smaller. `texture()` picks the same picture, but `textureSize`, `texelFetch`, `textureLod` and `textureGrad` in a shader see the smaller texture. Hence the rule in §4.

## 4. Which levels are wanted

Per texture, over everything that uses it: `level = floor(log2(texels per metre x distance / pixels per metre at 1 m))`, from the nearest point of the user's bounds. It must be the finest level any pixel can ask for: only then a settled picture is identical to streaming off.

- **Texels per metre** is therefore the *lowest* of the mesh's triangles and of its simplified levels, divided by the instance's largest scale. Fewer texels per metre is a stretched texture, and that shows its large levels from farther away. For boxes it follows from the face stretched most, `uv_scale` and `uv_faces`. Triangles without an area don't count. One whose corners share a texture coordinate reads a single point, but it asks for level 0 at any distance, and so does its texture: the coordinate doesn't change across the screen, so the sampler always takes the largest level there is, and another one could have another colour at that point.
- **Pixels per metre** are those in a corner of the picture, where a pixel covers the smallest angle (2.4 times those in the middle at 60 degrees and 16:9). So turning the camera asks for nothing new.
- **Filter:** the bound holds for trilinear textures (all there are). Another filter: whole.
- **Load** for a camera `R3D_TEXTURE_STREAM_AHEAD` (8 m) nearer than it is; **drop** a level only one full level later. Nothing flips at a border.
- **Order:** what is missing the most levels first, then what is ahead before what is behind, then the nearest.
- **Over the limit:** every texture is asked to do with a little less, in steps of a quarter level, until the sum fits. What needs its levels least loses them first, close things last.
- **Always resident:** the levels of 64 px and smaller. They stand in until the rest arrives; nothing is ever missing, only blurred.
- The users are walked a slice per frame (at most 2048), so the cost doesn't grow with the map.

**Whole at all times:** textures of a material with a surface shader (they may read sizes and levels) or paint, of billboards, of movable units, and of what the program or map code draws itself: it names those with `MS_KeepTexturesWhole`. Also colour textures with transparent texels under an alpha test (leaves, grates): the shadow maps sample them at their own resolution and are kept, so a smaller texture would change the shadow's edge.

## 5. The loader

One worker thread, one queue, two staging buffers.

1. Main thread: picks the next request, maps a free staging buffer, hands it over.
2. Worker: reads the levels from the pack straight into it. No OpenGL there.
3. Main thread, a later frame: unmaps, defines the texture's levels, puts a fence behind it. The buffer is free again when the fence has passed.

- **Shared textures** are one entry with many users. Textures are freed with their scene data as before; closing its pack first ends the worker.
- **All at once** (`MS_StreamSettle`, a reload, a probe, switching off): the job under way is finished, then everything is read on several threads and uploaded in the same frame.
- **A scene's first frame** does this for a tenth of a second only, what misses most first; the next frames bring the rest as in play (below).
- **A read that fails** (file gone, cut off): one log line, the texture keeps the levels it has and isn't asked for again.
- **Without threads or BC7** (browser, phone): no streaming; the setting has no effect there.
- **Unload, reload, quit:** the queue is emptied and the worker joined before any texture is freed.


### A scene's first frames

Measured on an RTX 4050 Laptop, texture streaming on, files in memory / not in memory:

| Map | To the first picture before | Now | Everything in view there |
|---|---|---|---|
| bigmap | 45 s | 3.3 s / 3.8 s | 8 s after the first picture |
| brick_works | 7.8 s / 8.4 s | 1.9 s / 2.5 s | 3 s after it |

The first picture differs from the finished one in 0.6 % of its pixels (brick_works) and in none (bigmap). On a map with hundreds of lamps one early frame takes half a second: the first shadow map in a new, large texture array makes the driver prepare all of it.
## 6. Who needs what

| Use | What it does |
|---|---|
| Editing, hot reload, `--edit-script` | an edit first makes everything whole; it stays so until the next load. Until then a text map with an up-to-date pack is streamed too |
| Picking, collision, dumps, `--tri-report` | no texture pixels: nothing changes |
| Draws behind large boxes | needs "solid": stored in the index |
| Variations | the sets share textures; users of every built set count |
| Reflection probes, other pictures (`capturing`) | settle first, for the probe's position; release nothing |
| `--shot` and every further picture of its run (`--shot-list`, `--shot-views`, `--shot-walk`, `--walk-to`), standing bench views | `MS_StreamSettle`: everything wanted is there before the picture |
| Paint | atlases aren't in the pack; a painted material draws with a shader, so its other textures stay whole |
| `MS_TextureUpdate` and live images | the texture leaves the streamer and stays whole |
| `--bake-surface`, `--export` | load whole |

## 7. Settings and API

| Where | Name | Default |
|---|---|---|
| `MS_LoadOptions` | `bool noTexturePack`: ignore a pack | false |
| | `bool textureStreaming`: start with it, so the load reads only small levels (`MS_QualityLoadOptions` sets it) | false |
| `MS_RenderSettings`, `MS_Quality` | `bool textureStreaming` | false in every preset |
| | `int textureBudgetMB`, 0 = auto: half of the video memory where the driver reports it, else 1024 | 0 |
| settings file, panel | `texture_streaming`, `texture_budget` | off, auto |
| `MS_KeepTexturesWhole(scene, name)` | a material or model file the program draws itself | |
| `MS_StreamStats` | `texturesStreamed`, `texturesPending`, `textureMB`, `textureFullMB`, `textureUploadMB` | |

Switching it on or off works while running: off loads every level and then stops the worker.

In MR3D (it knows nothing about maps; `r3d_texture.h` describes each):

```c
// A source of ready textures for model files: asked before an image is read. key: the map kind and the image names
typedef bool (*R3D_TextureSource)(void *ctx, const char *key, TextureWrap wrap, TextureFilter filter, bool isColor, Texture2D *out);
R3DAPI void R3D_SetTextureSource(R3D_TextureSource source, void *ctx);
// Every compressed texture of a model file, once all of the file's are loaded, always in the same order: for writing a pack
typedef void (*R3D_TextureSink)(void *ctx, const char *key, Texture2D texture, bool isColor);
R3DAPI void R3D_SetTextureSink(R3D_TextureSink sink, void *ctx);
R3DAPI bool R3D_IsTextureBC7Supported(void);
// A BC7 texture from stored levels, and its levels defined again from `first` on (same name). width, height and levels
// are the whole picture's, also for first > 0. offsets: per level, into data, or into the bound staging buffer when data
// is NULL
R3DAPI Texture2D R3D_LoadTextureBC7(int width, int height, int first, int levels, const void *data, const size_t *offsets, TextureWrap wrap, TextureFilter filter, bool isColor);
R3DAPI void R3D_UpdateTextureBC7(Texture2D texture, int first, int levels, const void *data, const size_t *offsets, bool isColor);
R3DAPI int R3D_GetTextureLevelsBC7(Texture2D texture);      // 0: not a BC7 texture
R3DAPI bool R3D_ReadTextureBC7(Texture2D texture, int level, void *out, size_t size);
// A staging buffer: mapped, written by any thread, bound, uploaded from, released; free again when its fence has passed
R3DAPI void *R3D_MapStagingBuffer(R3D_StagingBuffer *buffer, size_t size, size_t keep);
R3DAPI bool R3D_BindStagingBuffer(R3D_StagingBuffer *buffer);
R3DAPI void R3D_ReleaseStagingBuffer(R3D_StagingBuffer *buffer);
R3DAPI bool R3D_IsStagingBufferFree(R3D_StagingBuffer *buffer);
R3DAPI void R3D_UnloadStagingBuffer(R3D_StagingBuffer *buffer);
R3DAPI int R3D_GetVideoMemory(void);                        // MiB, 0: the driver doesn't say
```

## 8. Lamp shadow maps

- **Reserved at once:** a lamp used to make the array one cube larger, copying all older ones. The runtime now counts the lamps per size first (`ReserveLightShadows`, `R3D_ReserveShadowMapsSized`). 496 lamps: from over 100 s to 23 ms.
- **At most 341 cubes per size** where an array has 2048 layers, and only as many as fit into half of the video memory (6 GB: 63 of 2048 px; only where the driver reports its size, which NVIDIA's does). Further lamps get a smaller size, then a larger one up to 512 px (at most 1 GB); when those are full too they cast no shadow. Without these limits 1 500 shadowed lamps could claim over 20 GB, which the driver takes from main memory without an error. Before, every lamp past the 341 had no shadow map and logged OpenGL errors.
- **Reloading a map past that limit** takes seconds and can change sizes, because old and new lamps exist side by side for a moment.

## 9. Tests

- `tests/unit/texpack_test.c`: write and read; every byte range cut off or changed gives a message, never a crash; an entry with a changed source isn't used.
- `tests/unit/texstream_test.c`, without a GPU: order, limit, use counts, no flipping at a border. For this the choice of levels is a file of its own, MR3D's `r3d_texture_stream.c/.h`, without OpenGL.
- Shots: with and without a pack, and settled streaming against streaming off: 0 pixels.
- `--bench-fly` over brick_works and the test map: worst frame not above the build without it, memory under the limit. Result (`.claude/skills/benchmarking/measurements.md`): 15.1 against 14.3 ms on brick_works; on the test map 158 against 214 ms, at a spot that is slow without streaming too.
