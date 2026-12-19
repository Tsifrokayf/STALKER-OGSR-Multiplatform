#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 3: Qualcomm Snapdragon Game Super Resolution v1 (12-tap edge-directed Lanczos2 + Multi-AA).
#include "upscaler_common.glsl"

float fastLanczos2(float x)
{
    float wA = x - 4.0;
    float wB = x * wA - wA;
    wA *= wA;
    return wB * wA;
}

vec2 weightY(float dx, float dy, float c, vec3 data)
{
    float std = data.x;
    vec2 dir = data.yz;
    float x = ((dx * dir.x) + (dy * dir.y));
    float y = ((dx * (-dir.y)) + (dy * dir.x));
    float d = clamp(x * x * std + y * y, 0.0, 4.0);
    float w = fastLanczos2(d);
    return vec2(w * c, w);
}

vec2 edgeDirection(vec4 left, vec4 right)
{
    float RxLz = (right.x + (-left.z));
    float RwLy = (right.w + (-left.y));
    vec2 delta = vec2(RxLz + RwLy, RxLz + (-RwLy));
    float lengthInv = inversesqrt(delta.x * delta.x + 3.075740e-05 + delta.y * delta.y);
    return delta * lengthInv;
}

void main()
{
    highp vec2 inv = pc.src_inv;
    highp vec2 imgCoord = (v_uv / inv) + vec2(-0.5, 0.5);
    highp vec2 imgCoordPixel = floor(imgCoord);
    highp vec2 coord = imgCoordPixel * inv;
    vec2 pl = imgCoord - imgCoordPixel;

    vec4 left = textureGather(u_src, coord, 1);
    float g0 = texture(u_src, coord).g;
    float edgeVote = abs(left.z - left.y) + abs(g0 - left.y) + abs(g0 - left.z);
    vec3 base = texture(u_src, v_uv).rgb;

    uint q = upscalerQuality();
    float edgeThresh = (q == 0u) ? 0.055 : ((q == 1u) ? 0.035 : ((q == 2u) ? 0.025 : 0.015));
    if (edgeVote > edgeThresh) {
        coord.x += inv.x;
        vec4 right = textureGather(u_src, coord + vec2(inv.x, 0.0), 1);
        vec4 upDown;
        upDown.xy = textureGather(u_src, coord + vec2(0.0, -inv.y), 1).wz;
        upDown.zw = textureGather(u_src, coord + vec2(0.0,  inv.y), 1).yx;

        float mean = (left.y + left.z + right.x + right.w) * 0.25;
        left   -= vec4(mean);
        right  -= vec4(mean);
        upDown -= vec4(mean);

        float sum = (abs(left.x) + abs(left.y) + abs(left.z) + abs(left.w)) +
                    (abs(right.x) + abs(right.y) + abs(right.z) + abs(right.w)) +
                    (abs(upDown.x) + abs(upDown.y) + abs(upDown.z) + abs(upDown.w));
        float std = 2.181818 / max(sum, 1e-4);
        vec2 dir = edgeDirection(left, right);
        vec3 data = vec3(clamp(std, 0.5, 2.5), dir);

        vec2 aWY = vec2(0.0);
        aWY += weightY(pl.x,       pl.y + 1.0, upDown.x, data);
        aWY += weightY(pl.x - 1.0, pl.y + 1.0, upDown.y, data);
        aWY += weightY(pl.x - 1.0, pl.y - 2.0, upDown.z, data);
        aWY += weightY(pl.x,       pl.y - 2.0, upDown.w, data);
        aWY += weightY(pl.x + 1.0, pl.y - 1.0, left.x,   data);
        aWY += weightY(pl.x,       pl.y - 1.0, left.y,   data);
        aWY += weightY(pl.x,       pl.y,       left.z,   data);
        aWY += weightY(pl.x + 1.0, pl.y,       left.w,   data);
        aWY += weightY(pl.x - 1.0, pl.y - 1.0, right.x,  data);
        aWY += weightY(pl.x - 2.0, pl.y - 1.0, right.y,  data);
        aWY += weightY(pl.x - 2.0, pl.y,       right.z,  data);
        aWY += weightY(pl.x - 1.0, pl.y,       right.w,  data);

        float finalY = aWY.x / max(abs(aWY.y), 1e-4);
        float maxY = max(max(left.y, left.z), max(right.x, right.w));
        float minY = min(min(left.y, left.z), min(right.x, right.w));
        float deltaY = clamp(finalY, minY, maxY);
        float sharp = 0.65 + pc.sharpness * 0.70;
        float curY = base.g - mean;
        float dY = (deltaY - curY) * sharp;
        base = clamp(base + vec3(dY), 0.0, 1.0);
    }
    uint aa = (pc.flags >> 2u) & 7u;
    float aa_blend = (aa == 2u || aa == 3u || aa == 5u) ? 0.85 : 0.65;
    base = applyAntiAliasing(v_uv, pc.src_inv, pc.flags, base, aa_blend);
    o_color = vec4(sanitizeLdr(base), 1.0);
}
