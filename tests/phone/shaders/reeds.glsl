// Reeds: thin boxes that bend in the wind, more toward the tip. Reads the unit cube (POSITION.y -0.5 .. 0.5) and the
// instance in vertex(), so the material is `instanced on`: the one instanced draw with a vertex stage of its own.
#pragma usage opaque

uniform float u_time;       // runtime/map.c, from the effect clock

varying float v_height;

void vertex()
{
    v_height = POSITION.y + 0.5;
    float gust = sin(u_time * 1.6 + INSTANCE_POSITION.x * 0.9 + INSTANCE_POSITION.z * 0.7);
    float bend = v_height * v_height * (0.10 + 0.09 * gust);
    POSITION.x += bend / INSTANCE_SCALE.x;
}

void fragment()
{
    float band = floor(v_height * 12.0) / 12.0;             // colour steps, as in a drawn reed
    ALBEDO *= mix(0.6, 1.25, band);
}
