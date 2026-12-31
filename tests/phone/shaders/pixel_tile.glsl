// A pixel-art tile laid over the world, 16 art pixels a metre, whatever the size of the box: the face's main
// direction picks the plane. The fetch goes to the middle of the art pixel (crisp up close) with the slopes of the
// unsnapped position (mipmaps far away). One sampler, one fetch, no noise. `albedo` tints the tile.
#pragma usage opaque shadow

uniform sampler2D u_tile;
uniform float u_size;       // metres a tile covers
uniform float u_texels;     // art pixels along a side of the tile

void fragment()
{
    vec3 n = abs(NORMAL);
    vec2 p = vec2(POSITION.x, -POSITION.y);
    if (n.y > 0.7) p = POSITION.xz;
    else if (n.x > n.z) p = vec2(POSITION.z, -POSITION.y);
    vec2 uv = p / u_size;
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    uv = (floor(uv * u_texels + 0.001) + 0.5) / u_texels;
    ALBEDO *= textureGrad(u_tile, uv, dx, dy).rgb;
}
