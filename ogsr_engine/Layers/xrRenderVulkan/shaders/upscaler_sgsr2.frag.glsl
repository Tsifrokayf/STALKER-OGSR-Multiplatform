#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 6: Qualcomm Snapdragon Game Super Resolution v2 (SGSR v2 — Temporal Upscaler).
// Adapted from SnapdragonGameStudios/snapdragon-gsr (2-pass Convert + Temporal Lanczos Upscale).
//   u_src  = current render-res LDR scene (jittered)
//   u_aux  = previous display-res SGSR v2 history output
//   u_flow = render-res Convert buffer (rg = dilatedMV prevUV-curUV, b = reactive, a = depthDisocc)
#include "upscaler_common.glsl"

float sgsr2Lanczos(float d2)
{
    // Fast SGSR v2 Lanczos-2 polynomial approximation on squared distance d2 in [0, 4].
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

    // 1. Sample render-res convert buffer (nearest-depth dilated MV + reactive + disocclusion).
    vec4 conv = texture(u_flow, v_uv);
    vec2 mv = conv.rg;
    float reactive = conv.b;
    float disocc = conv.a;

    // 2. Unjittered Lanczos-2 spatial reconstruction of the current frame + YCoCg moments.
    highp vec2 srcSize = 1.0 / srcInv;
    highp vec2 basePos = v_uv * srcSize - pc.jitter_px;
    highp vec2 centerPx = floor(basePos - 0.5) + 0.5;
    vec2 subOff = basePos - centerPx; // in [-0.5, +1.5)

    vec3 accCol = vec3(0.0);
    float accW = 0.0;
    vec3 m1 = vec3(0.0);
    vec3 m2 = vec3(0.0);
    vec3 minYcc = vec3( 1e9);
    vec3 maxYcc = vec3(-1e9);
    float tapCount = 0.0;

    // Fast..High (q<=2): fast 5-tap cross Lanczos-2; Ultra (q==3): full 9-tap 3x3 Lanczos-2.
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            if (q <= 2u && abs(x) + abs(y) == 2) continue;
            highp vec2 sUv = clamp((centerPx + vec2(float(x), float(y))) * srcInv, vec2(0.0), vec2(1.0));
            vec3 c = texture(u_src, sUv).rgb;
            vec3 ycc = rgbToYcocg(c);
            m1 += ycc;
            m2 += ycc * ycc;
            minYcc = min(minYcc, ycc);
            maxYcc = max(maxYcc, ycc);
            tapCount += 1.0;

            vec2 delta = vec2(float(x), float(y)) - subOff;
            float d2 = dot(delta, delta);
            // Slightly tighter kernel at Ultra for crisp sub-pixel lock
            float scale = (q >= 3u) ? 1.12 : 1.0;
            float w = max(sgsr2Lanczos(d2 * scale), 0.0);
            accCol += c * w;
            accW += w;
        }
    }

    vec3 curCol = (accW > 1e-4) ? clamp(accCol / accW, 0.0, 1.0) : texture(u_src, v_uv).rgb;
    vec3 curYcc = rgbToYcocg(curCol);

    // 3. Reproject previous display-res history using dilated MV (prevUV = v_uv + mv).
    highp vec2 prevUv = v_uv + mv;
    bool inBounds = all(greaterThanEqual(prevUv, vec2(0.001))) && all(lessThanEqual(prevUv, vec2(0.999)));

    vec3 outRgb = curCol;
    if (histValid && inBounds) {
        // Bilinear at Fast/Balanced, sharpening 5-tap Catmull-Rom at High/Ultra.
        vec3 histRgb = (q >= 2u) ? sampleCatmullRom5(u_aux, prevUv, outInv)
                                 : texture(u_aux, prevUv).rgb;
        vec3 histYcc = rgbToYcocg(histRgb);

        // Variance-guided YCoCg clipping (SGSR v2 anti-ghosting).
        vec3 mean = m1 / max(tapCount, 1.0);
        vec3 sigma = sqrt(max(m2 / max(tapCount, 1.0) - mean * mean, vec3(0.0)));
        float mvPx = length(mv / outInv);
        float gamma = (q >= 3u) ? 1.25 : ((q >= 2u) ? 1.15 : 1.05);
        gamma *= mix(1.0, 0.65, clamp(mvPx * 0.035 + reactive * 0.45 + disocc * 0.55, 0.0, 1.0));
        vec3 boxMin = max(minYcc, mean - sigma * gamma);
        vec3 boxMax = min(maxYcc, mean + sigma * gamma);
        boxMin = min(boxMin, curYcc);
        boxMax = max(boxMax, curYcc);

        vec3 clippedHist = clipToAABB(histYcc, mean, boxMin, boxMax);

        // Adaptive temporal convergence factor: tighter lock when still, fast update on motion/disocclusion.
        float subDist = length(subOff - vec2(0.5));
        float sampleWeight = clamp(1.0 - subDist * 0.6, 0.25, 1.0);
        float baseAlpha = (q >= 2u) ? 0.11 : 0.16;
        float motionBoost = clamp(mvPx * 0.015, 0.0, 0.35);
        float alpha = clamp(baseAlpha * sampleWeight + motionBoost + disocc * 0.45 + reactive * 0.28, 0.08, 0.92);

        outRgb = ycocgToRgb(mix(clippedHist, curYcc, alpha));
    }

    // 4. Optional inline SGSR detail sharpening (stronger at High/Ultra, respects r_upscaler_sharp).
    if (pc.sharpness > 0.01) {
        vec3 meanRgb = ycocgToRgb(m1 / max(tapCount, 1.0));
        float sharpGain = pc.sharpness * ((q >= 2u) ? 0.55 : 0.35);
        vec3 detail = (outRgb - meanRgb) * sharpGain;
        float maxDetail = 0.08 + pc.sharpness * 0.08;
        outRgb = clamp(outRgb + clamp(detail, vec3(-maxDetail), vec3(maxDetail)), 0.0, 1.0);
    }

    outRgb = applyAntiAliasing(v_uv, srcInv, pc.flags, outRgb, 0.55);
    o_color = vec4(sanitizeLdr(outRgb), 1.0);
}
