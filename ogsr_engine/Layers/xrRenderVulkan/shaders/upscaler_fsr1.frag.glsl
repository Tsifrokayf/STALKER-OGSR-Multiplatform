#version 450
#extension GL_GOOGLE_include_directive : require
// Mode 4: Fused Single-Pass AMD FSR 1.0 (12-tap EASU + inline RCAS + Multi-AA).
#include "upscaler_common.glsl"

float lumaG(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

void easuSet(inout vec2 dir, inout float len, vec2 pp, bool biS, bool biT, bool biU, bool biV,
             float lA, float lB, float lC, float lD, float lE)
{
    float w = 0.0;
    if (biS) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (biT) w = pp.x * (1.0 - pp.y);
    if (biU) w = (1.0 - pp.x) * pp.y;
    if (biV) w = pp.x * pp.y;
    float dc = lD - lC;
    float cb = lC - lB;
    float lenX = max(abs(dc), abs(cb));
    lenX = (lenX > 1e-5) ? (1.0 / lenX) : 0.0;
    float dirX = lD - lB;
    dir.x += dirX * w;
    lenX = clamp(abs(dirX) * lenX, 0.0, 1.0);
    lenX *= lenX;
    len += lenX * w;
    float ec = lE - lC;
    float ca = lC - lA;
    float lenY = max(abs(ec), abs(ca));
    lenY = (lenY > 1e-5) ? (1.0 / lenY) : 0.0;
    float dirY = lE - lA;
    dir.y += dirY * w;
    lenY = clamp(abs(dirY) * lenY, 0.0, 1.0);
    lenY *= lenY;
    len += lenY * w;
}

void easuTap(inout vec3 aC, inout float aW, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c)
{
    vec2 v;
    v.x = (off.x * dir.x) + (off.y * dir.y);
    v.y = (off.x * (-dir.y)) + (off.y * dir.x);
    v *= len;
    float d2 = min(v.x * v.x + v.y * v.y, clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    wB *= wB;
    wA *= wA;
    wB = 1.5625 * wB - 0.5625;
    float w = wB * wA;
    aC += c * w;
    aW += w;
}

void main()
{
    highp vec2 inv = pc.src_inv;
    highp vec2 pp = v_uv / inv - vec2(0.5);
    highp vec2 fp = floor(pp);
    pp -= fp;
    highp vec2 p0 = (fp + vec2(0.5)) * inv;

    vec3 b = texture(u_src, p0 + vec2( 0.0, -1.0) * inv).rgb;
    vec3 c = texture(u_src, p0 + vec2( 1.0, -1.0) * inv).rgb;
    vec3 e = texture(u_src, p0 + vec2(-1.0,  0.0) * inv).rgb;
    vec3 f = texture(u_src, p0 + vec2( 0.0,  0.0) * inv).rgb;
    vec3 g = texture(u_src, p0 + vec2( 1.0,  0.0) * inv).rgb;
    vec3 h = texture(u_src, p0 + vec2( 2.0,  0.0) * inv).rgb;
    vec3 i = texture(u_src, p0 + vec2(-1.0,  1.0) * inv).rgb;
    vec3 j = texture(u_src, p0 + vec2( 0.0,  1.0) * inv).rgb;
    vec3 k = texture(u_src, p0 + vec2( 1.0,  1.0) * inv).rgb;
    vec3 l = texture(u_src, p0 + vec2( 2.0,  1.0) * inv).rgb;
    vec3 n = texture(u_src, p0 + vec2( 0.0,  2.0) * inv).rgb;
    vec3 o = texture(u_src, p0 + vec2( 1.0,  2.0) * inv).rgb;

    vec2 dir = vec2(0.0);
    float len = 0.0;
    easuSet(dir, len, pp, true,  false, false, false, lumaG(b), lumaG(e), lumaG(f), lumaG(g), lumaG(j));
    easuSet(dir, len, pp, false, true,  false, false, lumaG(c), lumaG(f), lumaG(g), lumaG(h), lumaG(k));
    easuSet(dir, len, pp, false, false, true,  false, lumaG(f), lumaG(i), lumaG(j), lumaG(k), lumaG(n));
    easuSet(dir, len, pp, false, false, false, true,  lumaG(g), lumaG(j), lumaG(k), lumaG(l), lumaG(o));

    float dir2 = dir.x * dir.x + dir.y * dir.y;
    if (dir2 < (1.0 / 32768.0)) {
        dir = vec2(1.0, 0.0);
    } else {
        dir *= inversesqrt(dir2);
    }
    len = len * 0.5;
    len *= len;
    float stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 min4 = min(min(f, g), min(j, k));
    vec3 max4 = max(max(f, g), max(j, k));
    vec3 aC = vec3(0.0);
    float aW = 0.0;
    easuTap(aC, aW, vec2( 0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easuTap(aC, aW, vec2( 1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easuTap(aC, aW, vec2(-1.0,  1.0) - pp, dir, len2, lob, clp, i);
    easuTap(aC, aW, vec2( 0.0,  1.0) - pp, dir, len2, lob, clp, j);
    easuTap(aC, aW, vec2( 0.0,  0.0) - pp, dir, len2, lob, clp, f);
    easuTap(aC, aW, vec2(-1.0,  0.0) - pp, dir, len2, lob, clp, e);
    easuTap(aC, aW, vec2( 1.0,  1.0) - pp, dir, len2, lob, clp, k);
    easuTap(aC, aW, vec2( 2.0,  1.0) - pp, dir, len2, lob, clp, l);
    easuTap(aC, aW, vec2( 2.0,  0.0) - pp, dir, len2, lob, clp, h);
    easuTap(aC, aW, vec2( 1.0,  0.0) - pp, dir, len2, lob, clp, g);
    easuTap(aC, aW, vec2( 1.0,  2.0) - pp, dir, len2, lob, clp, o);
    easuTap(aC, aW, vec2( 0.0,  2.0) - pp, dir, len2, lob, clp, n);

    vec3 col = clamp(aC / max(aW, 1e-4), min4, max4);
    uint q = upscalerQuality();
    if (q >= 1u) {
        vec3 avg4 = 0.25 * (f + g + j + k);
        float lCol = lumaG(col);
        float lMin4 = min(min(lumaG(f), lumaG(g)), min(lumaG(j), lumaG(k)));
        float lMax4 = max(max(lumaG(f), lumaG(g)), max(lumaG(j), lumaG(k)));
        float hitMin = min(lMin4, lCol) / max(4.0 * lMax4, 1e-4);
        float hitMax = (1.0 - max(lMax4, lCol)) / max(4.0 * lMin4 - 4.0, -1e-4);
        float qSharp = (q >= 3u) ? 1.15 : ((q >= 2u) ? 1.0 : 0.72);
        float lobe = max(-mix(0.04, 0.20, clamp(pc.sharpness * qSharp, 0.0, 1.0)), min(max(-hitMin, hitMax), 0.0));
        col = clamp(col + (col - avg4) * (-lobe * 4.0), min4 - vec3(0.02), max4 + vec3(0.02));
    }
    uint aa = (pc.flags >> 2u) & 7u;
    float aa_blend = (aa == 2u || aa == 3u || aa == 5u) ? 0.85 : 0.65;
    col = applyAntiAliasing(v_uv, pc.src_inv, pc.flags, col, aa_blend);
    o_color = vec4(sanitizeLdr(col), 1.0);
}
