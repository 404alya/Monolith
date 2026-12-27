/* probe_face.frag -- One face of a box probe's cubemap from a rendered frame (local patch 64)
 *
 * Local monolith patch 64 (see patches.md).
 */

#version 330 core

noperspective in vec2 vTexCoord;

out vec4 FragColor;

uniform sampler2D uSceneTex;
uniform vec2 uTexel;        //< size of a face's texel in texture coordinates

const int TAPS = 4;

void main()
{
    // The frame has more pixels than the face: the mean over the texel. A pixel far brighter than the rest
    // of its texel (a lamp seen edge-on) counts by its tonemapped weight, or it would sparkle
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int y = 0; y < TAPS; y++)
    {
        for (int x = 0; x < TAPS; x++)
        {
            vec2 offset = (vec2(float(x), float(y)) + 0.5) / float(TAPS) - 0.5;
            vec3 color = max(textureLod(uSceneTex, vTexCoord + offset * uTexel, 0.0).rgb, vec3(0.0));
            float weight = 1.0 / (1.0 + max(color.r, max(color.g, color.b)));
            sum += color * weight;
            weights += weight;
        }
    }
    FragColor = vec4(min(sum / weights, vec3(1000.0)), 1.0);
}
