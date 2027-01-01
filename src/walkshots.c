// --walk-to with --shot: the walk is done by then (walkroute.c); its trace says where the player was after every
// step, so the pictures need no second walk.
// Reference: docs/code/walkroute.md

#include "walkshots.h"
#include "png.h"

#define WALK_SHOTS_MOST   40    // more: the distance between them grows
#define WALK_SHOTS_SETTLE 4     // frames drawn per picture: the last one is saved (as --shot-views)
#define WALK_SHOTS_AHEAD  1.5f  // the view looks at the place the walk reaches after this many metres

static unsigned char Save(const char *shotPath, const char *name, Vector3 feet, Vector3 toward, Camera3D camera,
                          RenderTexture target, ShotWalkDraw draw, void *user)
{
    // Level unless the way climbs or falls: the eye's height over the feet at both ends
    Vector3 look = Vector3Subtract(toward, feet);
    if (hypotf(look.x, look.z) < 0.05f) look = (Vector3){ look.x + 0.05f, 0.0f, look.z };
    look.y = Clamp(look.y, -hypotf(look.x, look.z), hypotf(look.x, look.z));
    camera.position = (Vector3){ feet.x, feet.y + EYE_HEIGHT, feet.z };
    camera.target = Vector3Add(camera.position, Vector3Normalize(look));
    for (int k = 0; k < WALK_SHOTS_SETTLE; k++) {
        SettleTextures();
        draw(camera, target, user);
    }

    int stem = (int)strlen(shotPath);
    if (stem > 4 && strcmp(shotPath + stem - 4, ".png") == 0) stem -= 4;
    char *path = MonoStrf("%.*s-walk-%s.png", stem, shotPath, name);
    Image img = LoadImageFromTexture(target.texture);
    ImageFlipVertical(&img);
    ImageFormat(&img, PIXELFORMAT_UNCOMPRESSED_R8G8B8);     // drop alpha
    bool ok = path && img.data && PngWrite(img, path);
    UnloadImage(img);
    if (ok) printf("walk-to: picture %s: feet %.3f %.3f %.3f\n", path, feet.x, feet.y, feet.z);
    else MS_SetError("could not save the picture %s", path ? path : "(out of memory)");
    fflush(stdout);
    free(path);
    return ok ? 0 : 1;
}

unsigned char WalkShots(const char *shotPath, const WalkResult *r, float every, Camera3D camera, RenderTexture target,
                        ShotWalkDraw draw, void *user)
{
    every = fmaxf(every, r->length / (float)WALK_SHOTS_MOST);
    float way = 0.0f, due = 0.0f;
    int n = 0;
    unsigned char status = 0;
    for (int i = 0; i < r->traceCount && status == 0; i++) {
        if (i > 0) way += hypotf(r->trace[i].x - r->trace[i - 1].x, r->trace[i].z - r->trace[i - 1].z);
        if (way < due) continue;
        due += every;
        // Where the walk is a little later (the last pictures: where it ends)
        int k = i;
        while (k + 1 < r->traceCount && hypotf(r->trace[k].x - r->trace[i].x, r->trace[k].z - r->trace[i].z) < WALK_SHOTS_AHEAD) k++;
        char name[16];
        snprintf(name, sizeof(name), "%d", ++n);
        status = Save(shotPath, name, r->trace[i], k > i + 1 ? r->trace[k] : r->toward, camera, target, draw, user);
    }
    if (status == 0 && !r->arrived) status = Save(shotPath, "stuck", r->at, r->toward, camera, target, draw, user);
    return status;
}
