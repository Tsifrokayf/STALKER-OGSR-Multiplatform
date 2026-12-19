#version 450
#extension GL_GOOGLE_include_directive : require
// Frame Generation Mode 2 Pass 2: Full-res Bidirectional Optical-Flow Warp + Disocclusion Guard.
// u_src = prev frame (t=0), u_aux = curr frame (t=1), u_flow = quarter-res MV map.
#include "upscaler_common.glsl"

void main()
{
    vec3 cCurr = texture(u_aux, v_uv).rgb;
    vec3 cPrev = texture(u_src, v_uv).rgb;
    highp vec2 fd = pc.src_inv;
    vec4 fC = texture(u_flow, v_uv);
    vec4 fL = texture(u_flow, v_uv + vec2(-fd.x, 0.0));
    vec4 fR = texture(u_flow, v_uv + vec2( fd.x, 0.0));
    vec4 fT = texture(u_flow, v_uv + vec2(0.0, -fd.y));
    vec4 fB = texture(u_flow, v_uv + vec2(0.0,  fd.y));
    vec4 fSmooth = (fC * 2.0 + fL + fR + fT + fB) * (1.0 / 6.0);

    // Static HUD / zero-motion lock.
    if (fSmooth.w > 0.72 || length(cCurr - cPrev) < 0.02) {
        o_color = vec4(cCurr, 1.0);
        return;
    }

    highp vec2 v_uv_off = fSmooth.xy * pc.out_inv;
    vec3 wPrev = texture(u_src, clamp(v_uv - 0.5 * v_uv_off, vec2(0.001), vec2(0.999))).rgb;
    vec3 wCurr = texture(u_aux, clamp(v_uv + 0.5 * v_uv_off, vec2(0.001), vec2(0.999))).rgb;
    float warpErr = length(wPrev - wCurr);
    vec3 mid = 0.5 * (wPrev + wCurr);

    float fallback = clamp(smoothstep(0.16, 0.42, warpErr) + (1.0 - fSmooth.z) * 0.45, 0.0, 1.0);
    o_color = vec4(mix(mid, cCurr, fallback), 1.0);
}
