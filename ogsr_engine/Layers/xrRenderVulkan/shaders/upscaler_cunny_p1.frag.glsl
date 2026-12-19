#version 450
// Magpie CuNNy2 VeryFast Pass 1 (1x8, real pre-trained weights from Blinue/Magpie CuNNy-veryfast-NVL.hlsl)
precision highp int;
precision mediump float;

layout(set = 0, binding = 0) uniform sampler2D u_t0;
layout(location = 0) out vec4 o_out0;
layout(location = 1) out vec4 o_out1;

float L0(ivec2 p, ivec2 maxC, int dx, int dy) {
    vec3 rgb = texelFetch(u_t0, clamp(p + ivec2(dx, dy), ivec2(0), maxC), 0).rgb;
    return dot(vec3(0.299, 0.587, 0.114), rgb);
}

void main() {
    ivec2 maxC = textureSize(u_t0, 0) - ivec2(1);
    ivec2 p    = clamp(ivec2(gl_FragCoord.xy), ivec2(0), maxC);
    float s0_0_0 = L0(p, maxC, -1, -1), s0_0_1 = L0(p, maxC, 0, -1), s0_0_2 = L0(p, maxC, 1, -1);
    float s0_1_0 = L0(p, maxC, -1,  0), s0_1_1 = L0(p, maxC, 0,  0), s0_1_2 = L0(p, maxC, 1,  0);
    float s0_2_0 = L0(p, maxC, -1,  1), s0_2_1 = L0(p, maxC, 0,  1), s0_2_2 = L0(p, maxC, 1,  1);
    vec4 r0 = vec4(0.001026, -0.002981, 0.002268, -0.001057);
    vec4 r1 = vec4(-0.001665, 0.003286, -0.003161, -0.0009035);
    r0 += s0_0_0 * vec4(0.004998, -0.01996, 0.02062, -0.01826);
    r1 += s0_0_0 * vec4(-0.005265, 0.002075, 0.02429, 0.03332);
    r0 += s0_0_1 * vec4(0.02804, 0.04874, 0.03034, 0.007068);
    r1 += s0_0_1 * vec4(0.0243, -0.145, 0.01032, 0.4446);
    r0 += s0_0_2 * vec4(0.01752, -0.04398, -0.01954, 0.01824);
    r1 += s0_0_2 * vec4(-0.02447, 0.03411, -0.03408, -0.08259);
    r0 += s0_1_0 * vec4(0.03185, -0.3662, -0.0187, 0.82);
    r1 += s0_1_0 * vec4(-0.007897, 0.1151, -0.2607, -0.03053);
    r0 += s0_1_1 * vec4(-0.09682, 0.4676, -0.1874, -0.8066);
    r1 += s0_1_1 * vec4(-0.8105, 0.4792, 0.8066, 0.09627);
    r0 += s0_1_2 * vec4(0.4775, -0.08455, 0.08943, -0.02106);
    r1 += s0_1_2 * vec4(0.08912, -0.09258, 0.03846, -0.07281);
    r0 += s0_2_0 * vec4(-0.01763, -0.2789, 0.4132, -0.02679);
    r1 += s0_2_0 * vec4(0.008231, 0.08443, -0.2719, 0.000461);
    r0 += s0_2_1 * vec4(0.003664, 0.2998, -0.06781, 0.02461);
    r1 += s0_2_1 * vec4(0.7667, -0.01057, -0.2979, 0.05408);
    r0 += s0_2_2 * vec4(-0.06392, -0.01812, 0.01094, 0.002662);
    r1 += s0_2_2 * vec4(-0.03848, 0.02277, -0.01486, -0.01206);
    o_out0 = clamp(max(r0, vec4(0.0)), vec4(0.0), vec4(1.0));
    o_out1 = clamp(max(r1, vec4(0.0)), vec4(0.0), vec4(1.0));
}
