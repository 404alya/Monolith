// A band of light that crosses the picture once every 4 seconds (runtime/map.c adds it to each frame)
uniform float u_time;
uniform float u_strength;

void fragment() {
    float at = fract(u_time * 0.25) * 1.4 - 0.2;
    float band = exp(-pow((TEXCOORD.x - at) * 12.0, 2.0));
    COLOR = SampleColor(TEXCOORD);
    COLOR.rgb += vec3(1.0, 0.75, 0.4) * band * u_strength;
}
