/* cube_array.glsl -- Cube map arrays, also where the language has none
 *
 * Local monolith patch 38 (see patches.md). Desktop GLSL: the built-in samplerCubeArray.
 * GLSL ES 3.00 (WebGL 2): a 2D array with six layers per cube in GL's layer-face order;
 * the face is chosen here, and color lookups filter across the cube's edges as the
 * hardware does for a seamless cube map (the small, rough levels of an ambient map are
 * all edge, so clamping there would show the faces).
 */

#ifndef LIB_CUBE_ARRAY_GLSL
#define LIB_CUBE_ARRAY_GLSL

#ifndef GL_ES

#define CubeArray       samplerCubeArray
#define CubeArrayShadow samplerCubeArrayShadow

#define CubeArrayTexture(tex, coord)                texture(tex, coord)
#define CubeArrayTextureLod(tex, coord, lod)        textureLod(tex, coord, lod)
#define CubeArrayTextureShadow(tex, coord, ref)     texture(tex, coord, ref)

#else

#define CubeArray       sampler2DArray
#define CubeArrayShadow sampler2DArrayShadow

// The face a direction points at (+X -X +Y -Y +Z -Z) and the position on it in [-1, 1]
// (the face table of the OpenGL specification)
int CubeArray_Face(vec3 dir, out vec2 st)
{
    vec3 a = abs(dir);
    if (a.z >= a.x && a.z >= a.y)
    {
        st = vec2(dir.z > 0.0 ? dir.x : -dir.x, -dir.y) / a.z;
        return dir.z > 0.0 ? 4 : 5;
    }
    if (a.y >= a.x)
    {
        st = vec2(dir.x, dir.y > 0.0 ? dir.z : -dir.z) / a.y;
        return dir.y > 0.0 ? 2 : 3;
    }
    st = vec2(dir.x > 0.0 ? -dir.z : dir.z, -dir.y) / a.x;
    return dir.x > 0.0 ? 0 : 1;
}

// The inverse: the point of a face's plane at distance ma from the cube's center
vec3 CubeArray_Direction(int face, vec2 st, float ma)
{
    if (face == 0) return vec3(ma, -st.y, -st.x);
    if (face == 1) return vec3(-ma, -st.y, st.x);
    if (face == 2) return vec3(st.x, ma, st.y);
    if (face == 3) return vec3(st.x, -ma, -st.y);
    if (face == 4) return vec3(st.x, -st.y, ma);
    return vec3(-st.x, -st.y, -ma);
}

// One texel; p may lie one texel outside the face on one axis: then the texel of the
// neighbouring face that touches the edge there
vec4 CubeArray_Texel(highp sampler2DArray tex, int face, int cube, ivec2 p, int size, int level)
{
    if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, ivec2(size))))
    {
        // Half a texel past the edge on the neighbour: on the edge's plane (st = +-1) and
        // half a texel (1 / size in [-1, 1]) down from this face
        vec2 st = clamp((vec2(p) * 2.0 + 1.0) / float(size) - 1.0, -1.0, 1.0);
        vec2 outside;
        int neighbour = CubeArray_Face(CubeArray_Direction(face, st, 1.0 - 1.0 / float(size)), outside);
        face = neighbour;
        p = clamp(ivec2(floor((outside * 0.5 + 0.5) * float(size))), ivec2(0), ivec2(size - 1));
    }
    return texelFetch(tex, ivec3(p, cube * 6 + face), level);
}

// Bilinear lookup in one level
vec4 CubeArray_Level(highp sampler2DArray tex, int face, vec2 uv, int cube, int level)
{
    int size = textureSize(tex, level).x;
    vec2 p = uv * float(size) - 0.5;
    ivec2 p0 = ivec2(floor(p));
    ivec2 p1 = p0 + 1;

    // The four texels lie on this face: the hardware filters
    if (all(greaterThanEqual(p0, ivec2(0))) && all(lessThan(p1, ivec2(size))))
    {
        return textureLod(tex, vec3(uv, float(cube * 6 + face)), float(level));
    }

    vec2 f = p - vec2(p0);
    bvec2 low = lessThan(p0, ivec2(0));
    bvec2 high = greaterThanEqual(p1, ivec2(size));

    ivec2 c[4] = ivec2[4](p0, ivec2(p1.x, p0.y), ivec2(p0.x, p1.y), p1);
    // Local patch 67: not a float array, which the compiler of some Mali phones refuses (S0032)
    vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);

    // At a corner of the cube only three faces meet: the missing fourth texel is their average
    vec4 sum = vec4(0.0), three = vec4(0.0);
    float missing = 0.0;
    for (int i = 0; i < 4; i++)
    {
        bool outX = c[i].x < 0 || c[i].x >= size;
        bool outY = c[i].y < 0 || c[i].y >= size;
        if (outX && outY) { missing += w[i]; continue; }
        vec4 t = CubeArray_Texel(tex, face, cube, c[i], size, level);
        sum += w[i] * t;
        three += t;
    }
    return sum + missing * three / 3.0;
}

vec4 CubeArrayTextureLod(highp sampler2DArray tex, vec4 coord, float lod)
{
    vec2 st;
    int face = CubeArray_Face(coord.xyz, st);
    vec2 uv = st * 0.5 + 0.5;
    int cube = int(coord.w + 0.5);

    float level = max(lod, 0.0);
    int l0 = int(floor(level));
    float f = level - float(l0);

    vec4 color = CubeArray_Level(tex, face, uv, cube, l0);
    if (f > 0.0) color = mix(color, CubeArray_Level(tex, face, uv, cube, l0 + 1), f);
    return color;
}

// (the arrays sampled without a level have only one)
vec4 CubeArrayTexture(highp sampler2DArray tex, vec4 coord)
{
    return CubeArrayTextureLod(tex, coord, 0.0);
}

// Depth comparison, filtered by the hardware inside a face. At an edge it clamps instead of
// reading the neighbour: half a texel of a shadow map, under the spread of the 8 taps
float CubeArrayTextureShadow(highp sampler2DArrayShadow tex, vec4 coord, float ref)
{
    vec2 st;
    int face = CubeArray_Face(coord.xyz, st);
    return texture(tex, vec4(st * 0.5 + 0.5, float(int(coord.w + 0.5) * 6 + face), ref));
}

#endif // GL_ES

#endif // LIB_CUBE_ARRAY_GLSL
