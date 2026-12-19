#version 450
#extension GL_GOOGLE_include_directive : require
// Frame Generation Mode 1 (2x Fast): Single-pass multi-scale gradient optical flow + static HUD lock.
// u_src = prev frame (t=0), u_aux = curr frame (t=1). Outputs interpolated t=0.5 frame.
#include "upscaler_common.glsl"

float fgLuma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main()
{
    vec3 p0 = texture(u_src, v_uv).rgb;
    vec3 c0 = texture(u_aux, v_uv).rgb;
    float rawDiff = length(c0 - p0);
    // Static HUD / sky / zero-motion regions stay 100% locked with zero ghosting or blur.
    if (rawDiff < 0.025) {
        o_color = vec4(mix(p0, c0, 0.5), 1.0);
        return;
    }
    // Scene cut / sharp transition guard.
    if (rawDiff > 0.65) {
        o_color = vec4(c0, 1.0);
        return;
    }
    highp vec2 d = pc.out_inv;
    float ix = 0.0, iy = 0.0, it = 0.0;
    for (int s = 0; s < 2; ++s) {
        highp float stepPx = (s == 0) ? 1.5 : 4.5;
        float w = (s == 0) ? 1.0 : 0.65;
        float pL = fgLuma(texture(u_src, v_uv + vec2(-stepPx * d.x, 0.0)).rgb);
        float pR = fgLuma(texture(u_src, v_uv + vec2( stepPx * d.x, 0.0)).rgb);
        float pT = fgLuma(texture(u_src, v_uv + vec2(0.0, -stepPx * d.y)).rgb);
        float pB = fgLuma(texture(u_src, v_uv + vec2(0.0,  stepPx * d.y)).rgb);
        float cL = fgLuma(texture(u_aux, v_uv + vec2(-stepPx * d.x, 0.0)).rgb);
        float cR = fgLuma(texture(u_aux, v_uv + vec2( stepPx * d.x, 0.0)).rgb);
        float cT = fgLuma(texture(u_aux, v_uv + vec2(0.0, -stepPx * d.y)).rgb);
        float cB = fgLuma(texture(u_aux, v_uv + vec2(0.0,  stepPx * d.y)).rgb);
        ix += w * 0.25 * ((pR - pL) + (cR - cL)) / stepPx;
        iy += w * 0.25 * ((pB - pT) + (cB - cT)) / stepPx;
        it += w * 0.25 * ((cL - pL) + (cR - pR) + (cT - pT) + (cB - pB));
    }
    float denom = ix * ix + iy * iy + 0.0025;
    vec2 v_px = clamp(vec2(-it * ix, -it * iy) / denom, vec2(-12.0), vec2(12.0));
    highp vec2 v_uv_off = v_px * d;
    vec3 wPrev = texture(u_src, clamp(v_uv - 0.5 * v_uv_off, vec2(0.001), vec2(0.999))).rgb;
    vec3 wCurr = texture(u_aux, clamp(v_uv + 0.5 * v_uv_off, vec2(0.001), vec2(0.999))).rgb;
    float warpErr = length(wPrev - wCurr);
    vec3 mid = 0.5 * (wPrev + wCurr);
    float disocc = smoothstep(0.18, 0.45, warpErr);
    o_color = vec4(mix(mid, c0, disocc), 1.0);
}
