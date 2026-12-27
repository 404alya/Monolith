/* fogbank.glsl -- The fog banks in front of a surface drawn after them (local patch 62)
 *
 * Local monolith patch 62 (see patches.md). The scene behind a blended surface already carries the
 * whole bank, so the surface takes the part in front of itself on its own colour.
 */

uniform sampler2D uBankLightTex;
uniform sampler2D uBankRangeTex;
uniform int uBankBlend;     // the draw's R3D_BlendMode

vec4 FogBankMix(vec4 color, vec2 uv, float dist)
{
    vec4 range = textureLod(uBankRangeTex, uv, 0.0);
    if (range.a < 1e-3) return color;

    // The share of the bank's opacity nearer than the surface: x^p between the first and the last
    // thing the ray met, with the p that has the stored mean. All of it at the end, none before the start
    vec3 r = range.xyz / range.a;
    float len = max(r.y - r.x, 1e-3);
    float m = clamp((r.z - r.x) / len, 0.05, 0.95);
    float x = clamp((dist - r.x) / len, 0.0, 1.0);
    float share = pow(x, m / (1.0 - m));

    vec4 bank = textureLod(uBankLightTex, uv, 0.0) * share;
    float through = 1.0 - bank.a;
    if (uBankBlend == 0) return vec4(color.rgb * through + bank.rgb, color.a);              // alpha
    if (uBankBlend == 3) return vec4(mix(vec3(1.0), color.rgb, through), color.a);          // multiply
    if (uBankBlend == 4) return vec4(color.rgb * through + bank.rgb * color.a, color.a);    // premultiplied
    return vec4(color.rgb * through, color.a);                                              // additive
}
