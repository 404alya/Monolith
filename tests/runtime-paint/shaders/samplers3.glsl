// Three samplers: the paint stage would be the fourth stage's third, so runtime paint refuses this material
// (MS_PAINT_NOT_PAINTABLE, logged once at load); it draws as it is

#pragma usage opaque shadow

uniform sampler2D u_a;
uniform sampler2D u_b;
uniform sampler2D u_c;

void fragment()
{
    vec4 a = texture(u_a, TEXCOORD), b = texture(u_b, TEXCOORD * 2.0), c = texture(u_c, TEXCOORD * 3.0);
    ALBEDO = mix(vec3(0.55, 0.5, 0.45), a.rgb, a.a) * 0.6 + b.rgb * b.a * 0.3 + c.rgb * c.a * 0.2;
    ROUGHNESS = 0.8;
}
