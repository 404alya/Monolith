# The texture pack, `<name>.mapt`

A file beside a map with its textures as the graphics card stores them and the simplified levels of its models, so that a load reads and uploads them instead of making them. The file itself, its reader and writer and the stored levels are MR3D's: [texture_pack.md](../submodules/mr3d/docs/texture_pack.md). This page is monolith's part: where a pack is, what is in it and when an entry counts (region "Texture pack" in `runtime/monolith_scene.c`; `src/packtextures.c` writes one). Why it is built this way: [streaming.md](streaming.md).

Write one with `monolith --pack-textures <package>/<name>.mapt --map <package>`, or into an export with `--export <dir> --texture-pack`. Only editor builds write packs.

## How the runtime uses it

- **Where:** `<name>.mapt` beside the loaded `<name>.map` or `<name>.mapb`. It is opened when the first texture is wanted, once per load, and stays open as long as the scene's data.
- **What is in it:** the textures a load compresses, so from 128 px on, without `filter nearest`, data samplers and paint. The bytes are those `compress_bc7` made, read back: a picture with a pack equals one without it.
- **Keys:** a map texture's package path. A model's texture: the model's package path, `|`, and the key R3D gives it (`R3D_TextureSource` in `r3d_texture.h`): the kind of map and the names of its images, such as `models/tree.gltf|orm-gltf||rough.png|`. An image inside the model file is `*<index>:<bytes>`.
- **Model levels:** key `<model>|levels`, a data entry with the levels `R3D_BuildLodLevels` made of each mesh, and how dense its texture coordinates are. Missing or stale ones are built at the load.
- **Out of date:** an entry counts when its source files together have the stored size; an editor build also compares their hash. It reads the files for that only when their stamp (device, inode, size, time of the last change; not on Windows) isn't the stored one: on the computer that wrote the pack an unchanged map reads no image. The sources are the image, a model texture's images, or the model file itself for an image inside it. An entry that doesn't count loads from its image, with one log line. An exported program needs the images there too: without them no entry counts.
- **A missing pack** says nothing; **a damaged one** logs one warning and everything loads from the images. Neither is an error of the map.
- **Threads:** the sources are checked on several threads. The levels are read 8 textures ahead of their upload: those of the model files from before the first file is loaded (`PackModelsStart`), those of the materials in place of their images (`ImageWork`).
- **Solid** (every texel opaque, for [draws behind large boxes](../submodules/mr3d/docs/occlusion.md)) is stored for map textures and for the colour textures of models, where [texture streaming](../submodules/mr3d/docs/texture_stream.md) asks for it. A pack written before that has no such flags for models: their colour textures under an alpha test then stay whole.
- **Not used** with `MS_LoadOptions.noTexturePack` or `uncompressedTextures`, on a GPU without BC7 and on the web and on phones.

## Limits

- **Never commit a pack:** it can be gigabytes. New packages ignore `*.mapt` in git; an older one needs that line in its `.gitignore` before a pack is written into it, because the request queue commits whatever a package holds.
- An image that a `.gltf` takes out of its `.bin` file has the `.gltf` as its source: a changed `.bin` with an image of the same size isn't noticed. A `.glb` is one file and has no such gap.
- A model texture with a `|` in an image's name is never in a pack.

## Test

`./build.sh test texpack` (`tests/unit/texpack_test.c`): written and read back; cut off at every length of the header and index and in steps through the levels; every byte of header and index changed, as it is and with the hash put right; a version 1 pack; model levels stored, read, damaged and of another mesh; entries with changed and missing images, and that unchanged ones aren't read.
