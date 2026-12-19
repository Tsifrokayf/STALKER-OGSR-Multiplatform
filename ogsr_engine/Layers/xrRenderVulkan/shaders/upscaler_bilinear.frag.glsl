#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 0: Baseline Bilinear + Multi-AA.
#include "upscaler_common.glsl"

void main()
{
    vec3 c = texture(u_src, v_uv).rgb;
    c = applyAntiAliasing(v_uv, pc.src_inv, pc.flags, c, 1.0);
    o_color = vec4(sanitizeLdr(c), 1.0);
}
