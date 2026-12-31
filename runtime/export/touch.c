// touch -- see touch.h

#include "touch.h"
#include <math.h>
#include <string.h>

#define RING 52.0f          // the stick's radius (dp): full speed at its edge
#define FAST 1.7f           // ... and fast from this many radii on
#define DEAD 0.12f          // ... and nothing below this share of it (a resting thumb trembles)

int TouchTextSize(float unit, float dp)
{
    int tens = (int)roundf(dp * unit / 10.0f);
    return 10 * (tens < 1 ? 1 : tens);
}

void TouchLayout(TouchControls *t, int width, int height, float unit, TouchInsets in, bool variations)
{
    float b = 52.0f * unit, gap = 12.0f * unit;
    float left = (float)in.left + gap, right = (float)(width - in.right) - gap;
    float top = (float)in.top + gap, bottom = (float)(height - in.bottom) - gap;
    t->unit = unit;
    t->split = (float)width * 0.45f;
    memset(t->button, 0, sizeof(t->button));
    // The viewpoints along the top: < name >, at most 380 dp wide
    float bar = fminf(right - left, 380.0f * unit), x = left + (right - left - bar) * 0.5f;
    t->button[TOUCH_BUTTON_PREV] = (Rectangle){ x, top, b, b };
    t->button[TOUCH_BUTTON_NEXT] = (Rectangle){ x + bar - b, top, b, b };
    t->title = (Rectangle){ x + b, top, bar - 2.0f * b, b };
    if (variations) t->button[TOUCH_BUTTON_VARIATION] = (Rectangle){ x + bar * 0.25f, top + b + gap * 0.5f, bar * 0.5f, b * 0.8f };
    // Up and down at the right edge, above the resting thumb
    t->button[TOUCH_BUTTON_UP] = (Rectangle){ right - b, bottom - 3.0f * b - gap, b, b };
    t->button[TOUCH_BUTTON_DOWN] = (Rectangle){ right - b, bottom - 2.0f * b, b, b };
}

void TouchReset(TouchControls *t)
{
    t->stickId = t->lookId = -1;
    for (int i = 0; i < TOUCH_BUTTON_COUNT; i++) {
        t->buttonId[i] = -1;
        t->pressed[i] = 0;
    }
    t->look = (Vector2){ 0 };
}

void TouchEvent(TouchControls *t, TouchAction action, int id, Vector2 at)
{
    if (action == TOUCH_CANCEL) {
        t->stickId = t->lookId = -1;
        for (int i = 0; i < TOUCH_BUTTON_COUNT; i++) t->buttonId[i] = -1;
        return;
    }
    if (action == TOUCH_DOWN) {
        for (int i = 0; i < TOUCH_BUTTON_COUNT; i++) {
            Rectangle r = t->button[i];
            float m = 5.0f * t->unit;       // (a finger is wider than it looks: a margin around each)
            if (r.width <= 0.0f || !CheckCollisionPointRec(at, (Rectangle){ r.x - m, r.y - m, r.width + 2 * m, r.height + 2 * m }))
                continue;
            t->buttonId[i] = id;
            t->pressed[i]++;
            return;
        }
        if (at.x < t->split) {
            if (t->stickId < 0) { t->stickId = id; t->stickAt = t->stickNow = at; }
        } else if (t->lookId < 0) { t->lookId = id; t->lookNow = at; }
        return;
    }
    if (id == t->stickId) {
        t->stickNow = at;
        if (action == TOUCH_UP) t->stickId = -1;
    } else if (id == t->lookId) {
        t->look.x += at.x - t->lookNow.x;
        t->look.y += at.y - t->lookNow.y;
        t->lookNow = at;
        if (action == TOUCH_UP) t->lookId = -1;
    }
    if (action == TOUCH_UP) for (int i = 0; i < TOUCH_BUTTON_COUNT; i++) if (t->buttonId[i] == id) t->buttonId[i] = -1;
}

