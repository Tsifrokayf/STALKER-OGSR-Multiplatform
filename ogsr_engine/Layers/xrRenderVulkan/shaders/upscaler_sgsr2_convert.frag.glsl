#version 450
#extension GL_GOOGLE_include_directive : require
// Shared Temporal Convert Pass (Qualcomm SGSR v2 & AMD FSR 2.2/3).
// Runs at render resolution:
//   u_src  = SceneLDR color (render-res)
//   u_aux  = SceneDepth D32_SFLOAT (standard-Z: closer = smaller depth)
//   u_flow = OGSR MotionVec RG16F (prevUV - curUV, jitter-free)
// Outputs R16G16B16A16_SFLOAT:
//   rg = nearest-depth dilated motion vector (prevUV - curUV)
//   b  = reactive mask [0..1] (high-contrast edges / highlights / rapid luma variation)
//   a  = depth discontinuity / silhouette edge mask [0..1]
#include "upscaler_common.glsl"

void main()
{
    highp vec2 d = pc.src_inv;
    uint q = upscalerQuality();

    float dC = texture(u_aux, v_uv).r;
    float minD = dC;
    float maxD = dC;
    highp vec2 bestUv = v_uv;

    // 5-tap cross at Fast quality (q==0), full 3x3 nearest-depth dilation at Balanced..Ultra.
    const vec2 kOffCross[4] = vec2[4](vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(0.0, -1.0), vec2(0.0, 1.0));
    for (int i = 0; i < 4; ++i) {
        highp vec2 suv = clamp(v_uv + kOffCross[i] * d, vec2(0.0), vec2(1.0));
        float sd = texture(u_aux, suv).r;
        if (sd < minD) { minD = sd; bestUv = suv; }
        maxD = max(maxD, sd);
    }
    if (q >= 1u) {
        const vec2 kOffDiag[4] = vec2[4](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0), vec2(1.0, 1.0));
        for (int i = 0; i < 4; ++i) {
            highp vec2 suv = clamp(v_uv + kOffDiag[i] * d, vec2(0.0), vec2(1.0));
            float sd = texture(u_aux, suv).r;
            if (sd < minD) { minD = sd; bestUv = suv; }
            maxD = max(maxD, sd);
        }
    }

    vec2 mv = upscalerHasMv() ? texture(u_flow, bestUv).rg : vec2(0.0);
    if (isnan(mv.x) || isinf(mv.x) || isnan(mv.y) || isinf(mv.y)) mv = vec2(0.0);
    mv = clamp(mv, vec2(-0.5), vec2(0.5));

    // Depth silhouette discontinuity (standard-Z: convert slightly toward linear ratio).
    float depthSpan = abs(maxD - minD) / max(1.0 - minD, 0.015);
    float disocc = clamp(smoothstep(0.08, 0.45, depthSpan), 0.0, 1.0);

    // Reactive mask: bright speculars / fire / foliage high-contrast edges converge faster.
    vec3 cC = texture(u_src, v_uv).rgb;
    float lC = aaLuma(cC);
    float lL = aaLuma(texture(u_src, v_uv + vec2(-d.x, 0.0)).rgb);
    float lR = aaLuma(texture(u_src, v_uv + vec2( d.x, 0.0)).rgb);
    float lT = aaLuma(texture(u_src, v_uv + vec2(0.0, -d.y)).rgb);
    float lB = aaLuma(texture(u_src, v_uv + vec2(0.0,  d.y)).rgb);
    float localGrad = abs(lL - lR) + abs(lT - lB);
    float brightSpike = smoothstep(0.75, 0.98, max(cC.r, max(cC.g, cC.b)));
    float reactive = clamp(localGrad * 0.55 + brightSpike * 0.35, 0.0, 1.0);

    o_color = vec4(mv, reactive, disocc);
}
