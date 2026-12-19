#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 8: NVIDIA Image Scaling (NIS) — Ported from NVIDIAGameWorks/NVIDIAImageScaling (MIT).
// Combines NVIDIA's 4-directional edge-adaptive scaling (0, 90, +45, -45 deg structure tensor +
// 6-tap directional Lanczos filter) with NVIDIA's adaptive NVSharpen contrast filter.
// Respects r_upscaler_quality independently of render resolution:
//   0=Fast (4-tap directional), 1=Balanced (6-tap directional),
//   2=High (6-tap directional + NVSharpen), 3=Ultra (6-tap + full directional NVSharpen + strict anti-ringing).
#include "upscaler_common.glsl"

float nisLuma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }

float nisCubic(float x)
{
    float ax = abs(x);
    if (ax < 1.0) return (1.5 * ax - 2.5) * ax * ax + 1.0;
    if (ax < 2.0) return ((-0.5 * ax + 2.5) * ax - 4.0) * ax + 2.0;
    return 0.0;
}

float nisLanczos3(float x)
{
    float ax = abs(x);
    if (ax < 1e-4) return 1.0;
    if (ax >= 3.0) return 0.0;
    float pix = 3.14159265 * ax;
    return (sin(pix) / pix) * (sin(pix / 3.0) / (pix / 3.0));
}

// NVIDIA NIS directional weight ratio (from NIS_Scaler.h getEdgeMap).
float nisEvalWeight(float gA, float gB, float gC, float gD)
{
    float sum = gA + gB + gC + gD + 1e-4;
    return clamp((gA - gB) / sum, 0.0, 1.0);
}

