#version 450
#extension GL_GOOGLE_include_directive : require
// Ultra-fast passthrough copy for TAA output and background FrameGen real-frame pacer.
#include "upscaler_common.glsl"

void main()
{
    o_color = vec4(texture(u_src, v_uv).rgb, 1.0);
}
