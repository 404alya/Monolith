// Writes texture packs (<name>.mapt): the map is loaded whole in a hidden window, because its textures are
// compressed on the graphics card, and the runtime reads them back (MS_PackTextures).
// Reference: docs/code/monolith_texpack.md

#include "packtextures.h"

static bool opened;         // the window is ours

bool PackTextures(const char *mapPath, const char *outPath, MS_PackStats *stats)
{
    if (!IsWindowReady()) {
        // (a broken map fails before any window, and R3D's init hints fit the map)
        MS_Scene *peek = MS_Load(mapPath, &(MS_LoadOptions){ .noGpu = true });
        if (!peek) return false;
        SetConfigFlags(FLAG_WINDOW_HIDDEN);
        InitWindow(64, 64, "monolith-shot");
        if (!IsWindowReady()) {
            MS_Unload(peek);
            return MS_SetError("%s: writing a texture pack needs OpenGL, and no hidden window could be opened", outPath);
        }
        MS_SetInitHints(peek);
        MS_Unload(peek);
        R3D_Init(64, 64);
        MS_InitRenderer();
        opened = true;
    }
    return MS_PackTextures(mapPath, outPath, stats);
}

void PackTexturesClose(void)
{
    if (!opened) return;
    R3D_Close();
    CloseWindow();
    opened = false;
}

int PackTexturesMode(const char *mapPath, const char *outPath)
{
    MS_PackStats st;
    bool ok = PackTextures(mapPath, outPath, &st);
    if (ok) printf("monolith: packed %d texture%s of %s into %s (%.1f MB)\n", st.textures, st.textures == 1 ? "" : "s", mapPath,
                   outPath, (double)st.bytes / 1e6);
    else fprintf(stderr, "monolith: cannot write the texture pack\n%s\n", MS_LastError());
    PackTexturesClose();
    return ok ? 0 : 1;
}
