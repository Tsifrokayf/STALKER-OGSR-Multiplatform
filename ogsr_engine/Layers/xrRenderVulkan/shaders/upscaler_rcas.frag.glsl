#version 450
#extension GL_GOOGLE_include_directive : require
// Pass 2 for Qualcomm HW Polyphase SR: AMD RCAS + Multi-AA.
#include "upscaler_common.glsl"

void main()
{
    highp vec2 d = pc.out_inv;
    vec3 e  = texture(u_src, v_uv).rgb;
    vec3 b  = texture(u_src, v_uv + vec2(0.0, -d.y)).rgb;
    vec3 dL = texture(u_src, v_uv + vec2(-d.x, 0.0)).rgb;
    vec3 f  = texture(u_src, v_uv + vec2( d.x, 0.0)).rgb;
    vec3 h  = texture(u_src, v_uv + vec2(0.0,  d.y)).rgb;

    float bL  = b.b  * 0.5 + (b.r  * 0.5 + b.g);
    float dLL = dL.b * 0.5 + (dL.r * 0.5 + dL.g);
    float eL  = e.b  * 0.5 + (e.r  * 0.5 + e.g);
    float fL  = f.b  * 0.5 + (f.r  * 0.5 + f.g);
    float hL  = h.b  * 0.5 + (h.r  * 0.5 + h.g);

    float mn4L = min(min(bL, dLL), min(fL, hL));
    float mx4L = max(max(bL, dLL), max(fL, hL));
    float hitMinL = min(mn4L, eL) / max(4.0 * mx4L, 1e-4);
    float hitMaxL = (1.0 - max(mx4L, eL)) / max(4.0 * mn4L - 4.0, -1e-4);
    float lobeL = max(-hitMinL, hitMaxL);
    float maxLobe = mix(0.04, 0.22, pc.sharpness);
    float lobe = max(-maxLobe, min(lobeL, 0.0));
    vec3 col = (lobe * (b + dL + f + h) + e) / (4.0 * lobe + 1.0);
    col = applyAntiAliasing(v_uv, pc.out_inv, pc.flags, col, 1.0);
    o_color = vec4(sanitizeLdr(col), 1.0);
}
