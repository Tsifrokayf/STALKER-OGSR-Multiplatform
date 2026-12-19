#version 450

// Magpie Jinc2 — faithful Vulkan 1.3 port of Blinue/Magpie Effects/Jinc.hlsl
// (originally libretro/common-shaders windowed/jinc2.cg: 2-lobe EWA Jinc + anti-ringing).
// Also fixes the upstream row-3 src[2][3] typo -> src[1][3].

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

const float PI = 3.14159265358979323846;

float dist2(vec2 a, vec2 b)
{
    vec2 v = b - a;
    return sqrt(dot(v, v));
}

vec4 resampler(vec4 x, float wa, float wb)
{
    vec4 small = vec4(lessThan(abs(x), vec4(1e-4)));
    vec4 safeX = max(abs(x), vec4(1e-4));
    vec4 val   = sin(safeX * wa) * sin(safeX * wb) / (safeX * safeX);
    return mix(val, vec4(wa * wb), small);
}

void main()
{
    uint quality = (pc.flags >> 5u) & 3u;

    // Magpie defaults: windowSinc = 0.5, sinc = 0.825, ARStrength = 0.5
    float windowSinc = (quality == 0u) ? 0.54 : ((quality >= 3u) ? 0.46 : 0.50);
    float sincParam  = clamp(0.825 + (pc.sharpness - 0.5) * 0.14, 0.72, 0.94);
    float arStrength = (quality >= 2u) ? 0.65 : 0.50;

    vec2 srcSize = vec2(textureSize(u_src, 0));
    vec2 pcPos   = v_uv * srcSize;
    vec2 tc      = floor(pcPos - 0.5) + 0.5;

    const vec2 dx = vec2(1.0, 0.0);
    const vec2 dy = vec2(0.0, 1.0);

    float wa = windowSinc * PI;
    float wb = sincParam  * PI;

    vec4 w0 = resampler(vec4(dist2(pcPos, tc - dx - dy),       dist2(pcPos, tc - dy),       dist2(pcPos, tc + dx - dy),       dist2(pcPos, tc + 2.0 * dx - dy)),       wa, wb);
    vec4 w1 = resampler(vec4(dist2(pcPos, tc - dx),            dist2(pcPos, tc),            dist2(pcPos, tc + dx),            dist2(pcPos, tc + 2.0 * dx)),            wa, wb);
    vec4 w2 = resampler(vec4(dist2(pcPos, tc - dx + dy),       dist2(pcPos, tc + dy),       dist2(pcPos, tc + dx + dy),       dist2(pcPos, tc + 2.0 * dx + dy)),       wa, wb);
    vec4 w3 = resampler(vec4(dist2(pcPos, tc - dx + 2.0 * dy), dist2(pcPos, tc + 2.0 * dy), dist2(pcPos, tc + dx + 2.0 * dy), dist2(pcPos, tc + 2.0 * dx + 2.0 * dy)), wa, wb);

    ivec2 base = ivec2(tc - 0.5) - ivec2(1, 1);
    ivec2 maxC = ivec2(srcSize) - ivec2(1);

    vec3 s[4][4];
    for (int j = 0; j < 4; ++j) {
        int y = clamp(base.y + j, 0, maxC.y);
        for (int i = 0; i < 4; ++i) {
            int x = clamp(base.x + i, 0, maxC.x);
            s[i][j] = texelFetch(u_src, ivec2(x, y), 0).rgb;
        }
    }

    vec3 color = w0.x * s[0][0] + w0.y * s[1][0] + w0.z * s[2][0] + w0.w * s[3][0]
               + w1.x * s[0][1] + w1.y * s[1][1] + w1.z * s[2][1] + w1.w * s[3][1]
               + w2.x * s[0][2] + w2.y * s[1][2] + w2.z * s[2][2] + w2.w * s[3][2]
               + w3.x * s[0][3] + w3.y * s[1][3] + w3.z * s[2][3] + w3.w * s[3][3];

    float wSum = dot(w0 + w1 + w2 + w3, vec4(1.0));
    color *= (abs(wSum) > 1e-5) ? (1.0 / wSum) : 1.0;

    // Anti-ringing clamp against central 2x2 neighborhood
    vec3 minS = min(min(s[1][1], s[2][1]), min(s[1][2], s[2][2]));
    vec3 maxS = max(max(s[1][1], s[2][1]), max(s[1][2], s[2][2]));
    color = mix(color, clamp(color, minS, maxS), arStrength);

    o_color = vec4(clamp(color, 0.0, 1.0), 1.0);
}
