#version 450
#extension GL_GOOGLE_include_directive : require
// Quarter-res 4x4 box luminance downsample feeding Qualcomm Adreno HW Optical Flow (VK_NV_optical_flow).
// u_src = full-res swapchain / history frame (RGBA8) -> outputs R8_UNORM luminance.
#include "upscaler_common.glsl"

void main()
{
    highp vec2 d = pc.src_inv; // 1/fullW, 1/fullH
    vec3 c0 = texture(u_src, v_uv + vec2(-d.x, -d.y)).rgb;
    vec3 c1 = texture(u_src, v_uv + vec2( d.x, -d.y)).rgb;
    vec3 c2 = texture(u_src, v_uv + vec2(-d.x,  d.y)).rgb;
    vec3 c3 = texture(u_src, v_uv + vec2( d.x,  d.y)).rgb;
    float y = aaLuma((c0 + c1 + c2 + c3) * 0.25);
    o_color = vec4(clamp(y, 0.0, 1.0), 0.0, 0.0, 1.0);
}
