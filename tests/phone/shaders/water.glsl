// See-through water in art pixels of 1/16 m: three slow waves added up, their crests drawn lighter and denser.
// No sampler (a blended material needs its texture units for lights and shadows). u_time: runtime/map.c, from the
// effect clock, so that a picture at a held clock is always the same.
#pragma usage blend

uniform float u_time;

void fragment()
{
    vec2 p = (floor(POSITION.xz * 16.0) + 0.5) / 16.0;
    float w = sin(p.x * 2.3 + p.y * 0.8 + u_time * 1.1)
            + sin(p.y * 3.1 - p.x * 1.2 - u_time * 1.4)
            + sin((p.x + p.y) * 4.7 + u_time * 0.7);
    float crest = step(1.7, w);
    float trough = step(w, -1.4);
    ALBEDO = ALBEDO * (1.0 - 0.25 * trough) + vec3(0.22, 0.28, 0.28) * crest;
    ALPHA = clamp(ALPHA + 0.15 * crest, 0.0, 1.0);
}
