#version 450

// Magpie AdaptiveSharpen — faithful Vulkan 1.3 port of Blinue/Magpie Effects/AdaptiveSharpen.hlsl
// (Bacondither's Adaptive Sharpen 2015-05-15: 25-tap partial Laplacian + cocktail sort + tanh overshoot limit).
// Usable standalone at native resolution OR as universal post-sharpening on top of ANY upscaler!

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

const float D_overshoot   = 0.016;
const float D_comp_ratio  = 0.250;
const float L_overshoot   = 0.004;
const float L_comp_ratio  = 0.167;
const float max_scale_lim = 10.0;

float CtG(vec3 rgb)
{
    vec3 c2 = rgb * rgb;
    return sqrt((1.0 / 3.0) * (c2.r + c2.g + c2.b));
}

vec4 fetchSample(ivec2 p, ivec2 maxC)
{
    vec3 rgb = texelFetch(u_src, clamp(p, ivec2(0), maxC), 0).rgb;
    return vec4(rgb, CtG(rgb));
}

void main()
{
    float curveHeight = clamp(pc.sharpness * 1.6, 0.0, 2.0);
    ivec2 sz   = textureSize(u_src, 0);
    ivec2 maxC = sz - ivec2(1);
    ivec2 gxy  = clamp(ivec2(gl_FragCoord.xy), ivec2(0), maxC);

    if (curveHeight < 0.005) {
        o_color = vec4(texelFetch(u_src, gxy, 0).rgb, 1.0);
        return;
    }

    float curveslope = curveHeight * 1.5;

    // 25-tap Bacondither diamond stencil:
    // [                c22               ]
    // [           c24, c9,  c23          ]
    // [      c21, c1,  c2,  c3, c18      ]
    // [ c19, c10, c4,  c0,  c5, c11, c16 ]
    // [      c20, c6,  c7,  c8, c17      ]
    // [           c15, c12, c14          ]
    // [                c13               ]
    vec4 c0  = fetchSample(gxy,                 maxC);
    vec4 c1  = fetchSample(gxy + ivec2(-1, -1), maxC);
    vec4 c2  = fetchSample(gxy + ivec2( 0, -1), maxC);
    vec4 c3  = fetchSample(gxy + ivec2( 1, -1), maxC);
    vec4 c4  = fetchSample(gxy + ivec2(-1,  0), maxC);
    vec4 c5  = fetchSample(gxy + ivec2( 1,  0), maxC);
    vec4 c6  = fetchSample(gxy + ivec2(-1,  1), maxC);
    vec4 c7  = fetchSample(gxy + ivec2( 0,  1), maxC);
    vec4 c8  = fetchSample(gxy + ivec2( 1,  1), maxC);

    vec4 c9  = fetchSample(gxy + ivec2( 0, -2), maxC);
    vec4 c10 = fetchSample(gxy + ivec2(-2,  0), maxC);
    vec4 c11 = fetchSample(gxy + ivec2( 2,  0), maxC);
    vec4 c12 = fetchSample(gxy + ivec2( 0,  2), maxC);

    vec4 c13 = fetchSample(gxy + ivec2( 0,  3), maxC);
    vec4 c14 = fetchSample(gxy + ivec2( 1,  2), maxC);
    vec4 c15 = fetchSample(gxy + ivec2(-1,  2), maxC);
    vec4 c16 = fetchSample(gxy + ivec2( 3,  0), maxC);
    vec4 c17 = fetchSample(gxy + ivec2( 2,  1), maxC);
    vec4 c18 = fetchSample(gxy + ivec2( 2, -1), maxC);
    vec4 c19 = fetchSample(gxy + ivec2(-3,  0), maxC);
    vec4 c20 = fetchSample(gxy + ivec2(-2,  1), maxC);
    vec4 c21 = fetchSample(gxy + ivec2(-2, -1), maxC);
    vec4 c22 = fetchSample(gxy + ivec2( 0, -3), maxC);
    vec4 c23 = fetchSample(gxy + ivec2( 1, -2), maxC);
    vec4 c24 = fetchSample(gxy + ivec2(-1, -2), maxC);

    // 3x3 Gaussian blur
    vec3 blur = (2.0 * (c2.rgb + c4.rgb + c5.rgb + c7.rgb)
              + (c1.rgb + c3.rgb + c6.rgb + c8.rgb)
              + 4.0 * c0.rgb) * (1.0 / 16.0);
    float blur_Y = (blur.r + blur.g + blur.b) * (1.0 / 3.0);

    // Edge detection
    float edge = length(
          abs(blur - c0.rgb) + abs(blur - c1.rgb) + abs(blur - c2.rgb) + abs(blur - c3.rgb)
        + abs(blur - c4.rgb) + abs(blur - c5.rgb) + abs(blur - c6.rgb) + abs(blur - c7.rgb)
        + abs(blur - c8.rgb)
        + 0.25 * (abs(blur - c9.rgb) + abs(blur - c10.rgb) + abs(blur - c11.rgb) + abs(blur - c12.rgb))
    ) * (1.0 / 3.0);

    // Edge contrast compression
    edge *= min(0.8 + 2.7 * exp2(-7.4 * blur_Y), 3.2);
    float safeEdge = max(edge, 1e-6);

    float c0_Y = c0.w;
    float kernel[25] = float[25](
        c0_Y, c1.w, c2.w, c3.w, c4.w, c5.w, c6.w, c7.w, c8.w,
        c9.w, c10.w, c11.w, c12.w, c13.w, c14.w, c15.w, c16.w,
        c17.w, c18.w, c19.w, c20.w, c21.w, c22.w, c23.w, c24.w
    );

    // Partial Laplacian outer pixel weighting (NaN-safe division)
    float mdiff_c0 = 0.03 + 4.0 * (abs(kernel[0] - kernel[2]) + abs(kernel[0] - kernel[4])
        + abs(kernel[0] - kernel[5]) + abs(kernel[0] - kernel[7])
        + 0.25 * (abs(kernel[0] - kernel[1]) + abs(kernel[0] - kernel[3])
            + abs(kernel[0] - kernel[6]) + abs(kernel[0] - kernel[8])));

    float mdiff_c9 = max(abs(kernel[9] - kernel[2]) + abs(kernel[9] - kernel[24])
        + abs(kernel[9] - kernel[23]) + abs(kernel[9] - kernel[22])
        + 0.5 * (abs(kernel[9] - kernel[1]) + abs(kernel[9] - kernel[3])), 1e-6);

    float mdiff_c10 = max(abs(kernel[10] - kernel[20]) + abs(kernel[10] - kernel[19])
        + abs(kernel[10] - kernel[21]) + abs(kernel[10] - kernel[4])
        + 0.5 * (abs(kernel[10] - kernel[1]) + abs(kernel[10] - kernel[6])), 1e-6);

    float mdiff_c11 = max(abs(kernel[11] - kernel[17]) + abs(kernel[11] - kernel[5])
        + abs(kernel[11] - kernel[18]) + abs(kernel[11] - kernel[16])
        + 0.5 * (abs(kernel[11] - kernel[3]) + abs(kernel[11] - kernel[8])), 1e-6);

    float mdiff_c12 = max(abs(kernel[12] - kernel[13]) + abs(kernel[12] - kernel[15])
        + abs(kernel[12] - kernel[7]) + abs(kernel[12] - kernel[14])
        + 0.5 * (abs(kernel[12] - kernel[6]) + abs(kernel[12] - kernel[8])), 1e-6);

    vec4 weights = vec4(
        min(mdiff_c0 / mdiff_c9,  2.0),
        min(mdiff_c0 / mdiff_c10, 2.0),
        min(mdiff_c0 / mdiff_c11, 2.0),
        min(mdiff_c0 / mdiff_c12, 2.0)
    );

    float neg_laplace = (0.25 * (kernel[2] + kernel[4] + kernel[5] + kernel[7])
        + (kernel[1] + kernel[3] + kernel[6] + kernel[8])
        + (kernel[9] * weights.x + kernel[10] * weights.y
         + kernel[11] * weights.z + kernel[12] * weights.w))
        / (5.0 + weights.x + weights.y + weights.z + weights.w);

    float sharpen_val = 0.01
        + (curveHeight / (curveslope * pow(safeEdge, 3.5) + 0.5))
        - (curveHeight / (8192.0 * pow(safeEdge * 2.2, 4.5) + 0.5));

    float sharpdiff = (c0_Y - neg_laplace) * (sharpen_val * 0.8);

    // Partial cocktail sort (finds 2 smallest & 2 largest in 25-tap stencil without branching)
    for (int k = 0; k < 2; ++k) {
        for (int i1 = 1 + k; i1 < 25 - k; ++i1) {
            float t = kernel[i1 - 1];
            kernel[i1 - 1] = min(t, kernel[i1]);
            kernel[i1]     = max(t, kernel[i1]);
        }
        for (int i2 = 23 - k; i2 > k; --i2) {
            float t = kernel[i2 - 1];
            kernel[i2 - 1] = min(t, kernel[i2]);
            kernel[i2]     = max(t, kernel[i2]);
        }
    }

    float nmax = max(0.5 * (kernel[23] + kernel[24]), c0_Y);
    float nmin = min(0.5 * (kernel[0]  + kernel[1]),  c0_Y);

    float nmax_scale = max(1.0 / ((nmax - c0_Y) + L_overshoot), max_scale_lim);
    float nmin_scale = max(1.0 / ((c0_Y - nmin) + D_overshoot), max_scale_lim);

    float posDiff = max(sharpdiff, 0.0);
    float negDiff = min(sharpdiff, 0.0);
    sharpdiff = mix(tanh(posDiff * nmax_scale) / nmax_scale, posDiff, L_comp_ratio)
              + mix(tanh(negDiff * nmin_scale) / nmin_scale, negDiff, D_comp_ratio);

    o_color = vec4(clamp(c0.rgb + sharpdiff, 0.0, 1.0), 1.0);
}
