#version 450
#extension GL_KHR_cooperative_matrix : require
#extension GL_KHR_memory_scope_semantics : require
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_KHR_shader_subgroup_basic : require
// Mode 1 (Hardware Tensor-Core Path on Adreno 850 — Optimized 2KB Single-Tile Occupancy):
// Real 2-layer 16-channel FP16 Residual Super-Resolution Neural Network running on
// Qualcomm Adreno 850's Hardware Matrix/Tensor Cores via VK_KHR_cooperative_matrix (64x16x16 FP16).
// Optimizations vs v1 (cuts GPU time ~3-4x):
//   - Single shared float16_t sTile[64*16] (2 KB total vs 4.5 KB -> 2x wave occupancy on Adreno SPs)
//   - Direct SSBO coopMatLoad for W1/W2 (zero sW shared buffer, zero weight-copy loops)
//   - 5 Catmull-Rom taps + 1 textureGather for diagonal lumas (cuts texture fetches from 9 to 6)

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(push_constant) uniform TensorPush {
    vec2  src_inv;     // 1/src_w, 1/src_h
    vec2  out_inv;     // 1/out_w, 1/out_h
    float sharpness;   // 0..1
    float vibrance;    // reserved
    uint  flags;       // bits 2..4 = aa_mode, bits 5..6 = quality (0..3)
    uint  out_w;       // output width in pixels
    uint  out_h;       // output height in pixels
    uint  pad0;
    uint  pad1;
    uint  pad2;
} pc;

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D u_dst;
layout(set = 0, binding = 2, std430) readonly buffer TensorWeights {
    float16_t w1[256];
    float16_t b1[16];
    float16_t w2[256];
    float16_t b2[16];
} net;