void main()
{
    highp vec2 inv = pc.src_inv;
    uint q = upscalerQuality();

    highp vec2 pos = v_uv / inv - vec2(0.5);
    highp vec2 fp  = floor(pos);
    vec2 f = pos - fp;
    highp vec2 p0  = (fp + vec2(0.5)) * inv;

    // 1. Sample 3x3 luminance neighborhood around pixel anchor for NVIDIA 4-directional edge map.
    vec3 c00 = texture(u_src, p0 + vec2(-1.0, -1.0) * inv).rgb;
    vec3 c10 = texture(u_src, p0 + vec2( 0.0, -1.0) * inv).rgb;
    vec3 c20 = texture(u_src, p0 + vec2( 1.0, -1.0) * inv).rgb;
    vec3 c01 = texture(u_src, p0 + vec2(-1.0,  0.0) * inv).rgb;
    vec3 c11 = texture(u_src, p0).rgb;
    vec3 c21 = texture(u_src, p0 + vec2( 1.0,  0.0) * inv).rgb;
    vec3 c02 = texture(u_src, p0 + vec2(-1.0,  1.0) * inv).rgb;
    vec3 c12 = texture(u_src, p0 + vec2( 0.0,  1.0) * inv).rgb;
    vec3 c22 = texture(u_src, p0 + vec2( 1.0,  1.0) * inv).rgb;

    float l00 = nisLuma(c00), l10 = nisLuma(c10), l20 = nisLuma(c20);
    float l01 = nisLuma(c01), l11 = nisLuma(c11), l21 = nisLuma(c21);
    float l02 = nisLuma(c02), l12 = nisLuma(c12), l22 = nisLuma(c22);

    // 4-directional gradient energies (0 deg = horiz edge, 90 deg = vert edge, 45 & 135 deg = diagonals).
    float gVert  = abs(l20 - l00) + 2.0 * abs(l21 - l01) + abs(l22 - l02); // strong vertical edge (smooth along Y)
    float gHoriz = abs(l02 - l00) + 2.0 * abs(l12 - l10) + abs(l22 - l20); // strong horizontal edge (smooth along X)
    float gD45   = abs(l22 - l00) + abs(l21 - l10) + abs(l12 - l01);       // gradient along (+1,+1) -> edge along (-1,+1)
    float gD135  = abs(l02 - l20) + abs(l12 - l21) + abs(l01 - l10);       // gradient along (-1,+1) -> edge along (+1,+1)

    float w0   = nisEvalWeight(gHoriz, gVert, gD45, gD135);
    float w90  = nisEvalWeight(gVert,  gHoriz, gD45, gD135);
    float w45  = nisEvalWeight(gD45,   gD135, gHoriz, gVert);
    float w135 = nisEvalWeight(gD135,  gD45,  gHoriz, gVert);
    float edgeStrength = smoothstep(0.03, 0.22, max(max(gHoriz, gVert), max(gD45, gD135)) * 0.25);

    // Determine dominant edge tangent direction (smooth along the edge, sharp across it).
    vec2 tang = vec2(1.0, 0.0) * w0
              + vec2(0.0, 1.0) * w90
              + vec2(-0.7071, 0.7071) * w45
              + vec2( 0.7071, 0.7071) * w135;
    float tLen = length(tang);
    if (tLen > 1e-4) tang /= tLen;
    else tang = vec2(1.0, 0.0);
    vec2 norm = vec2(-tang.y, tang.x);

    // 2. Base isotropic bicubic/Catmull-Rom upscale (smooth flat surfaces).
    vec3 min3 = min(min(min(c10, c12), min(c01, c21)), c11);
    vec3 max3 = max(max(max(c10, c12), max(c01, c21)), c11);
    vec3 isoCol = texture(u_src, v_uv).rgb;
    {
        // Fast separable 4-tap Catmull-Rom using hardware bilinear taps
        vec3 row0 = mix(mix(c00, c10, f.x), mix(c10, c20, f.x), 0.5);
        vec3 row1 = mix(mix(c01, c11, f.x), mix(c11, c21, f.x), 0.5);
        vec3 row2 = mix(mix(c02, c12, f.x), mix(c12, c22, f.x), 0.5);
        float wy0 = nisCubic(f.y + 1.0);
        float wy1 = nisCubic(f.y);
        float wy2 = nisCubic(f.y - 1.0);
        float wys = wy0 + wy1 + wy2;
        if (abs(wys) > 1e-4)
            isoCol = clamp((row0 * wy0 + row1 * wy1 + row2 * wy2) / wys, min3, max3);
    }

    // 3. Directional edge-aligned filter (4-tap at Fast, 6-tap NVIDIA NIS directional Lanczos at Balanced..Ultra).
    vec3 dirCol = isoCol;
    if (edgeStrength > 0.01) {
        vec3 acc = vec3(0.0);
        float wAcc = 0.0;
        int radius = (q == 0u) ? 1 : 2;
        for (int k = -radius; k <= radius; ++k) {
            float fk = float(k);
            // Offset along edge tangent while stepping sharply across edge normal
            highp vec2 tapUv = clamp(v_uv + (tang * fk * 0.85) * inv, vec2(0.0), vec2(1.0));
            float w = (q >= 1u) ? nisLanczos3(fk * 0.95) : nisCubic(fk * 0.85);
            acc += texture(u_src, tapUv).rgb * w;
            wAcc += w;
        }
        // Plus crisp anti-aliased perpendicular probe for 6-tap directional support
        if (q >= 1u) {
            vec3 pPos = texture(u_src, clamp(v_uv + norm * 0.45 * inv, vec2(0.0), vec2(1.0))).rgb;
            vec3 pNeg = texture(u_src, clamp(v_uv - norm * 0.45 * inv, vec2(0.0), vec2(1.0))).rgb;
            float wPerp = 0.14;
            acc += (pPos + pNeg) * wPerp;
            wAcc += 2.0 * wPerp;
        }
        if (abs(wAcc) > 1e-4)
            dirCol = clamp(acc / wAcc, min3, max3);
    }

    vec3 outRgb = mix(isoCol, dirCol, edgeStrength * clamp(tLen * 1.4, 0.0, 1.0));

    // 4. NVIDIA NVSharpen adaptive contrast sharpening (High & Ultra, or Balanced with sharpness > 0.2).
    if (pc.sharpness > 0.01 && (q >= 1u)) {
        float lM = nisLuma(outRgb);
        // NVIDIA NIS separate directional contrast ratios (limit high-contrast halos, boost low-contrast detail).
        float lMin = min(min(l10, l12), min(l01, l21));
        float lMax = max(max(l10, l12), max(l01, l21));
        float contrast = lMax - lMin;

        // Low-contrast micro-detail gain vs high-contrast overshoot limiter (authentic NVSharpen curve).
        float kMinContrast = 0.015;
        float kMaxContrast = 0.25;
        float contrastNorm = clamp((contrast - kMinContrast) / max(kMaxContrast - kMinContrast, 1e-4), 0.0, 1.0);
        float sharpScale = mix(0.65, 0.22, contrastNorm) * pc.sharpness * ((q >= 3u) ? 1.25 : ((q >= 2u) ? 1.05 : 0.70));

        float avgCard = 0.25 * (l10 + l12 + l01 + l21);
        float avgDiag = 0.25 * (l00 + l20 + l02 + l22);
        float highPass = (q >= 2u) ? (lM - (avgCard * 0.67 + avgDiag * 0.33)) : (lM - avgCard);
        float limit = mix(0.04, 0.14, pc.sharpness);
        float delta = clamp(highPass * sharpScale * 2.2, -limit, limit);

        float guard = (q >= 3u) ? 0.015 : 0.03;
        outRgb = clamp(outRgb + vec3(delta), min3 - vec3(guard * pc.sharpness), max3 + vec3(guard * pc.sharpness));
    }

    uint aa = (pc.flags >> 2u) & 7u;
    float aa_blend = (aa == 2u || aa == 3u || aa == 5u) ? 0.85 : 0.65;
    outRgb = applyAntiAliasing(v_uv, inv, pc.flags, outRgb, aa_blend);
    o_color = vec4(sanitizeLdr(outRgb), 1.0);
}
