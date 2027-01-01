# monolith_texstream

`runtime/monolith_texstream.h` / `.c`: which mip levels of its textures a scene needs, from who uses them and where the camera is. No OpenGL, no scene types, no files. The runtime's region "Texture streaming" (`monolith_scene.c`) tells it who uses what and carries out what it says. The design and its reasons: [streaming.md](../streaming.md) §3 to §7.

## The module

| Function | What it does |
|---|---|
| `TXS_Top` | the smallest picture a texture can start at: 64 px, as far as its size halves exactly |
| `TXS_AddTexture`, `TXS_AddUser`, `TXS_KeepWhole` | the textures; per use its bounds and texels per metre; how many users need all of it |
| `TXS_Look` | looks at the next 2048 users (or all). At the end of a round the wanted levels and the order are up to date |
| `TXS_Next` | the next texture to load or drop levels of; it then counts as done |
| `TXS_Failed` | it couldn't be read: left as it is, not asked for again |
| `TXS_Pending`, `TXS_Bytes`, `held` | textures that miss a level; bytes of one texture, of all |

- **Loads** are for a camera 8 m nearer than it is, **drops** happen a full level later: nothing goes back and forth at a border.
- **The limit** adds a bias to every wanted level, in steps of 0.25. It goes down again only when a tenth of the limit is to spare. Textures that are kept whole and the smallest levels stay, whatever the limit.

## The runtime's part

- **Collected** once per load (`TexCollect`), and again when a variation is built, a group is made movable or something is named to `MS_KeepTexturesWhole`: per draw range of boxes and models, per shape, over every variation built. The density of a model's meshes is worked out at the load (`MeshUvDensity`, beside their levels, only for a map with a pack).
- **Each `MS_PushLights`** (`TexUpdate`): a slice of the users, then at most one job uploaded and the free staging buffers filled again. `MS_StreamStats.generation` changes with an upload.
- **The worker** (`TexThread`) only reads files into mapped memory. `TexForget` ends it; closing a pack calls that, so no reader outlives its file.
- **`PackTexture.first`** says what a texture has, whatever the stream was told: forgetting and collecting again loses nothing.
- **All at once** (`TexSync`): the first frame, `MS_StreamSettle`, a variation switch, a probe's picture (which drops nothing), switching off, a live edit.

## Limits

- What the program or map code draws with the scene's own materials or models isn't known to the stream: `MS_KeepTexturesWhole`.
- One use that shows a texture stretched keeps the whole texture near that use. A triangle whose corners share a texture coordinate keeps it everywhere: the sampler takes the largest level for it at any distance.
- With a limit too small for the view, the picture is blurred, and a probe taken then keeps what it saw.

## Test

`./build.sh test texstream` (`tests/unit/texstream_test.c`): levels by distance and picture, order, users, the limit, no flipping at a border, failed reads, an empty scene, and random scenes against a plain search.
