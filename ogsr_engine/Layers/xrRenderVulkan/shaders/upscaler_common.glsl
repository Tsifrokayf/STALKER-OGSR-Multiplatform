// Shared header & Multi-Mode Anti-Aliasing + Temporal helpers for OGSR Android Vulkan Upscaler.
// Push constants (48 bytes) + bindings (set 0):
//   binding 0 = u_src  (primary source color)
//   binding 1 = u_aux  (secondary/history/depth/current color for Temporal SR & FrameGen)
//   binding 2 = u_flow (motion vector / convert / optical flow field)
precision mediump float;

layout(push_constant) uniform UpscalerPush {
    highp vec2 src_inv;     // 1/src_w, 1/src_h
    highp vec2 out_inv;     // 1/out_w, 1/out_h
    float      sharpness;   // 0.0 .. 1.0
    float      vibrance;    // reserved (0.0 in OGSR — tonemap owns CDL grading)
    uint       flags;       // bits 2..4 = aa_mode (0..5), bits 5..6 = quality (0..3), bit 7 = has_mv
    uint       pad;         // bit 0 = history_valid
    highp vec2 jitter_px;   // sub-pixel camera jitter in render pixels [-0.5, +0.5]
    highp vec2 extra;       // x = frameIndex, y = extra tuning param
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(set = 0, binding = 1) uniform sampler2D u_aux;
layout(set = 0, binding = 2) uniform sampler2D u_flow;

layout(location = 0) in  highp vec2 v_uv;
layout(location = 0) out vec4       o_color;

float aaLuma(vec3 rgb) { return dot(rgb, vec3(0.299, 0.587, 0.114)); }

uint upscalerQuality() { return (pc.flags >> 5u) & 3u; }
bool upscalerHasMv()   { return ((pc.flags >> 7u) & 1u) != 0u; }

vec3 sanitizeLdr(vec3 rgb)
{
    bvec3 bad = bvec3(isnan(rgb.x) || isinf(rgb.x),
                      isnan(rgb.y) || isinf(rgb.y),
                      isnan(rgb.z) || isinf(rgb.z));
    rgb = mix(rgb, vec3(0.0), bad);
    return clamp(rgb, 0.0, 1.0);
}

vec3 rgbToYcocg(vec3 c)
{
    float co = c.r - c.b;
    float t  = c.b + co * 0.5;
    float cg = c.g - t;
    float y  = t + cg * 0.5;
    return vec3(y, co, cg);
}

vec3 ycocgToRgb(vec3 c)
{
    float t = c.x - c.z * 0.5;
    float g = c.z + t;
    float b = t - c.y * 0.5;
    float r = b + c.y;
    return vec3(r, g, b);
}

// Variance-box ray clip (AMD FSR 2 / TAAU standard): clips history toward box center without hue shift.
vec3 clipToAABB(vec3 history, vec3 center, vec3 aabbMin, vec3 aabbMax)
{
    vec3 pClip = 0.5 * (aabbMax + aabbMin);
    vec3 eClip = max(0.5 * (aabbMax - aabbMin), vec3(1e-4));
    vec3 vClip = history - pClip;
    vec3 vUnit = vClip / eClip;
    vec3 aUnit = abs(vUnit);
    float maUnit = max(aUnit.x, max(aUnit.y, aUnit.z));
    if (maUnit > 1.0)
        return pClip + vClip / maUnit;
    return history;
}

// 5-tap Catmull-Rom sharpening history sampler (prevents temporal blur during camera motion).
vec3 sampleCatmullRom5(sampler2D tex, highp vec2 uv, highp vec2 invSize)
{
    highp vec2 texSize = 1.0 / invSize;
    highp vec2 pos = uv * texSize;
    highp vec2 tc  = floor(pos - 0.5) + 0.5;
    vec2 f  = pos - tc;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;

    vec2 w0  = f2 - 0.5 * (f3 + f);
    vec2 w1  = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3  = 0.5 * (f3 - f2);
    vec2 w2  = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;

    highp vec2 tc0  = clamp((tc - 1.0) * invSize, vec2(0.0), vec2(1.0));
    highp vec2 tc3  = clamp((tc + 2.0) * invSize, vec2(0.0), vec2(1.0));
    highp vec2 tc12 = clamp((tc + w2 / max(w12, vec2(1e-4))) * invSize, vec2(0.0), vec2(1.0));

    float f0 = w12.x * w0.y;
    float f1 = w0.x  * w12.y;
    float f2w = w12.x * w12.y;
    float f3w = w3.x  * w12.y;
    float f4 = w12.x * w3.y;

    vec3 result = texture(tex, vec2(tc12.x, tc0.y)).rgb  * f0
                + texture(tex, vec2(tc0.x,  tc12.y)).rgb * f1
                + texture(tex, vec2(tc12.x, tc12.y)).rgb * f2w
                + texture(tex, vec2(tc3.x,  tc12.y)).rgb * f3w
                + texture(tex, vec2(tc12.x, tc3.y)).rgb  * f4;
    float wSum = f0 + f1 + f2w + f3w + f4;
    return clamp(result / max(wSum, 1e-4), 0.0, 1.0);
}

vec3 applyAntiAliasing(highp vec2 uv, highp vec2 inv, uint flags, vec3 col, float blend)
{
    uint aa = (flags >> 2u) & 7u;
    if (aa == 0u || aa == 4u) return col;
    if (aa == 1u || aa == 2u) {
        // FXAA 3.11 Console (Fast 2-tap / Ultra 4-tap wide span)
        float lM  = aaLuma(col);
        float lNW = aaLuma(texture(u_src, uv + vec2(-inv.x, -inv.y)).rgb);
        float lNE = aaLuma(texture(u_src, uv + vec2( inv.x, -inv.y)).rgb);
        float lSW = aaLuma(texture(u_src, uv + vec2(-inv.x,  inv.y)).rgb);
        float lSE = aaLuma(texture(u_src, uv + vec2( inv.x,  inv.y)).rgb);
        float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
        float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
        float lRange = lMax - lMin;
        float edgeThresh = (aa == 2u) ? max(0.0312, lMax * 0.125) : max(0.055, lMax * 0.166);
        if (lRange < edgeThresh) return col;
        highp vec2 dir;
        dir.x = -((lNW + lNE) - (lSW + lSE));
        dir.y =  ((lNW + lSW) - (lNE + lSE));
        float dirReduce = max((lNW + lNE + lSW + lSE) * 0.03125, 0.0078125);
        highp float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
        float spanMax = (aa == 2u) ? 8.0 : 4.0;
        dir = clamp(dir * rcpDirMin, vec2(-spanMax), vec2(spanMax)) * inv;
        vec3 rgbA = 0.5 * (texture(u_src, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                           texture(u_src, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
        vec3 aaCol = rgbA;
        if (aa == 2u) {
            vec3 rgbB = 0.5 * rgbA + 0.25 * (texture(u_src, uv + dir * -0.5).rgb +
                                             texture(u_src, uv + dir *  0.5).rgb);
            float lB = aaLuma(rgbB);
            if (lB >= lMin && lB <= lMax) aaCol = rgbB;
        }
        return mix(col, aaCol, blend);
    }
    if (aa == 3u) {
        // SMAA 1x: Morphological cardinal edge detection + +/-3 texel crossing span area blend
        float lM = aaLuma(col);
        vec3 cL = texture(u_src, uv + vec2(-inv.x, 0.0)).rgb;
        vec3 cR = texture(u_src, uv + vec2( inv.x, 0.0)).rgb;
        vec3 cT = texture(u_src, uv + vec2(0.0, -inv.y)).rgb;
        vec3 cB = texture(u_src, uv + vec2(0.0,  inv.y)).rgb;
        float dL = abs(lM - aaLuma(cL));
        float dR = abs(lM - aaLuma(cR));
        float dT = abs(lM - aaLuma(cT));
        float dB = abs(lM - aaLuma(cB));
        float maxD = max(max(dL, dR), max(dT, dB));
        if (maxD < 0.06) return col;
        bool horiz = (max(dT, dB) >= max(dL, dR));
        highp vec2 stepAxis = horiz ? vec2(inv.x, 0.0) : vec2(0.0, inv.y);
        highp vec2 perpOff = horiz ? ((dT >= dB) ? vec2(0.0, -inv.y) : vec2(0.0, inv.y))
                                   : ((dL >= dR) ? vec2(-inv.x, 0.0) : vec2(inv.x, 0.0));
        vec3 perpCol = horiz ? ((dT >= dB) ? cT : cB) : ((dL >= dR) ? cL : cR);
        float negD = 3.0, posD = 3.0;
        for (int k = 1; k <= 3; ++k) {
            float fk = float(k);
            if (negD > 2.5) {
                float e = abs(aaLuma(texture(u_src, uv - stepAxis * fk).rgb) -
                              aaLuma(texture(u_src, uv - stepAxis * fk + perpOff).rgb));
                if (e < 0.05) negD = fk - 0.5;
            }
            if (posD > 2.5) {
                float e = abs(aaLuma(texture(u_src, uv + stepAxis * fk).rgb) -
                              aaLuma(texture(u_src, uv + stepAxis * fk + perpOff).rgb));
                if (e < 0.05) posD = fk - 0.5;
            }
        }
        float span = max(negD + posD, 1.0);
        float area = clamp(0.5 - min(negD, posD) / span, 0.0, 0.5);
        float localRatio = smoothstep(0.06, 0.22, maxD);
        return mix(col, perpCol, area * localRatio * blend);
    }
    // aa == 5u: DLAA / AI-AA (Sobel structure-tensor tangential smoothing + CReLU detail preserve)
    float lNW = aaLuma(texture(u_src, uv + vec2(-inv.x, -inv.y)).rgb);
    float lN  = aaLuma(texture(u_src, uv + vec2(   0.0, -inv.y)).rgb);
    float lNE = aaLuma(texture(u_src, uv + vec2( inv.x, -inv.y)).rgb);
    float lW  = aaLuma(texture(u_src, uv + vec2(-inv.x,    0.0)).rgb);
    float lE  = aaLuma(texture(u_src, uv + vec2( inv.x,    0.0)).rgb);
    float lSW = aaLuma(texture(u_src, uv + vec2(-inv.x,  inv.y)).rgb);
    float lS  = aaLuma(texture(u_src, uv + vec2(   0.0,  inv.y)).rgb);
    float lSE = aaLuma(texture(u_src, uv + vec2( inv.x,  inv.y)).rgb);
    float gx = (lNE + 2.0 * lE + lSE) - (lNW + 2.0 * lW + lSW);
    float gy = (lSW + 2.0 * lS + lSE) - (lNW + 2.0 * lN + lNE);
    float mag = sqrt(gx * gx + gy * gy);
    if (mag < 0.045) return col;
    highp vec2 tang = vec2(-gy, gx) * (1.0 / max(mag, 1e-4)) * inv;
    vec3 t1 = 0.5 * (texture(u_src, uv + tang * 0.65).rgb + texture(u_src, uv - tang * 0.65).rgb);
    vec3 t2 = 0.5 * (texture(u_src, uv + tang * 1.45).rgb + texture(u_src, uv - tang * 1.45).rgb);
    vec3 smoothEdge = col * 0.34 + t1 * 0.42 + t2 * 0.24;
    float lM = aaLuma(col);
    float lap = lM - 0.25 * (lN + lS + lW + lE);
    float detail = clamp(0.28 * max(0.0, lap) - 0.22 * max(0.0, -lap), -0.04, 0.04);
    float w = smoothstep(0.045, 0.35, mag) * blend;
    return clamp(mix(col, smoothEdge + vec3(detail), w), 0.0, 1.0);
}