TouchCommands TouchTake(TouchControls *t)
{
    TouchCommands c = { .look = t->look };
    if (t->stickId >= 0) {
        float r = RING * t->unit, x = (t->stickNow.x - t->stickAt.x) / r, y = (t->stickAt.y - t->stickNow.y) / r;
        float n = sqrtf(x * x + y * y);
        if (n > DEAD) {
            float speed = fminf((n - DEAD) / (1.0f - DEAD), 1.0f);
            c.move = (Vector2){ x / n * speed, y / n * speed };
            c.fast = n > FAST;
        }
    }
    // (a tap shorter than a frame still counts for one)
    c.rise = (float)((t->buttonId[TOUCH_BUTTON_UP] >= 0 || t->pressed[TOUCH_BUTTON_UP]) -
                     (t->buttonId[TOUCH_BUTTON_DOWN] >= 0 || t->pressed[TOUCH_BUTTON_DOWN]));
    c.step = t->pressed[TOUCH_BUTTON_NEXT] - t->pressed[TOUCH_BUTTON_PREV];
    c.variations = t->pressed[TOUCH_BUTTON_VARIATION];
    t->look = (Vector2){ 0 };
    memset(t->pressed, 0, sizeof(t->pressed));
    return c;
}

// Text in the middle of a rectangle, smaller when it doesn't fit
static void TextIn(const char *text, Rectangle r, int size)
{
    while (size > 10 && (float)MeasureText(text, size) > r.width) size -= 10;
    int x = (int)(r.x + (r.width - (float)MeasureText(text, size)) * 0.5f), y = (int)(r.y + (r.height - (float)size) * 0.5f);
    int shade = size / 10;
    DrawText(text, x + shade, y + shade, size, (Color){ 0, 0, 0, 160 });
    DrawText(text, x, y, size, RAYWHITE);
}

// An arrow in the middle of a button: dx, dy where it points
static void Arrow(Rectangle r, float dx, float dy)
{
    float s = r.height * 0.2f;
    Vector2 c = { r.x + r.width * 0.5f, r.y + r.height * 0.5f };
    // (DrawTriangle takes the corners counter-clockwise on the screen)
    Vector2 tip = { c.x + dx * s, c.y + dy * s };
    Vector2 a = { c.x - dx * s * 0.7f + dy * s, c.y - dy * s * 0.7f - dx * s };
    Vector2 b = { c.x - dx * s * 0.7f - dy * s, c.y - dy * s * 0.7f + dx * s };
    DrawTriangle(tip, a, b, RAYWHITE);
}

void TouchDraw(const TouchControls *t, const char *title, const char *variation)
{
    int text = TouchTextSize(t->unit, 15.0f);
    for (int i = 0; i < TOUCH_BUTTON_COUNT; i++) {
        if (t->button[i].width > 0.0f)
            DrawRectangleRec(t->button[i], t->buttonId[i] >= 0 ? (Color){ 90, 90, 90, 190 } : (Color){ 0, 0, 0, 110 });
    }
    DrawRectangleRec(t->title, (Color){ 0, 0, 0, 70 });
    float pad = 6.0f * t->unit;
    TextIn(title, (Rectangle){ t->title.x + pad, t->title.y, t->title.width - 2 * pad, t->title.height }, text);
    Arrow(t->button[TOUCH_BUTTON_PREV], -1, 0);
    Arrow(t->button[TOUCH_BUTTON_NEXT], 1, 0);
    Arrow(t->button[TOUCH_BUTTON_UP], 0, -1);
    Arrow(t->button[TOUCH_BUTTON_DOWN], 0, 1);
    Rectangle v = t->button[TOUCH_BUTTON_VARIATION];
    if (v.width > 0.0f) TextIn(variation, (Rectangle){ v.x + pad, v.y, v.width - 2 * pad, v.height }, text);

    if (t->stickId < 0) return;
    float r = RING * t->unit;
    Vector2 d = { t->stickNow.x - t->stickAt.x, t->stickNow.y - t->stickAt.y };
    float n = sqrtf(d.x * d.x + d.y * d.y), most = r * FAST;
    if (n > most) d = (Vector2){ d.x / n * most, d.y / n * most };
    DrawRing(t->stickAt, r - 2.0f * t->unit, r, 0.0f, 360.0f, 48, (Color){ 255, 255, 255, 110 });
    if (n > r) DrawRing(t->stickAt, most - 2.0f * t->unit, most, 0.0f, 360.0f, 48, (Color){ 255, 255, 255, n > most ? 160 : 50 });
    DrawCircleV((Vector2){ t->stickAt.x + d.x, t->stickAt.y + d.y }, 22.0f * t->unit, (Color){ 255, 255, 255, 120 });
}
