#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 7: AMD FidelityFX FSR 2.2 / 3 Temporal Super Resolution (Accumulate Pass).
// Ported from AMD FidelityFX FSR 2/3 temporal reconstruction concepts:
//   - Jitter-aware Lanczos-2 input reconstruction
//   - 5-tap Catmull-Rom history reprojection via nearest-depth dilated motion vectors
//   - YCoCg statistical variance-box ray-clipping (clipToAABB) + reactive/disocclusion gating
//   - Paired with AMD RCAS sharpening pass in vk_upscaler.cpp when quality >= Balanced
//   u_src  = current render-res LDR scene (jittered)
//   u_aux  = previous display-res FSR 2 history output
//   u_flow = render-res Convert buffer (rg = dilatedMV prevUV-curUV, b = reactive, a = depthDisocc)
#include "upscaler_common.glsl"

float fastLanczos2(float d2)
{
    // Exact AMD/QCOM polynomial Lanczos-2 approximation on squared distance d2 in [0, 4] (zero sin() calls!).
    float x = min(d2, 4.0);
    float wA = x - 4.0;
    float wB = x * wA - wA;
    return wB * wA * wA;
}

void main()
{
    highp vec2 srcInv = pc.src_inv;
    highp vec2 outInv = pc.out_inv;
    uint q = upscalerQuality();
    bool histValid = (pc.pad & 1u) != 0u;

    vec4 conv = texture(u_flow, v_uv);
    vec2 mv = conv.rg;
    float reactive = conv.b;
    float disocc = conv.a;

    // 1. Sub-pixel jitter-aware Lanczos-2 accumulation of current low-res frame.
    highp vec2 srcSize = 1.0 / srcInv;
    highp vec2 unjitPos = v_uv * srcSize - pc.jitter_px;
    highp vec2 basePx = floor(unjitPos - 0.5) + 0.5;
    vec2 frac = unjitPos - basePx;

    vec3 acc = vec3(0.0);
    float wSum = 0.0;
    vec3 minRgb = vec3( 1e9);
    vec3 maxRgb = vec3(-1e9);
    vec3 m1 = vec3(0.0);
    vec3 m2 = vec3(0.0);
    float nTaps = 0.0;

    // Fast..High (q<=2): fast 5-tap cross Lanczos-2; Ultra (q==3): full 9-tap 3x3 Lanczos-2.
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            if (q <= 2u && abs(x) + abs(y) == 2) continue;
            highp vec2 sUv = clamp((basePx + vec2(float(x), float(y))) * srcInv, vec2(0.0), vec2(1.0));
            vec3 c = texture(u_src, sUv).rgb;
            vec3 ycc = rgbToYcocg(c);
            m1 += ycc;
            m2 += ycc * ycc;
            minRgb = min(minRgb, c);
            maxRgb = max(maxRgb, c);
            nTaps += 1.0;

            vec2 d = vec2(float(x), float(y)) - frac;
            float w = max(fastLanczos2(dot(d, d)), 0.0);
            acc += c * w;
            wSum += w;
        }
    }

    // Deringing clamp prevents Lanczos-2 negative-lobe halos on bright edges.
    vec3 curCol = (abs(wSum) > 1e-4) ? clamp(acc / wSum, minRgb, maxRgb) : texture(u_src, v_uv).rgb;
    vec3 curYcc = rgbToYcocg(curCol);

    // 2. Reproject previous display-res history (prevUV = v_uv + mv).
    highp vec2 prevUv = v_uv + mv;
    bool inBounds = all(greaterThanEqual(prevUv, vec2(0.001))) && all(lessThanEqual(prevUv, vec2(0.999)));

    vec3 outRgb = curCol;
    if (histValid && inBounds) {
        vec3 histRgb = (q >= 1u) ? sampleCatmullRom5(u_aux, prevUv, outInv)
                                 : texture(u_aux, prevUv).rgb;
        vec3 histYcc = rgbToYcocg(histRgb);

        vec3 mean = m1 / max(nTaps, 1.0);
        vec3 sigma = sqrt(max(m2 / max(nTaps, 1.0) - mean * mean, vec3(0.0)));

        // FSR 2/3-style disocclusion + reactive clipping box.
        float mvPx = length(mv / outInv);
        float gamma = (q >= 3u) ? 1.30 : ((q >= 2u) ? 1.15 : 1.00);
        gamma *= mix(1.0, 0.55, clamp(reactive * 0.6 + disocc * 0.7 + mvPx * 0.025, 0.0, 1.0));
        vec3 aabbMin = min(curYcc, mean - sigma * gamma);
        vec3 aabbMax = max(curYcc, mean + sigma * gamma);

        vec3 clippedHist = clipToAABB(histYcc, curYcc, aabbMin, aabbMax);

        // Lock factor inversely proportional to upscaling ratio^2 (more samples needed at lower scale).
        float scaleRatio = clamp(outInv.x / max(srcInv.x, 1e-5), 0.5, 1.0);
        float baseAlpha = clamp(0.08 + 0.10 * scaleRatio, 0.09, 0.19);
        float lumaDiff = abs(curYcc.x - histYcc.x) / max(max(curYcc.x, histYcc.x), 0.12);
        float alpha = clamp(baseAlpha + mvPx * 0.014 + disocc * 0.50 + reactive * 0.35 + lumaDiff * 0.15, 0.07, 0.94);

        outRgb = ycocgToRgb(mix(clippedHist, curYcc, alpha));
    }

    // At Fast (q==0) RCAS pass is skipped, so apply subtle inline sharpening here.
    if (q == 0u && pc.sharpness > 0.01) {
        vec3 meanRgb = ycocgToRgb(m1 / max(nTaps, 1.0));
        outRgb = clamp(outRgb + (outRgb - meanRgb) * (pc.sharpness * 0.35), minRgb, maxRgb);
    }

    o_color = vec4(sanitizeLdr(outRgb), 1.0);
}
