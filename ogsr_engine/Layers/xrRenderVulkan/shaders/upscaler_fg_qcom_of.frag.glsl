#version 450
#extension GL_GOOGLE_include_directive : require
// Frame Generation Mode 3: Qualcomm Adreno HW Optical Flow (VK_NV_optical_flow) Bidirectional Warp.
//   u_src  = prev real frame (t=0)
//   u_aux  = curr real frame (t=1)
//   u_flow = VK_NV_optical_flow R16G16B16A16_SFLOAT output at 1/32 grid (8x8 blocks on quarter-res R8 luma).
//            Empirically verified on Adreno 850 & Adreno 825:
//              flow.xy = prevPos - currPos in quarter-res pixels (so full-res px = flow.xy * 4.0)
//              flow.z  = HW confidence / cost score
#include "upscaler_common.glsl"

void main()
{
    vec3 cCurr = texture(u_aux, v_uv).rgb;
    vec3 cPrev = texture(u_src, v_uv).rgb;

    // Static HUD / zero-motion lock (keeps minimap, crosshair, FPS HUD, touch buttons rock-solid).
    float diff0 = length(cCurr - cPrev);
    if (diff0 < 0.020) {
        o_color = vec4(cCurr, 1.0);
        return;
    }

    // Spatial 5-tap smoothing across the 8x8 HW optical-flow grid to eliminate block seams.
    highp vec2 fd = pc.src_inv; // 1/flowW, 1/flowH
    vec4 fC = texture(u_flow, v_uv);
    vec4 fL = texture(u_flow, clamp(v_uv + vec2(-fd.x, 0.0), vec2(0.0), vec2(1.0)));
    vec4 fR = texture(u_flow, clamp(v_uv + vec2( fd.x, 0.0), vec2(0.0), vec2(1.0)));
    vec4 fT = texture(u_flow, clamp(v_uv + vec2(0.0, -fd.y), vec2(0.0), vec2(1.0)));
    vec4 fB = texture(u_flow, clamp(v_uv + vec2(0.0,  fd.y), vec2(0.0), vec2(1.0)));
    vec2 flowQ = (fC.xy * 2.0 + fL.xy + fR.xy + fT.xy + fB.xy) * (1.0 / 6.0);

    if (isnan(flowQ.x) || isinf(flowQ.x) || isnan(flowQ.y) || isinf(flowQ.y)) flowQ = vec2(0.0);

    // Quarter-res pixels * 4.0 = full-res pixels; clamp to +/- 64 full-res pixels for stability.
    vec2 mvFullPx = clamp(flowQ * 4.0, vec2(-64.0), vec2(64.0));
    highp vec2 mvUv = mvFullPx * pc.out_inv;

    // Verified sign: flow = prevPos - currPos => prev at (uv + 0.5*mvUv), curr at (uv - 0.5*mvUv).
    highp vec2 uvPrev = clamp(v_uv + 0.5 * mvUv, vec2(0.001), vec2(0.999));
    highp vec2 uvCurr = clamp(v_uv - 0.5 * mvUv, vec2(0.001), vec2(0.999));
    vec3 wPrev = texture(u_src, uvPrev).rgb;
    vec3 wCurr = texture(u_aux, uvCurr).rgb;

    float warpErr = length(wPrev - wCurr);
    vec3 mid = 0.5 * (wPrev + wCurr);

    // Disocclusion / large-error guard blends smoothly back to cCurr (no tearing/ghosting on fast pans).
    uint q = upscalerQuality();
    float errLo = (q >= 2u) ? 0.14 : 0.18;
    float errHi = (q >= 2u) ? 0.36 : 0.44;
    float flowDiv = length(fL.xy - fR.xy) + length(fT.xy - fB.xy);
    float disocc = smoothstep(errLo, errHi, warpErr) + smoothstep(6.0, 18.0, flowDiv) * 0.35;
    float staticBlend = smoothstep(0.045, 0.018, diff0);
    float fallback = clamp(max(disocc, staticBlend), 0.0, 1.0);

    o_color = vec4(sanitizeLdr(mix(mid, cCurr, fallback)), 1.0);
}
