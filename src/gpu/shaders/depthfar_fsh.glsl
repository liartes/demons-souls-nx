// depthfar_fsh.glsl -- "depthfar_ps" (rsxc_occ.inc): of the scene's depth at t0, the farthest of the block of pixels
// each pixel of the small target stands for. A block is rounded outwards: never nearer than what it covers.
#version 460

layout (location = 0) in vec2 inUv;
layout (location = 0) out vec4 outColor;

layout (binding = 0) uniform sampler2D depth;

void main()
{
    ivec2 size = textureSize(depth, 0), small = ivec2(160, 90);
    ivec2 at = clamp(ivec2(inUv * vec2(small)), ivec2(0), small - 1);
    ivec2 from = at * size / small, to = min((at + 1) * size / small + 1, size);
    if (size % small == ivec2(0)) to = (at + 1) * size / small;
    float far = 0.0;
    if (size == small * 8)
    {   // 8 x 8 whole pixels: sixteen reads of 2 x 2, each at the corner its four pixels share, none waiting for another
        // (64 one after the other below: 2.0 ms of GPU an image at the Palace, 0.5 so, 2026-12-22)
        vec2 one = 1.0 / vec2(size), at0 = (vec2(at * 8) + 1.0) * one, two = 2.0 * one;
#define G(x, y) textureGather(depth, at0 + vec2(x, y) * two, 0)
        vec4 a = max(max(G(0, 0), G(1, 0)), max(G(2, 0), G(3, 0)));
        vec4 b = max(max(G(0, 1), G(1, 1)), max(G(2, 1), G(3, 1)));
        vec4 c = max(max(G(0, 2), G(1, 2)), max(G(2, 2), G(3, 2)));
        vec4 d = max(max(G(0, 3), G(1, 3)), max(G(2, 3), G(3, 3)));
        vec4 m = max(max(a, b), max(c, d));
        far = max(max(m.x, m.y), max(m.z, m.w));
    }
    else   // (no return above: Ryujinx has no Pret, and never came out of the shader)
        for (int y = from.y; y < to.y; y++)
            for (int x = from.x; x < to.x; x++)
                far = max(far, texelFetch(depth, ivec2(x, y), 0).r);
    outColor = vec4(far);
}
