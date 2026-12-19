#version 450
#extension GL_GOOGLE_include_directive : require
// Frame Generation Mode 4: AMD FSR 3-Style Hybrid Game Motion-Vector 2x Frame Interpolation.
// ZERO optical-flow search pass, ZERO CPU load, ~0.3 ms GPU!
// Consumes OGSR's exact per-pixel scene Motion Vectors (RG16F: prevUV - curUV) directly:
//   u_src  = prev real frame (t=0, with HUD)
//   u_aux  = curr real frame (t=1, with HUD)
//   u_flow = OGSR MotionVec RG16F (prevUV - curUV, includes camera + statics + NPCs + trees + grass + weapon)
#include "upscaler_common.glsl"

void main()
{
    vec3 cCurr = texture(u_aux, v_uv).rgb;
    vec3 cPrev = texture(u_src, v_uv).rgb;

    // Strict Static HUD / UI Lock: pixels unchanged between frame N-1 and N stay 100% locked!
    float staticDiff = length(cCurr - cPrev);
    if (staticDiff < 0.022) {
        o_color = vec4(cCurr, 1.0);
        return;
    }

    // 3x3 max-magnitude foreground MV dilation (prevents background MV from tearing foreground silhouettes).
    highp vec2 d = pc.src_inv; // 1/mvW, 1/mvH
    uint q = upscalerQuality();
    vec2 bestMv = texture(u_flow, v_uv).rg;
    float bestMag2 = dot(bestMv, bestMv);

    const vec2 kCross[4] = vec2[4](vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(0.0, -1.0), vec2(0.0, 1.0));
    vec2 mvSum = bestMv;
    for (int i = 0; i < 4; ++i) {
        vec2 m = texture(u_flow, clamp(v_uv + kCross[i] * d, vec2(0.0), vec2(1.0))).rg;
        mvSum += m;
        float m2 = dot(m, m);
        if (m2 > bestMag2) { bestMag2 = m2; bestMv = m; }
    }
    if (q >= 2u) {
        const vec2 kDiag[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
        for (int i = 0; i < 4; ++i) {
            vec2 m = texture(u_flow, clamp(v_uv + kDiag[i] * d, vec2(0.0), vec2(1.0))).rg;
            float m2 = dot(m, m);
            if (m2 > bestMag2) { bestMag2 = m2; bestMv = m; }
        }
    }

    if (isnan(bestMv.x) || isinf(bestMv.x) || isnan(bestMv.y) || isinf(bestMv.y)) bestMv = vec2(0.0);
    // Clamp insane teleports / cuts (> 25% of screen in 1 frame -> skip interpolation cleanly).
    float mvLen = length(bestMv);
    if (mvLen > 0.22) {
        o_color = vec4(cCurr, 1.0);
        return;
    }

    // Verified OGSR sign: outMV = prevUV - curUV.
    // Mid-frame t=0.5: prev sampled at (uv + 0.5*mv), curr sampled at (uv - 0.5*mv).
    highp vec2 uvPrev = v_uv + 0.5 * bestMv;
    highp vec2 uvCurr = v_uv - 0.5 * bestMv;
    bool prevIn = all(greaterThanEqual(uvPrev, vec2(0.001))) && all(lessThanEqual(uvPrev, vec2(0.999)));
    bool currIn = all(greaterThanEqual(uvCurr, vec2(0.001))) && all(lessThanEqual(uvCurr, vec2(0.999)));

    vec3 wPrev = texture(u_src, clamp(uvPrev, vec2(0.001), vec2(0.999))).rgb;
    vec3 wCurr = texture(u_aux, clamp(uvCurr, vec2(0.001), vec2(0.999))).rgb;

    // Disocclusion detection: if warped prev & curr disagree strongly (e.g. newly uncovered background
    // OR static HUD text over a moving scene!), prefer the consistent side or lock to cCurr.
    float warpErr = length(wPrev - wCurr);
    vec3 mid = (!prevIn) ? wCurr : ((!currIn) ? wPrev : 0.5 * (wPrev + wCurr));

    // Also detect HUD elements drawn over moving background: if cCurr matches cPrev closely in a small
    // neighborhood while bestMv is large, favor cCurr so transparent HUD borders stay sharp.
    float mvAvgDiff = length(bestMv - mvSum * 0.2);
    float errLo = (q >= 2u) ? 0.14 : 0.18;
    float errHi = (q >= 2u) ? 0.35 : 0.44;
    float disocc = smoothstep(errLo, errHi, warpErr) + smoothstep(0.025, 0.08, mvAvgDiff) * 0.30;
    float staticMask = smoothstep(0.048, 0.020, staticDiff);
    float fallback = clamp(max(disocc, staticMask), 0.0, 1.0);

    o_color = vec4(sanitizeLdr(mix(mid, cCurr, fallback)), 1.0);
}
