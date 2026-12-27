/* fogbank_compose.frag -- Blends the marched fog banks over the scene (local patch 62)
 *
 * Local monolith patch 62 (see patches.md).
 */

#version 330 core

#include <lib/sampling.glsl>

noperspective in vec2 vTexCoord;

out vec4 FragColor;     // premultiplied

uniform sampler2D uBankLightTex;
uniform sampler2D uDepthTex;

void main()
{
    float refDepth = texelFetch(uDepthTex, ivec2(gl_FragCoord.xy), 0).r;
    float depthSharpness = 1.0 / max(refDepth * 0.1, 0.05);
    FragColor = S_Upsample(uBankLightTex, uDepthTex, vTexCoord, refDepth, depthSharpness);
}