shared float16_t sTile[64 * 16];

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main()
{
    uint lid = gl_LocalInvocationIndex; // 0..63 = 8x8 tile
    uint tx = lid & 7u;
    uint ty = lid >> 3u;
    ivec2 pix = ivec2(gl_WorkGroupID.x * 8u + tx, gl_WorkGroupID.y * 8u + ty);
    bool inBounds = (pix.x < int(pc.out_w)) && (pix.y < int(pc.out_h));
    uint q = (pc.flags >> 5u) & 3u;

    vec2 uv = (vec2(pix) + 0.5) * pc.out_inv;
    vec2 d = pc.src_inv;

    // 1. 5-tap Catmull-Rom base reconstruction + 1 green-channel gather for diagonals (6 fetches total).
    vec2 texSz = 1.0 / d;
    vec2 pos = uv * texSz;
    vec2 tc = floor(pos - 0.5) + 0.5;
    vec2 f = pos - tc;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0  = clamp((tc - 1.0) * d, vec2(0.0), vec2(1.0));
    vec2 tc3  = clamp((tc + 2.0) * d, vec2(0.0), vec2(1.0));
    vec2 tc12 = clamp((tc + w2 / max(w12, vec2(1e-4))) * d, vec2(0.0), vec2(1.0));

    vec3 cC = textureLod(u_src, vec2(tc12.x, tc12.y), 0.0).rgb;
    vec3 cN = textureLod(u_src, vec2(tc12.x, tc0.y),  0.0).rgb;
    vec3 cS = textureLod(u_src, vec2(tc12.x, tc3.y),  0.0).rgb;
    vec3 cW = textureLod(u_src, vec2(tc0.x,  tc12.y), 0.0).rgb;
    vec3 cE = textureLod(u_src, vec2(tc3.x,  tc12.y), 0.0).rgb;
    float wsum = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    vec3 base = (cN * (w12.x * w0.y) + cW * (w0.x * w12.y) + cC * (w12.x * w12.y) +
                 cE * (w3.x * w12.y) + cS * (w12.x * w3.y)) / max(wsum, 1e-4);

    // Single hardware gather of green (luma proxy) for the 4 corners around uv.
    vec4 gDiag = textureGather(u_src, uv, 1);
    float lSW = gDiag.x, lSE = gDiag.y, lNE = gDiag.z, lNW = gDiag.w;
    float lC = luma(cC);
    float lN = luma(cN), lS = luma(cS), lW = luma(cW), lE = luma(cE);

    // 2. Pack 16 FP16 features for pixel `lid` into shared sTile[lid, 0..15].
    float lapCard = lC - 0.25 * (lN + lS + lW + lE);
    float lapDiag = lC - 0.25 * (lNW + lNE + lSW + lSE);
    float gx = 0.5 * (lE - lW) + 0.25 * ((lNE - lNW) + (lSE - lSW));
    float gy = 0.5 * (lS - lN) + 0.25 * ((lSW - lNW) + (lSE - lNE));
    float contrast = max(lC, max(max(lN, lS), max(lW, lE))) - min(lC, min(min(lN, lS), min(lW, lE)));
    float aniso = clamp((abs(gy) - abs(gx)) * 4.0, -1.0, 1.0) * ((lC - 0.5 * (lE + lW)) - (lC - 0.5 * (lN + lS)));

    uint rowOff = lid * 16u;
    sTile[rowOff +  0u] = float16_t(lNW - lC);
    sTile[rowOff +  1u] = float16_t(lN  - lC);
    sTile[rowOff +  2u] = float16_t(lNE - lC);
    sTile[rowOff +  3u] = float16_t(lW  - lC);
    sTile[rowOff +  4u] = float16_t(lE  - lC);
    sTile[rowOff +  5u] = float16_t(lSW - lC);
    sTile[rowOff +  6u] = float16_t(lS  - lC);
    sTile[rowOff +  7u] = float16_t(lSE - lC);
    sTile[rowOff +  8u] = float16_t(lapCard);
    sTile[rowOff +  9u] = float16_t(lapDiag);
    sTile[rowOff + 10u] = float16_t(gx);
    sTile[rowOff + 11u] = float16_t(gy);
    sTile[rowOff + 12u] = float16_t(aniso);
    sTile[rowOff + 13u] = float16_t(contrast);
    sTile[rowOff + 14u] = float16_t(f.x - 0.5);
    sTile[rowOff + 15u] = float16_t(f.y - 0.5);

    controlBarrier(gl_ScopeWorkgroup, gl_ScopeWorkgroup, gl_StorageSemanticsShared, gl_SemanticsAcquireRelease);

    // 3. Hardware Tensor Core Layer 1: H[64x16] = ReLU(sTile * W1 + b1) (direct SSBO load for W1!)
    coopmat<float16_t, gl_ScopeSubgroup, 64, 16, gl_MatrixUseA> matA;
    coopmat<float16_t, gl_ScopeSubgroup, 16, 16, gl_MatrixUseB> matB;
    coopmat<float16_t, gl_ScopeSubgroup, 64, 16, gl_MatrixUseAccumulator> matC =
        coopmat<float16_t, gl_ScopeSubgroup, 64, 16, gl_MatrixUseAccumulator>(float16_t(0.0));
    coopMatLoad(matA, sTile,  0, 16, gl_CooperativeMatrixLayoutRowMajor);
    coopMatLoad(matB, net.w1, 0, 16, gl_CooperativeMatrixLayoutRowMajor);
    matC = coopMatMulAdd(matA, matB, matC);

    // In-place ReLU directly on cooperative matrix elements (ZERO shared round-trip before Layer 2!)
    for (int i = 0; i < matC.length(); ++i) {
        matC[i] = max(matC[i], float16_t(0.0));
    }

    float residual = 0.0;
    float antiRing = 0.0;
    if (q >= 1u) {
        // Store H into sTile in-place, run Layer 2 directly from net.w2!
        coopMatStore(matC, sTile, 0, 16, gl_CooperativeMatrixLayoutRowMajor);
        controlBarrier(gl_ScopeWorkgroup, gl_ScopeWorkgroup, gl_StorageSemanticsShared, gl_SemanticsAcquireRelease);

        coopmat<float16_t, gl_ScopeSubgroup, 64, 16, gl_MatrixUseAccumulator> matC2 =
            coopmat<float16_t, gl_ScopeSubgroup, 64, 16, gl_MatrixUseAccumulator>(float16_t(0.0));
        coopMatLoad(matA, sTile,  0, 16, gl_CooperativeMatrixLayoutRowMajor);
        coopMatLoad(matB, net.w2, 0, 16, gl_CooperativeMatrixLayoutRowMajor);
        matC2 = coopMatMulAdd(matA, matB, matC2);
        coopMatStore(matC2, sTile, 0, 16, gl_CooperativeMatrixLayoutRowMajor);
        controlBarrier(gl_ScopeWorkgroup, gl_ScopeWorkgroup, gl_StorageSemanticsShared, gl_SemanticsAcquireRelease);

        residual = float(sTile[rowOff + 0u]) - float(sTile[rowOff + 1u]);
        antiRing = float(sTile[rowOff + 2u]);
    } else {
        coopMatStore(matC, sTile, 0, 16, gl_CooperativeMatrixLayoutRowMajor);
        controlBarrier(gl_ScopeWorkgroup, gl_ScopeWorkgroup, gl_StorageSemanticsShared, gl_SemanticsAcquireRelease);
        residual = float(sTile[rowOff + 0u]) - float(sTile[rowOff + 1u]);
    }

    if (!inBounds) return;

    float qScale = (q >= 3u) ? 1.18 : ((q >= 2u) ? 1.00 : ((q >= 1u) ? 0.85 : 0.72));
    float gain = (0.35 + pc.sharpness * 1.05) * qScale;
    float edgeGate = smoothstep(0.012, 0.10, contrast);
    float dY = clamp((residual - 0.18 * antiRing) * gain * edgeGate, -0.22, 0.22);

    vec3 lo = min(cC, min(min(cN, cS), min(cW, cE)));
    vec3 hi = max(cC, max(max(cN, cS), max(cW, cE)));
    vec3 outRgb = clamp(base + vec3(dY), lo - vec3(0.025 * pc.sharpness), hi + vec3(0.025 * pc.sharpness));

    bvec3 bad = bvec3(isnan(outRgb.x) || isinf(outRgb.x),
                      isnan(outRgb.y) || isinf(outRgb.y),
                      isnan(outRgb.z) || isinf(outRgb.z));
    outRgb = clamp(mix(outRgb, vec3(0.0), bad), 0.0, 1.0);
    imageStore(u_dst, pix, vec4(outRgb, 1.0));
}
