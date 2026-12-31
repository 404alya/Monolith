// Night only (runtime/map.c): six fireflies, small square lights on slow loops over the pond's near bank, hidden by
// what stands in front of them. A screen shader that reads colour and depth.
uniform float u_time;

void fragment()
{
    vec3 color = SampleColor(TEXCOORD).rgb;
    float depth = SampleDepth(TEXCOORD);
    for (int i = 0; i < 6; i++) {
        float k = float(i);
        vec3 at = vec3(-15.0 + 1.7 * k + 0.8 * sin(u_time * 0.5 + k * 2.1),
                       1.3 + 0.5 * sin(u_time * 0.8 + k * 1.3),
                       9.0 + 1.6 * cos(u_time * 0.4 + k * 1.7));
        vec4 clip = MATRIX_VIEW_PROJECTION * vec4(at, 1.0);
        if (clip.w < 0.2 || clip.w > depth) continue;
        vec2 off = abs(TEXCOORD - (clip.xy / clip.w * 0.5 + 0.5)) * vec2(RESOLUTION.x / RESOLUTION.y, 1.0) * clip.w;
        float d = max(off.x, off.y);                        // a square, some 6 cm wide, in a fainter larger one
        float blink = 0.6 + 0.4 * sin(u_time * 2.0 + k * 2.6);
        color += vec3(0.9, 1.0, 0.35) * blink * (step(d, 0.022) * 3.0 + step(d, 0.055) * 0.35);
    }
    COLOR = vec4(color, 1.0);
}
