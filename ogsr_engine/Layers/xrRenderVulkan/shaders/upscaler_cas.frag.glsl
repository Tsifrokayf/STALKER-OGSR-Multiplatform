#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 5: AMD FidelityFX CAS (Contrast Adaptive Sharpening) + Multi-AA.
#include "upscaler_common.glsl"

void main()
{
    highp vec2 d = pc.src_inv;
    vec3 e  = texture(u_src, v_uv).rgb;
    vec3 b  = texture(u_src, v_uv + vec2( 0.0, -d.y)).rgb;
    vec3 dL = texture(u_src, v_uv + vec2(-d.x,  0.0)).rgb;
    vec3 f  = texture(u_src, v_uv + vec2( d.x,  0.0)).rgb;
    vec3 h  = texture(u_src, v_uv + vec2( 0.0,  d.y)).rgb;
    vec3 a  = texture(u_src, v_uv + vec2(-d.x, -d.y)).rgb;
    vec3 c  = texture(u_src, v_uv + vec2( d.x, -d.y)).rgb;
    vec3 g  = texture(u_src, v_uv + vec2(-d.x,  d.y)).rgb;
    vec3 i  = texture(u_src, v_uv + vec2( d.x,  d.y)).rgb;

    vec3 mn = min(min(min(dL, e), min(f, b)), h);
    mn += min(mn, min(min(a, c), min(g, i)));
    vec3 mx = max(max(max(dL, e), max(f, b)), h);
    mx += max(mx, max(max(a, c), max(g, i)));

    vec3 rcpM = 1.0 / max(mx, vec3(1e-4));
    vec3 amp = clamp(min(mn, 2.0 - mx) * rcpM, 0.0, 1.0);
    amp = sqrt(amp);
    float peak = -1.0 / mix(8.0, 5.0, pc.sharpness);
    vec3 w = amp * peak;
    vec3 col = (b * w + dL * w + f * w + h * w + e) / (1.0 + 4.0 * w);
    uint aa = (pc.flags >> 2u) & 7u;
    float aa_blend = (aa == 2u || aa == 3u || aa == 5u) ? 0.85 : 0.65;
    col = applyAntiAliasing(v_uv, pc.src_inv, pc.flags, col, aa_blend);
    o_color = vec4(sanitizeLdr(col), 1.0);
}
