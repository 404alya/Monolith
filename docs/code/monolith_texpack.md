# monolith_texpack

`runtime/monolith_texpack.h` / `.c`: the texture pack, `<name>.mapt`. It holds a map's textures as the graphics card stores them (BC7, every mip level), so that a load reads and uploads them instead of unpacking and compressing images. Plain C11 on libc and the system's file calls (`pread`, on Windows `ReadFile`): no raylib, no R3D, no OpenGL, no global state. The scene runtime is its only user (region "Texture pack" in `runtime/monolith_scene.c`). The writer is in `MONOLITH_EDITOR` blocks: an export has only the reader. Why it is built this way: [streaming.md](../streaming.md).

Write one with `monolith --pack-textures <package>/<name>.mapt --map <package>`, or into an export with `--export <dir> --texture-pack`.

## API

| Call | Does |
|---|---|
| `TPK_Open(pack, path)` | Opens a pack and checks its header and all of its index. NULL: open; else what is wrong, a constant text (`*pack` is then `{ 0 }`). The file stays open |
| `TPK_Close(pack)` | Closes it (`{ 0 }` afterwards) |
| `TPK_Find(pack, key, isColor)` | The entry's index, -1: none. One key can be there twice, as colour (sRGB) and as data |
| `pack->entries[i]` | `TPK_Entry`: key, colour, solid, width, height, levels, the image's pixel format, size and hash of its sources, `offset[level]` in the file (level 0 is the largest) |
| `TPK_LevelSize(w, h, level)`, `TPK_RangeSize(e, first, last)` | Bytes of one level, and of the levels `first` .. `last` |
| `TPK_Read(pack, entry, first, last, out)` | Reads these levels with one read, from any thread. Level *l* begins at `offset[l] - offset[last]` in `out` |
| `TPK_WriteBegin`, `TPK_WriteHas`, `TPK_WriteAdd`, `TPK_WriteEnd` | The writer (`MONOLITH_EDITOR`). It writes `<path>.partial` and renames it at the end, so an older pack is replaced as a whole or not at all |

## The file

Little-endian; a machine of the other byte order refuses it.

| Part | Content |
|---|---|
| header, 64 bytes | magic `MSTEXPK\n`, u32 version (`TPK_VERSION`), u32 byte-order tag `0x01020304`, u64 file size, u64 where the index begins, u32 texture count, 20 bytes 0, u64 hash |
| levels | per texture its levels in one piece, the **smallest first**, on a multiple of 16 bytes. The small levels are one read; each larger one is the next piece |
| index | per texture: u32 key length, u32 flags (1 colour, 2 solid), u32 width, height, levels, format, u64 source size, u64 source hash, u64 offset per level, the key with its NUL, filled up with 0 to a multiple of 8 |

- **The hash** is FNV-1a 64 of the header before it and of the index. The levels aren't covered: any bytes are a picture, and reading them all to check them would cost what the pack saves.
- **A level's size isn't stored:** it follows from the texture's size, and the reader checks that the offsets agree with it.
- **Checked before use:** file size, version, places, counts, sizes (at most 32768 px), level counts, flags, names, each key once.
- **A change of the format** raises `TPK_VERSION`: an older pack is then refused, and the map loads from its images.

## How the runtime uses it

- **Where:** `<name>.mapt` beside the loaded `<name>.map` or `<name>.mapb`. It is opened when the first texture is wanted, once per load, and stays open as long as the scene's data.
- **What is in it:** the textures a load compresses, so from 128 px on, without `filter nearest`, data samplers and paint. The bytes are those `compress_bc7` made, read back: a picture with a pack equals one without it.
- **Keys:** a map texture's package path. A model's texture: the model's package path, `|`, and the key R3D gives it (`R3D_TextureSource` in `r3d_texture.h`): the kind of map and the names of its images, such as `models/tree.gltf|orm-gltf||rough.png|`. An image inside the model file is `*<index>:<bytes>`.
- **Out of date:** an entry counts when its source files together have the stored size; an editor build also compares their hash. The sources are the image, a model texture's images, or the model file itself for an image inside it. An entry that doesn't count loads from its image, with one log line. An exported program needs the images there too: without them no entry counts.
- **A missing pack** says nothing; **a damaged one** logs one warning and everything loads from the images. Neither is an error of the map.
- **Texture names:** R3D sorts draws by their textures' OpenGL names, and the order decides which of two surfaces at the same depth is seen. `R3D_LoadTextureBC7` therefore takes and frees names as a compressing load does; without that a few hundred pixels at such edges differed. The textures of one model file are uploaded in the order the worker threads finish them, or, from a pack, in the file's order: there names can differ, as they can between two loads without a pack.
- **Threads:** the sources are checked on several threads. The levels are read 8 textures ahead of their upload: those of the model files from before the first file is loaded (`PackModelsStart`), those of the materials in place of their images (`ImageWork`).
- **Solid** (every texel opaque, for [draws behind large boxes](../../submodules/mr3d/docs/occlusion.md)) is stored for map textures and for the colour textures of models, where [texture streaming](../../submodules/mr3d/docs/texture_stream.md) asks for it. A pack written before that has no such flags for models: their colour textures under an alpha test then stay whole.
- **Not used** with `MS_LoadOptions.noTexturePack` or `uncompressedTextures`, on a GPU without BC7, on the web and on phones, and with an R3D that isn't monolith's.

## Limits

- **Never commit a pack:** it can be gigabytes. New packages ignore `*.mapt` in git; an older one needs that line in its `.gitignore` before a pack is written into it, because the request queue commits whatever a package holds.
- An image that a `.gltf` takes out of its `.bin` file has the `.gltf` as its source: a changed `.bin` with an image of the same size isn't noticed. A `.glb` is one file and has no such gap.
- A model texture with a `|` in an image's name is never in a pack.

## Test

`./build.sh test texpack` (`tests/unit/texpack_test.c`): written and read back; cut off at every length of the header and index and in steps through the levels; every byte of header and index changed, as it is and with the hash put right; entries with changed and missing images.
