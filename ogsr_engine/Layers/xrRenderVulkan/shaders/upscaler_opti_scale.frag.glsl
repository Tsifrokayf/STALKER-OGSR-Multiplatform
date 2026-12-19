#version 450

// OptiScaler Output Scaling — ported from optiscaler/OptiScaler OS_Common.h:
//   quality == 0 (Fast):     Bicubic Catmull-Rom (Keys A = -0.5, OS_Common.h upsampleCode)
//   quality == 1 (Balanced): Magic Kernel (Costella quadratic B-spline, OS_Common.h downsampleCodeMAGIC)
//   quality == 2 (High):     Kaiser-2 (Cephes Bessel I0 + Sinc, A=2.0, BETA=5.0, OS_Common.h downsampleCodeKaiser2)
//   quality == 3 (Ultra):    Kaiser-2 Sharp (A=2.0, BETA=4.0 + tight anti-ringing clamp)

layout(set = 0, binding = 0) uniform sampler2D u_src;

layout(push_constant) uniform Push {
    vec2  src_inv;
    vec2  out_inv;
    float sharpness;
    float vibrance;
    uint  flags;
    uint  pad;
    vec2  jitter_px;
    vec2  extra;
} pc;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 o_color;

const float PI = 3.1415926535;

float Sinc(float x)
{
    float ax = abs(x) * PI;
    if (ax < 1e-5) return 1.0;
    return sin(ax) / ax;
}

// Modified Bessel function I0 (Cephes polynomial, verbatim from OptiScaler OS_Common.h)
float I0(float x)
{
    float ax = abs(x);
    if (ax < 3.75) {
        float t = x / 3.75;
        float t2 = t * t;
        return 1.0
            + t2 * (3.5156229
            + t2 * (3.0899424
            + t2 * (1.2067492
            + t2 * (0.2659732
            + t2 * (0.0360768
            + t2 * 0.0045813)))));
    } else {
        float t = 3.75 / ax;
        return (exp(ax) / sqrt(ax)) *
            (0.39894228
            + t * (0.01328592
            + t * (0.00225319
            + t * (-0.00157565
            + t * (0.00916281
            + t * (-0.02057706
            + t * (0.02635537
            + t * (-0.01647633
            + t * 0.00392377))))))));
    }
}

float Kaiser2(float x, float beta, float invI0Beta)
{
    float ax = abs(x);
    if (ax >= 2.0) return 0.0;
    float r = ax * 0.5;
    float t = sqrt(clamp(1.0 - r * r, 0.0, 1.0));
    return Sinc(x) * I0(beta * t) * invI0Beta;
}

// Costella's Magic Kernel (verbatim from OptiScaler OS_Common.h downsampleCodeMAGIC)
float MagicKernel(float x)
{
    float ax = abs(x);
    if (ax >= 1.5) return 0.0;
    if (ax < 0.5)  return 0.75 - x * x;
    float t = 1.5 - ax;
    return 0.5 * t * t;
}

// Keys Bicubic / Catmull-Rom (A = -0.5, verbatim from OptiScaler OS_Common.h upsampleCode)
float CatmullRom(float x)
{
    float ax = abs(x);
    if (ax >= 2.0) return 0.0;
    const float A = -0.5;
    if (ax < 1.0) return ax * ax * ((A + 2.0) * ax - (A + 3.0)) + 1.0;
    return A * (ax * (ax * (ax - 5.0) + 8.0) - 4.0);
}

void main()
{
    uint quality = (pc.flags >> 5u) & 3u;
    ivec2 srcSz  = textureSize(u_src, 0);
    vec2  srcPos = v_uv * vec2(srcSz) - 0.5;
    vec2  ip     = floor(srcPos);
    vec2  f      = srcPos - ip;
    ivec2 base   = ivec2(ip) - ivec2(1, 1);
    ivec2 maxC   = srcSz - ivec2(1);

    float wx[4];
    float wy[4];
    float sumWx = 0.0;
    float sumWy = 0.0;

    if (quality == 0u) {
        for (int i = 0; i < 4; ++i) {
            wx[i] = CatmullRom(float(i) - 1.0 - f.x);
            wy[i] = CatmullRom(float(i) - 1.0 - f.y);
            sumWx += wx[i];
            sumWy += wy[i];
        }
    } else if (quality == 1u) {
        for (int i = 0; i < 4; ++i) {
            wx[i] = MagicKernel(float(i) - 1.0 - f.x);
            wy[i] = MagicKernel(float(i) - 1.0 - f.y);
            sumWx += wx[i];
            sumWy += wy[i];
        }
    } else {
        float beta = (quality >= 3u) ? 4.0 : 5.0;
        float invI0Beta = 1.0 / I0(beta);
        for (int i = 0; i < 4; ++i) {
            wx[i] = Kaiser2(float(i) - 1.0 - f.x, beta, invI0Beta);
            wy[i] = Kaiser2(float(i) - 1.0 - f.y, beta, invI0Beta);
            sumWx += wx[i];
            sumWy += wy[i];
        }
    }

    float invWx = (abs(sumWx) > 1e-5) ? (1.0 / sumWx) : 1.0;
    float invWy = (abs(sumWy) > 1e-5) ? (1.0 / sumWy) : 1.0;
    for (int i = 0; i < 4; ++i) {
        wx[i] *= invWx;
        wy[i] *= invWy;
    }

    vec3 acc = vec3(0.0);
    vec3 mn  = vec3( 1e9);
    vec3 mx  = vec3(-1e9);

    for (int j = 0; j < 4; ++j) {
        int y = clamp(base.y + j, 0, maxC.y);
        float wyj = wy[j];
        for (int i = 0; i < 4; ++i) {
            int x = clamp(base.x + i, 0, maxC.x);
            vec3 c = texelFetch(u_src, ivec2(x, y), 0).rgb;
            acc += c * (wx[i] * wyj);
            if (i >= 1 && i <= 2 && j >= 1 && j <= 2) {
                mn = min(mn, c);
                mx = max(mx, c);
            }
        }
    }

    // Anti-ringing clamp against inner 2x2 neighborhood (OptiScaler OS_Common.h)
    float ar = (quality == 1u) ? 0.0 : ((quality >= 3u) ? 0.85 : 0.70);
    vec3 res = mix(acc, clamp(acc, mn, mx), ar);
    o_color = vec4(clamp(res, 0.0, 1.0), 1.0);
}
