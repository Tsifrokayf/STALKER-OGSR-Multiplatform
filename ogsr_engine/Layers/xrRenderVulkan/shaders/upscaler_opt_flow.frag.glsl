#version 450
#extension GL_GOOGLE_include_directive : require
// Frame Generation Mode 2 Pass 1: Quarter-res Coarse-to-Fine Block-Matching Optical Flow.
// u_src = prev frame (t=0), u_aux = curr frame (t=1).
// Outputs vec4(vx_full_px, vy_full_px, confidence, static_hud_mask) in R16G16B16A16_SFLOAT.
#include "upscaler_common.glsl"

float ofLuma(sampler2D tex, highp vec2 uv)
{
    return dot(texture(tex, uv).rgb, vec3(0.299, 0.587, 0.114));
}

vec4 patchDesc(sampler2D tex, highp vec2 uv, highp vec2 step_uv, out float centerL)
{
    centerL = ofLuma(tex, uv);
    return vec4(
        ofLuma(tex, uv + vec2(-step_uv.x, 0.0)),
        ofLuma(tex, uv + vec2( step_uv.x, 0.0)),
        ofLuma(tex, uv + vec2(0.0, -step_uv.y)),
        ofLuma(tex, uv + vec2(0.0,  step_uv.y)));
}

float evalSad(vec4 pRef, float cRef, highp vec2 uv, vec2 candPx, highp vec2 fullInv, highp vec2 patchStep)
{
    highp vec2 q = clamp(uv + candPx * fullInv, vec2(0.002), vec2(0.998));
    float cQ;
    vec4 pQ = patchDesc(u_aux, q, patchStep, cQ);
    vec4 d = abs(pRef - pQ);
    return (abs(cRef - cQ) * 1.4 + d.x + d.y + d.z + d.w) * 0.185;
}

void main()
{
    highp vec2 fullInv = pc.out_inv;
    highp vec2 patchStep = fullInv * 2.5;
    float cRef;
    vec4 pRef = patchDesc(u_src, v_uv, patchStep, cRef);

    float sad0 = evalSad(pRef, cRef, v_uv, vec2(0.0), fullInv, patchStep);
    // Lock static HUD / zero-motion regions immediately (zero jitter on minimap/crosshair/text).
    if (sad0 < 0.018) {
        o_color = vec4(0.0, 0.0, 1.0, 1.0);
        return;
    }

    vec2 bestV = vec2(0.0);
    float bestSad = sad0;

    const vec2 kDirs[8] = vec2[8](
        vec2( 1.0,  0.0), vec2(-1.0,  0.0), vec2( 0.0,  1.0), vec2( 0.0, -1.0),
        vec2( 0.7,  0.7), vec2(-0.7,  0.7), vec2( 0.7, -0.7), vec2(-0.7, -0.7));
    for (int i = 0; i < 8; ++i) {
        vec2 c1 = kDirs[i] * 5.0;
        float s1 = evalSad(pRef, cRef, v_uv, c1, fullInv, patchStep) + 0.004;
        if (s1 < bestSad) { bestSad = s1; bestV = c1; }
        vec2 c2 = kDirs[i] * 12.0;
        float s2 = evalSad(pRef, cRef, v_uv, c2, fullInv, patchStep) + 0.008;
        if (s2 < bestSad) { bestSad = s2; bestV = c2; }
    }

    vec2 baseV = bestV;
    for (int i = 0; i < 4; ++i) {
        vec2 cf = baseV + kDirs[i] * 2.0;
        float sf = evalSad(pRef, cRef, v_uv, cf, fullInv, patchStep) + 0.002;
        if (sf < bestSad) { bestSad = sf; bestV = cf; }
    }

    float sL = evalSad(pRef, cRef, v_uv, bestV + vec2(-1.0, 0.0), fullInv, patchStep);
    float sR = evalSad(pRef, cRef, v_uv, bestV + vec2( 1.0, 0.0), fullInv, patchStep);
    float sT = evalSad(pRef, cRef, v_uv, bestV + vec2(0.0, -1.0), fullInv, patchStep);
    float sB = evalSad(pRef, cRef, v_uv, bestV + vec2(0.0,  1.0), fullInv, patchStep);
    float dx = clamp((sL - sR) / max(2.0 * (sL + sR - 2.0 * bestSad), 0.01), -0.5, 0.5);
    float dy = clamp((sT - sB) / max(2.0 * (sT + sB - 2.0 * bestSad), 0.01), -0.5, 0.5);
    bestV = clamp(bestV + vec2(dx, dy), vec2(-16.0), vec2(16.0));

    float conf = clamp(1.0 - bestSad * 3.5, 0.0, 1.0);
    float staticMask = smoothstep(0.035, 0.014, sad0);
    o_color = vec4(bestV.x, bestV.y, conf, staticMask);
}
