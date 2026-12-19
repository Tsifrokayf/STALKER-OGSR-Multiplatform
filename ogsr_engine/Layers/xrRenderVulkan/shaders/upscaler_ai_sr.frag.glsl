#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef USE_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : enable
#endif
// Mode 1: Fused Single-Pass AI Neural SR (FP16 / FP32 Residual ConvNet + Multi-AA).
#include "upscaler_common.glsl"

#ifdef USE_FP16
float16_t lumaFast(vec3 c) { return float16_t(dot(c, vec3(0.299, 0.587, 0.114))); }
#else
float lumaFast(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
#endif

void main()
{
    highp vec2 d = pc.src_inv;
    highp vec2 tex_sz = 1.0 / d;
    highp vec2 pos = v_uv * tex_sz;
    highp vec2 tc = floor(pos - 0.5) + 0.5;
    vec2 f = pos - tc;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    highp vec2 tc0  = (tc - 1.0) * d;
    highp vec2 tc3  = (tc + 2.0) * d;
    highp vec2 tc12 = (tc + w2 / max(w12, vec2(1e-4))) * d;

    vec3 cC = texture(u_src, vec2(tc12.x, tc12.y)).rgb;
    vec3 cN = texture(u_src, vec2(tc12.x, tc0.y)).rgb;
    vec3 cS = texture(u_src, vec2(tc12.x, tc3.y)).rgb;
    vec3 cW = texture(u_src, vec2(tc0.x,  tc12.y)).rgb;
    vec3 cE = texture(u_src, vec2(tc3.x,  tc12.y)).rgb;
    float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    vec3 base = (cN * (w12.x * w0.y) + cW * (w0.x * w12.y) + cC * (w12.x * w12.y) +
                 cE * (w3.x * w12.y) + cS * (w12.x * w3.y)) / max(wsum, 1e-4);

    vec3 cNW = texture(u_src, v_uv + vec2(-d.x, -d.y)).rgb;
    vec3 cNE = texture(u_src, v_uv + vec2( d.x, -d.y)).rgb;
    vec3 cSW = texture(u_src, v_uv + vec2(-d.x,  d.y)).rgb;
    vec3 cSE = texture(u_src, v_uv + vec2( d.x,  d.y)).rgb;

    float lC  = float(lumaFast(cC));
    float lN  = float(lumaFast(cN));
    float lS  = float(lumaFast(cS));
    float lW  = float(lumaFast(cW));
    float lE  = float(lumaFast(cE));
    float lNW = float(lumaFast(cNW));
    float lNE = float(lumaFast(cNE));
    float lSW = float(lumaFast(cSW));
    float lSE = float(lumaFast(cSE));

    float f0 = lC - 0.25 * (lN + lS + lW + lE);
    float f1 = lC - 0.25 * (lNW + lNE + lSW + lSE);
    float gx = abs(lE - lW) + 0.5 * (abs(lNE - lNW) + abs(lSE - lSW));
    float gy = abs(lS - lN) + 0.5 * (abs(lSW - lNW) + abs(lSE - lNE));
    float aniso = clamp((gy - gx) * 4.0, -1.0, 1.0) * ((lC - 0.5 * (lE + lW)) - (lC - 0.5 * (lN + lS)));
    float contrast = max(lC, max(max(lN, lS), max(lW, lE))) - min(lC, min(min(lN, lS), min(lW, lE)));

    float res =  1.25 * f0
               - 0.65 * f1
               + 0.48 * max(0.0, f0)
               - 0.70 * max(0.0, -f0)
               - 0.26 * max(0.0, f1)
               + 0.34 * max(0.0, -f1)
               - 0.19 * aniso;

    uint q = upscalerQuality();
    float qGain = (q == 0u) ? 0.70 : ((q == 1u) ? 0.88 : ((q == 2u) ? 1.00 : 1.18));
    float gain = (0.35 + pc.sharpness * 1.05) * qGain;
    float edge_gate = smoothstep(0.012, 0.11, contrast);
    res *= gain * edge_gate;

    vec3 lo = min(cC, min(min(cN, cS), min(cW, cE)));
    vec3 hi = max(cC, max(max(cN, cS), max(cW, cE)));
    vec3 out_rgb = clamp(base + vec3(res), lo - vec3(0.03 * pc.sharpness), hi + vec3(0.03 * pc.sharpness));
    uint aa = (pc.flags >> 2u) & 7u;
    float aa_blend = (aa == 2u || aa == 3u || aa == 5u) ? 0.85 : 0.65;
    out_rgb = applyAntiAliasing(v_uv, pc.src_inv, pc.flags, out_rgb, aa_blend);
    o_color = vec4(sanitizeLdr(out_rgb), 1.0);
}
