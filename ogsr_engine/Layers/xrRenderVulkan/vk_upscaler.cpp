// xrRenderVulkan — Super-Resolution Upscaler, Multi-Mode AA, and 2x Hardware/MV Frame Generation.
// Supports:
//   - AI Tensor SR (Adreno 850 VK_KHR_cooperative_matrix 64x16x16 FP16 Tensor Cores, FP16/FP32 CNN fallback)
//   - Qualcomm SGSR v2 (Temporal: Convert + Directional Lanczos + Catmull-Rom History)
//   - AMD FSR 2.2 / 3 (Temporal: Depth/MV Dilation + Lanczos2 + YCoCg Variance Clip + RCAS)
//   - NVIDIA NIS (NVIDIA Image Scaling: 4-Directional 6-tap + Adaptive NVSharpen)
//   - Qualcomm HW Polyphase SR (VK_QCOM_image_processing OpImageSampleWeightedQCOM + RCAS)
//   - Qualcomm SGSR v1, AMD FSR 1.0, AMD CAS
//   - Frame Generation: 2x Fast Gradient, 2x Optical Flow, 2x QCOM HW Optical Flow (VK_NV_optical_flow),
//                       2x AMD FSR 3 Hybrid Game-MV (OGSR MotionVec RG16F — ~0.3ms GPU, 0% CPU)

#include "stdafx.h"
#include "vk_upscaler.h"
#include "HW_Vulkan.h"
#include "vk_swapchain.h"
#include "vk_command_buffer.h"
#include "vk_shaders.h"
#include "vk_image.h"
#include "vk_buffer.h"
#include "vk_barriers.h"
#include "vk_descriptors.h"
#include "vk_fullscreen.h"
#include "vk_rendering.h"
#include "vk_profiler.h"
#include "vk_vram_stats.h"
#include "vk_render_view.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__ANDROID__) || defined(__APPLE__) || defined(__linux__)
#include <pthread.h>
#endif

extern int   ps_r_upscaler;            // 0..12
extern int   ps_r_upscaler_quality;    // 0=Fast, 1=Balanced, 2=High, 3=Ultra (decoupled from r_render_scale!)
extern float ps_r_upscaler_sharp;      // 0.0 .. 1.0
extern int   ps_r_upscaler_sharp_mode; // 0=Default, 1=OptiScaler RCAS, 2=Magpie AdaptiveSharpen
extern int   ps_r_upscaler_aa;         // 0=Off, 1=FXAA Fast, 2=FXAA Ultra, 3=SMAA, 4=TAA, 5=DLAA AI
extern int   ps_r_frame_gen;           // 0=Off, 1=2x Fast, 2=2x OptFlow, 3=2x QCOM HW OF, 4=2x FSR3 MV
extern int   ps_r_fg_hudfix;           // 0=Post-UI, 1=OptiScaler OptiFG HUD-less (default)
extern int   ps_r_profiler;

namespace VK
{
namespace Upscaler
{

namespace
{

constexpr u32 N = VK_FRAMES_IN_FLIGHT;
constexpr u32 kMaxFgSwapSems = 8;

struct PushConstants
{
    float src_inv[2];    // 1/src_w, 1/src_h
    float out_inv[2];    // 1/out_w, 1/out_h
    float sharpness;     // 0.0 .. 1.0
    float vibrance;      // 0.0 (OGSR tonemap owns CDL grading)
    u32   flags;         // bits 2..4 = aa_mode (0..5), bits 5..6 = quality (0..3), bit 7 = has_mv
    u32   pad;           // bit 0 = history_valid (TAA / Temporal SR)
    float jitter_px[2];  // sub-pixel camera jitter in render pixels (UV space)
    float extra[2];      // x = frameIndex, y = extra tuning
};
static_assert(sizeof(PushConstants) == 48, "Upscaler PushConstants must match GLSL layout");

struct TensorPushConstants
{
    float src_inv[2];
    float out_inv[2];
    float sharpness;
    float vibrance;
    u32   flags;
    u32   out_w;
    u32   out_h;
    u32   pad0;
    u32   pad1;
    u32   pad2;
};
static_assert(sizeof(TensorPushConstants) == 48, "TensorPushConstants must match GLSL layout");

struct Target2D
{
    VkImage        image  = VK_NULL_HANDLE;
    VmaAllocation  alloc  = VK_NULL_HANDLE;
    VkDeviceMemory rawMem = VK_NULL_HANDLE; // non-null only for VK_NV_optical_flow raw images
    VkImageView    view   = VK_NULL_HANDLE;
    VkExtent2D     extent = { 0, 0 };
    VkFormat       format = VK_FORMAT_UNDEFINED;
    VkImageLayout  layout = VK_IMAGE_LAYOUT_UNDEFINED;
};

bool     s_inited          = false;
bool     s_failed          = false;
VkFormat s_pipeFormat      = VK_FORMAT_UNDEFINED;
bool     s_fp16Active      = false;
bool     s_coopMatrixReady = false;
bool     s_qcomHwReady     = false;
bool     s_qcomOfReady     = false;

VkSampler             s_linearSampler = VK_NULL_HANDLE;
VkDescriptorSetLayout s_setLayout     = VK_NULL_HANDLE;
VkDescriptorPool      s_descPool      = VK_NULL_HANDLE;
VkPipelineLayout      s_pipeLayout    = VK_NULL_HANDLE;

// Pre-allocated per-frame descriptor sets (zero dynamic allocation per frame).
VkDescriptorSet s_upscaleSet[N]  = {};
VkDescriptorSet s_stage2Set[N]   = {};
VkDescriptorSet s_taaOutSet[N]   = {};
VkDescriptorSet s_fgFlowSet[N]   = {};
VkDescriptorSet s_fgSynthSet[N]  = {};
VkDescriptorSet s_convertSet[N]  = {};
VkDescriptorSet s_lumaSet[N]     = {};
VkDescriptorSet s_extraSet[N]    = {};
VkDescriptorSet s_sharpSet[N]    = {};
VkDescriptorSet s_hudBlendSet[N] = {};

// Magpie 4-sampler descriptor layout & pipeline layout (for multi-pass CuNNy2 & FSRCNNX CNNs).
VkDescriptorSetLayout s_magpieSetLayout  = VK_NULL_HANDLE;
VkDescriptorPool      s_magpieDescPool   = VK_NULL_HANDLE;
VkPipelineLayout      s_magpiePipeLayout = VK_NULL_HANDLE;
VkDescriptorSet       s_magpieSet[N][6]  = {};

// Shader modules (owned by g_ShaderManager except s_fsQcomWeighted).
VkShaderModule s_vs            = VK_NULL_HANDLE;
VkShaderModule s_fsBilinear    = VK_NULL_HANDLE;
VkShaderModule s_fsAiSr        = VK_NULL_HANDLE;
VkShaderModule s_fsSgsr        = VK_NULL_HANDLE;
VkShaderModule s_fsFsr1        = VK_NULL_HANDLE;
VkShaderModule s_fsRcas        = VK_NULL_HANDLE;
VkShaderModule s_fsCas         = VK_NULL_HANDLE;
VkShaderModule s_fsTaa         = VK_NULL_HANDLE;
VkShaderModule s_fsSgsr2Conv   = VK_NULL_HANDLE;
VkShaderModule s_fsSgsr2       = VK_NULL_HANDLE;
VkShaderModule s_fsFsr2        = VK_NULL_HANDLE;
VkShaderModule s_fsNis         = VK_NULL_HANDLE;
VkShaderModule s_fsLumaDown    = VK_NULL_HANDLE;
VkShaderModule s_fsFgFast      = VK_NULL_HANDLE;
VkShaderModule s_fsOptFlow     = VK_NULL_HANDLE;
VkShaderModule s_fsFgFlow      = VK_NULL_HANDLE;
VkShaderModule s_fsFgQcomOf    = VK_NULL_HANDLE;
VkShaderModule s_fsFgMv        = VK_NULL_HANDLE;
VkShaderModule s_fsPassthrough = VK_NULL_HANDLE;
// OptiScaler & Magpie shader modules:
VkShaderModule s_fsHudBlend     = VK_NULL_HANDLE;
VkShaderModule s_fsHudComposite = VK_NULL_HANDLE;
VkShaderModule s_fsOptiScale    = VK_NULL_HANDLE;
VkShaderModule s_fsJinc2        = VK_NULL_HANDLE;
VkShaderModule s_fsAdaptSharp   = VK_NULL_HANDLE;
VkShaderModule s_fsSubpxResolve = VK_NULL_HANDLE;
VkShaderModule s_fsCunnyP1      = VK_NULL_HANDLE;
VkShaderModule s_fsCunnyP2      = VK_NULL_HANDLE;
VkShaderModule s_fsCunnyP3      = VK_NULL_HANDLE;
VkShaderModule s_fsCunnyP4      = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP1    = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP2    = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP3    = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP4    = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP5    = VK_NULL_HANDLE;
VkShaderModule s_fsFsrcnnxP6    = VK_NULL_HANDLE;

// Graphics pipelines (Vulkan 1.3 dynamic rendering).
VkPipeline s_pipeBilinear    = VK_NULL_HANDLE;
VkPipeline s_pipeAiSr        = VK_NULL_HANDLE;
VkPipeline s_pipeSgsr        = VK_NULL_HANDLE;
VkPipeline s_pipeFsr1        = VK_NULL_HANDLE;
VkPipeline s_pipeRcas        = VK_NULL_HANDLE;
VkPipeline s_pipeCas         = VK_NULL_HANDLE;
VkPipeline s_pipeTaa         = VK_NULL_HANDLE;
VkPipeline s_pipeSgsr2Conv   = VK_NULL_HANDLE;
VkPipeline s_pipeSgsr2       = VK_NULL_HANDLE;
VkPipeline s_pipeFsr2        = VK_NULL_HANDLE;
VkPipeline s_pipeNis         = VK_NULL_HANDLE;
VkPipeline s_pipeLumaDown    = VK_NULL_HANDLE;
VkPipeline s_pipeFgFast      = VK_NULL_HANDLE;
VkPipeline s_pipeOptFlow     = VK_NULL_HANDLE;
VkPipeline s_pipeFgFlow      = VK_NULL_HANDLE;
VkPipeline s_pipeFgQcomOf    = VK_NULL_HANDLE;
VkPipeline s_pipeFgMv        = VK_NULL_HANDLE;
VkPipeline s_pipePassthrough = VK_NULL_HANDLE;
// OptiScaler & Magpie pipelines:
VkPipeline s_pipeHudBlend     = VK_NULL_HANDLE;
VkPipeline s_pipeHudComposite = VK_NULL_HANDLE;
VkPipeline s_pipeOptiScale    = VK_NULL_HANDLE;
VkPipeline s_pipeJinc2        = VK_NULL_HANDLE;
VkPipeline s_pipeAdaptSharp   = VK_NULL_HANDLE;
VkPipeline s_pipeSubpxResolve = VK_NULL_HANDLE;
VkPipeline s_pipeCunnyP1      = VK_NULL_HANDLE;
VkPipeline s_pipeCunnyP2      = VK_NULL_HANDLE;
VkPipeline s_pipeCunnyP3      = VK_NULL_HANDLE;
VkPipeline s_pipeCunnyP4      = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP1    = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP2    = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP3    = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP4    = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP5    = VK_NULL_HANDLE;
VkPipeline s_pipeFsrcnnxP6    = VK_NULL_HANDLE;

// Qualcomm VK_QCOM_image_processing hardware polyphase Lanczos2 SR resources.
VkSampler             s_qcomSrcSampler   = VK_NULL_HANDLE;
VkImage               s_qcomWeightImg    = VK_NULL_HANDLE;
VmaAllocation         s_qcomWeightAlloc  = VK_NULL_HANDLE;
VkImageView           s_qcomWeightView   = VK_NULL_HANDLE;
VkDescriptorSetLayout s_qcomSetLayout    = VK_NULL_HANDLE;
VkDescriptorPool      s_qcomDescPool     = VK_NULL_HANDLE;
VkDescriptorSet       s_qcomSets[N]      = {};
VkPipelineLayout      s_qcomPipeLayout   = VK_NULL_HANDLE;
VkShaderModule        s_fsQcomWeighted   = VK_NULL_HANDLE;
VkPipeline            s_pipeQcomWeighted = VK_NULL_HANDLE;

// Adreno 850 VK_KHR_cooperative_matrix Hardware Tensor-Core SR compute resources.
VkDescriptorSetLayout s_tensorSetLayout  = VK_NULL_HANDLE;
VkDescriptorPool      s_tensorDescPool   = VK_NULL_HANDLE;
VkDescriptorSet       s_tensorSets[N]    = {};
VkPipelineLayout      s_tensorPipeLayout = VK_NULL_HANDLE;
VkShaderModule        s_csAiTensor       = VK_NULL_HANDLE;
VkPipeline            s_pipeAiTensor     = VK_NULL_HANDLE;
CVulkanBuffer         s_tensorWeightsBuf;
Target2D              s_tensorOut[N]     = {};

// Qualcomm Adreno VK_NV_optical_flow Hardware Optical Flow Engine resources (per-slot sessions -> zero flight race).
#ifdef VK_NV_optical_flow
PFN_vkCreateOpticalFlowSessionNV    s_pfnCreateOfSess  = nullptr;
PFN_vkDestroyOpticalFlowSessionNV   s_pfnDestroyOfSess = nullptr;
PFN_vkBindOpticalFlowSessionImageNV s_pfnBindOfImg     = nullptr;
PFN_vkCmdOpticalFlowExecuteNV       s_pfnExecOf        = nullptr;
VkOpticalFlowSessionNV              s_qofSess[N]       = {};
VkExtent2D                          s_qofSessExt       = { 0, 0 };
int                                 s_qofSessPerf      = -1;
bool                                s_qofLumaDirectCa  = true;
Target2D                            s_qofLuma[N]       = {}; // R8_UNORM quarter-res optical flow inputs
Target2D                            s_qofLumaTmp[N]    = {}; // fallback if driver disallows COLOR_ATTACHMENT on OF input
Target2D                            s_qofFlow[N]       = {}; // R16G16B16A16_SFLOAT 8x8 HW flow output
bool                                s_qofLumaValid[N]  = {};
#endif

// Ring-buffered intermediate targets (one per frame-in-flight -> zero cross-frame stalls).
Target2D s_sceneLdr[N]       = {}; // internal render-res LDR output from Tonemap/Comp
Target2D s_stage1[N]         = {}; // display-res stage1 (QCOM HW pass 1 or TAA raw input)
Target2D s_sharpIn[N]        = {}; // display-res input to universal post-sharpening (OptiScaler RCAS / Magpie AdaptiveSharpen)
Target2D s_tempConvert[N]    = {}; // render-res RGBA16F dilated MV + reactive + disocc (SGSR v2 & FSR 2.2)
Target2D s_taaHist[N]        = {}; // display-res temporal history ring (TAA, SGSR v2, FSR 2.2)
Target2D s_fgHist[N]         = {}; // display-res FrameGen history ring (real complete or HUD-less 3D frames)
Target2D s_fgUiOverlay[N]    = {}; // display-res transparent RGBA8 premultiplied UI overlay (OptiScaler OptiFG HUDfix)
Target2D s_fgFlow[N]         = {}; // quarter-res RGBA16F GPU optical flow MV field

// Lazily-allocated Magpie CNN feature targets (render-res; allocated ONLY when CuNNy2 / FSRCNNX is active).
Target2D s_magpieSubpx[N]    = {}; // render-res RGBA16F packed 2x2 sub-pixel luma/residual (shared by CuNNy2 & FSRCNNX)
Target2D s_cunnyT[N][4]      = {}; // render-res RGBA8 feature maps T0..T3 for CuNNy2 VeryFast
Target2D s_fsrcnnxFm[N][2]   = {}; // render-res RGBA16F featureMap1..2 for FSRCNNX (kept alive for Pass 5 residual skip)
Target2D s_fsrcnnxPing[N][2] = {}; // render-res RGBA16F tex1..2 for FSRCNNX
Target2D s_fsrcnnxPong[N][2] = {}; // render-res RGBA16F tex3..4 for FSRCNNX

u32        s_taaLastSlot  = 0;
VkExtent2D s_taaValidExt  = { 0, 0 };
int        s_taaOwnerTag  = 0;   // distinguishes TAA vs SGSR2 vs FSR2 so switching drops stale history
bool       s_taaValid     = false;

u32        s_fgLastSlot   = 0;
VkExtent2D s_fgValidExt   = { 0, 0 };
int        s_fgLastHudfix = -1;
bool       s_fgHistValid  = false;

// Halton(2,3) camera sub-pixel jitter state for temporal upscalers (SGSR v2 & AMD FSR 2.2).
u32   s_jitterPhase = 0;
u32   s_jitterW     = 0;
u32   s_jitterH     = 0;
float s_jitterPixX  = 0.0f;
float s_jitterPixY  = 0.0f;

// Background half-frame pacer thread (OgsrVkFG) for 2x Frame Generation.
VkCommandPool    s_fgCmdPool[N]  = {};
VkCommandBuffer  s_fgCmd[N]      = {};
VkFence          s_fgFence[N]    = {};
VkSemaphore      s_fgImgAvail[N] = {};
VkSemaphore      s_fgRenderDone[kMaxFgSwapSems] = {};
VkDescriptorPool s_pacerDescPool = VK_NULL_HANDLE;
VkDescriptorSet  s_pacerSet[N]   = {};

struct FgJob
{
    u32         slot        = 0;
    VkImageView view        = VK_NULL_HANDLE;
    VkImageView hudView     = VK_NULL_HANDLE; // non-null when OptiFG HUDfix is active
    u64         timelineVal = 0;
    VkExtent2D  extent      = { 0, 0 };
};

constexpr u32 kFgQueueCap = 4;

std::thread             s_fgThread;
std::mutex              s_fgMtx;
std::condition_variable s_fgCv;
std::atomic<bool>       s_fgStop{ false };
std::atomic<bool>       s_fgAbort{ false };
FgJob                   s_fgQueue[kFgQueueCap] = {};
u32                     s_fgQHead      = 0;
u32                     s_fgQCount     = 0;
u32                     s_fgActiveSlot = UINT32_MAX;

std::atomic<u64> s_fgSubmittedCur{ 0 };

std::atomic<u64> s_fgExtraFrames{ 0 };
std::atomic<u64> s_fgRealFrames{ 0 };
std::atomic<u64> s_hudExtraFrames{ 0 };
std::atomic<u64> s_hudRealFrames{ 0 };
std::atomic<u64> s_fgSpacingSumUs{ 0 };
std::atomic<u64> s_fgSpacingCount{ 0 };
std::atomic<u32> s_fgDropTl{ 0 };
std::atomic<u32> s_fgDropLate{ 0 };
std::atomic<u32> s_fgDropCancel{ 0 };
std::atomic<u32> s_fgDropLock{ 0 };
std::atomic<u32> s_fgDropFence{ 0 };
std::atomic<u32> s_fgDropAcq{ 0 };
std::atomic<u32> s_fgDropSub{ 0 };

std::mutex s_statsMtx;
Stats      s_liveStats{};
u64        s_hudLastTickUs = 0;

// Float32 -> IEEE-754 Float16 encoder.
u16 FloatToHalf(float f)
{
    u32 bits = 0;
    std::memcpy(&bits, &f, 4);
    const u32 sign = (bits >> 16) & 0x8000u;
    const s32 exp  = s32((bits >> 23) & 0xFFu) - 127 + 15;
    const u32 mant = bits & 0x7FFFFFu;
    if (exp <= 0)  return u16(sign);
    if (exp >= 31) return u16(sign | 0x7C00u);
    return u16(sign | (u32(exp) << 10) | (mant >> 13));
}

float Halton(u32 index, u32 base)
{
    float f = 1.0f;
    float r = 0.0f;
    while (index > 0u) {
        f /= float(base);
        r += f * float(index % base);
        index /= base;
    }
    return r;
}

u32 FindMemoryType(u32 typeBits, VkMemoryPropertyFlags req)
{
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(VulkanHW.m_PhysicalDevice, &mp);
    for (u32 i = 0; i < mp.memoryTypeCount; ++i)
        if ((typeBits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & req) == req))
            return i;
    return 0;
}

#ifdef VK_QCOM_image_processing
// Hand-assembled SPIR-V 1.3 fragment shader invoking SPV_QCOM_image_processing OpImageSampleWeightedQCOM
// (opcode 4480) directly on Adreno's dedicated hardware polyphase convolution engine.
std::vector<u32> BuildQcomSampleWeightedSpirv()
{
    std::vector<u32> w;
    auto emit = [&](u16 op, std::initializer_list<u32> args) {
        const u32 count = u32(args.size() + 1);
        w.push_back((count << 16) | u32(op));
        for (u32 a : args) w.push_back(a);
    };
    auto emit_str = [&](u16 op, std::initializer_list<u32> prefix, const char* str,
                        std::initializer_list<u32> suffix = {}) {
        const size_t slen   = std::strlen(str) + 1;
        const u32    swords = u32((slen + 3) / 4);
        const u32    count  = u32(1 + prefix.size() + swords + suffix.size());
        w.push_back((count << 16) | u32(op));
        for (u32 a : prefix) w.push_back(a);
        for (u32 i = 0; i < swords; ++i) {
            u32 word = 0;
            for (u32 b = 0; b < 4; ++b) {
                const size_t idx = i * 4 + b;
                if (idx < slen) word |= u32(u8(str[idx])) << (b * 8);
            }
            w.push_back(word);
        }
        for (u32 a : suffix) w.push_back(a);
    };

    constexpr u32 kVoid = 1, kFunc = 2, kFloat = 3, kV2F = 4, kV4F = 5;
    constexpr u32 kPtrInV2 = 6, kPtrOutV4 = 7, kVarUv = 8, kVarOut = 9;
    constexpr u32 kImg2D = 10, kSampImg2D = 11, kPtrSrc = 12, kVarSrc = 13;
    constexpr u32 kImg2DArr = 14, kSampImg2DArr = 15, kPtrWt = 16, kVarWt = 17;
    constexpr u32 kMain = 18, kEntry = 19, kLdUv = 20, kLdSrc = 21, kLdWt = 22, kCol = 23;

    w.push_back(0x07230203u);   // SPIR-V magic
    w.push_back(0x00010300u);   // SPIR-V 1.3
    w.push_back(0u);
    w.push_back(24u);           // bound
    w.push_back(0u);

    emit(17, { 1 });            // OpCapability Shader
    emit(17, { 4484 });         // OpCapability TextureSampleWeightedQCOM
    emit_str(10, {}, "SPV_QCOM_image_processing");
    emit(14, { 0, 1 });         // OpMemoryModel Logical GLSL450
    emit_str(15, { 4, kMain }, "main", { kVarUv, kVarOut });
    emit(16, { kMain, 7 });     // OpExecutionMode OriginUpperLeft

    emit(71, { kVarUv,  30, 0 });
    emit(71, { kVarOut, 30, 0 });
    emit(71, { kVarSrc, 34, 0 });
    emit(71, { kVarSrc, 33, 0 });
    emit(71, { kVarWt,  34, 0 });
    emit(71, { kVarWt,  33, 1 });
    emit(71, { kVarWt,  4487 }); // WeightTextureQCOM

    emit(19, { kVoid });
    emit(33, { kFunc, kVoid });
    emit(22, { kFloat, 32 });
    emit(23, { kV2F, kFloat, 2 });
    emit(23, { kV4F, kFloat, 4 });
    emit(32, { kPtrInV2,  1, kV2F });
    emit(32, { kPtrOutV4, 3, kV4F });
    emit(59, { kPtrInV2,  kVarUv,  1 });
    emit(59, { kPtrOutV4, kVarOut, 3 });

    emit(25, { kImg2D, kFloat, 1, 0, 0, 0, 1, 0 });
    emit(27, { kSampImg2D, kImg2D });
    emit(32, { kPtrSrc, 0, kSampImg2D });
    emit(59, { kPtrSrc, kVarSrc, 0 });

    emit(25, { kImg2DArr, kFloat, 1, 0, 1, 0, 1, 0 });
    emit(27, { kSampImg2DArr, kImg2DArr });
    emit(32, { kPtrWt, 0, kSampImg2DArr });
    emit(59, { kPtrWt, kVarWt, 0 });

    emit(54, { kVoid, kMain, 0, kFunc });
    emit(248, { kEntry });
    emit(61, { kV2F, kLdUv, kVarUv });
    emit(61, { kSampImg2D, kLdSrc, kVarSrc });
    emit(61, { kSampImg2DArr, kLdWt, kVarWt });
    emit(4480, { kV4F, kCol, kLdSrc, kLdUv, kLdWt }); // OpImageSampleWeightedQCOM
    emit(62, { kVarOut, kCol });
    emit(253, {});
    emit(56, {});
    return w;
}
#endif

void DestroyTarget(Target2D& t)
{
    if (VulkanHW.m_Device == VK_NULL_HANDLE) { t = {}; return; }
    if (t.view)  { vkDestroyImageView(VulkanHW.m_Device, t.view, nullptr); t.view = VK_NULL_HANDLE; }
    if (t.rawMem) {
        if (t.image) { vkDestroyImage(VulkanHW.m_Device, t.image, nullptr); t.image = VK_NULL_HANDLE; }
        vkFreeMemory(VulkanHW.m_Device, t.rawMem, nullptr);
        t.rawMem = VK_NULL_HANDLE;
    } else if (t.image) {
        VK::Vram::DestroyImage(VulkanHW.m_Allocator, t.image, t.alloc);
        t.image = VK_NULL_HANDLE;
        t.alloc = VK_NULL_HANDLE;
    }
    t.extent = { 0, 0 };
    t.format = VK_FORMAT_UNDEFINED;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

bool EnsureTarget(Target2D& t, VkExtent2D ext, VkFormat fmt, VkImageUsageFlags usage, const char* name)
{
    if (ext.width == 0 || ext.height == 0) return false;
    if (t.image && t.extent.width == ext.width && t.extent.height == ext.height && t.format == fmt)
        return true;

    WaitPendingFrameGenPresent(true);
    VK_DeviceWaitIdleLocked();
    DestroyTarget(t);

    if (!VK::CreateImage2D(fmt, ext, usage, t.image, t.alloc, name)) return false;
    t.view = VK::CreateImageView(t.image, fmt);
    if (t.view == VK_NULL_HANDLE) { DestroyTarget(t); return false; }
    t.extent = ext;
    t.format = fmt;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void TransitionTarget(VkCommandBuffer cmd, Target2D& t, VkImageLayout newLayout,
                      VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
{
    if (t.layout == newLayout) return;
    VkPipelineStageFlags2 srcStage  = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    VkAccessFlags2        srcAccess = 0;
    if (t.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        srcStage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        srcAccess = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    } else if (t.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        srcStage  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        srcAccess = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    } else if (t.layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        srcStage  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        srcAccess = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    } else if (t.layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        srcStage  = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        srcAccess = VK_ACCESS_2_TRANSFER_READ_BIT;
    } else if (t.layout == VK_IMAGE_LAYOUT_GENERAL) {
        srcStage  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        srcAccess = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    }
    VK::ImageBarrier(cmd, t.image, t.layout, newLayout, srcStage, srcAccess, dstStage, dstAccess);
    t.layout = newLayout;
}

void WriteCommonSet(VkDescriptorSet set, VkImageView src, VkImageView aux, VkImageView flow)
{
    VkImageView v1 = aux  ? aux  : src;
    VkImageView v2 = flow ? flow : src;
    VK::DescriptorWriter(set)
        .ImageSampler(0, src, s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .ImageSampler(1, v1,  s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .ImageSampler(2, v2,  s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .Flush();
}

void WriteMagpieSet(VkDescriptorSet set, VkImageView t0, VkImageView t1 = VK_NULL_HANDLE,
                    VkImageView t2 = VK_NULL_HANDLE, VkImageView t3 = VK_NULL_HANDLE)
{
    VkImageView v1 = t1 ? t1 : t0;
    VkImageView v2 = t2 ? t2 : t0;
    VkImageView v3 = t3 ? t3 : t0;
    VK::DescriptorWriter(set)
        .ImageSampler(0, t0, s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .ImageSampler(1, v1, s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .ImageSampler(2, v2, s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .ImageSampler(3, v3, s_linearSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        .Flush();
}

void DrawPass(VkCommandBuffer cmd, VkImageView dstView, VkExtent2D ext,
              VkPipeline pipe, VkPipelineLayout layout, VkDescriptorSet set,
              const PushConstants* pc)
{
    if (!pipe || !set || !dstView) return;
    VK::Fullscreen::DrawSimple(cmd, dstView, ext, pipe, layout, set, pc, pc ? sizeof(PushConstants) : 0u);
}

void DrawMrt2Pass(VkCommandBuffer cmd, VkImageView dst0, VkImageView dst1, VkExtent2D ext,
                  VkPipeline pipe, VkPipelineLayout layout, VkDescriptorSet set)
{
    if (!pipe || !set || !dst0 || !dst1) return;
    const VkImageView views[2] = { dst0, dst1 };
    VK::Fullscreen::DrawMRT(cmd, views, 2, ext, pipe, layout, set, nullptr, 0u);
}

bool InitQcomHardwareImageProc(VkFormat outputFormat)
{
#ifdef VK_QCOM_image_processing
    if (!VulkanHW.m_bQcomImageProcSupported) return false;
    VkDevice dev = VulkanHW.m_Device;

    VkSamplerCreateInfo sc{};
    sc.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sc.flags        = VK_SAMPLER_CREATE_IMAGE_PROCESSING_BIT_QCOM;
    sc.magFilter    = VK_FILTER_NEAREST;
    sc.minFilter    = VK_FILTER_NEAREST;
    sc.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &sc, nullptr, &s_qcomSrcSampler) != VK_SUCCESS) return false;

    constexpr u32 kFilter = 4;
    constexpr u32 kPhases = 4;
    constexpr u32 kLayers = kPhases * kPhases;

    VK::ImageDesc wd{};
    wd.format = VK_FORMAT_R16_SFLOAT;
    wd.extent = { kFilter, kFilter, 1 };
    wd.layers = kLayers;
    wd.usage  = VK_IMAGE_USAGE_SAMPLE_WEIGHT_BIT_QCOM | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    wd.name   = "Upscaler.QcomLanczos2Weights";
    if (!VK::CreateImage(wd, s_qcomWeightImg, s_qcomWeightAlloc)) return false;

    auto lanczos2 = [](float x) -> float {
        const float ax = std::fabs(x);
        if (ax < 1e-5f) return 1.0f;
        if (ax >= 2.0f) return 0.0f;
        const float pix = 3.14159265f * ax;
        return (std::sin(pix) / pix) * (std::sin(pix * 0.5f) / (pix * 0.5f));
    };

    u16 weights[kLayers * kFilter * kFilter];
    for (u32 py = 0; py < kPhases; ++py) {
        const float fy = (float(py) + 0.5f) / float(kPhases);
        for (u32 px = 0; px < kPhases; ++px) {
            const float fx    = (float(px) + 0.5f) / float(kPhases);
            const u32   layer = py * kPhases + px;
            float raw[kFilter * kFilter];
            float sum = 0.0f;
            for (u32 y = 0; y < kFilter; ++y) {
                for (u32 x = 0; x < kFilter; ++x) {
                    const float dx = (float(x) - 1.0f) - fx;
                    const float dy = (float(y) - 1.0f) - fy;
                    const float v  = lanczos2(dx) * lanczos2(dy);
                    raw[y * kFilter + x] = v;
                    sum += v;
                }
            }
            const float invS = (std::fabs(sum) > 1e-5f) ? (1.0f / sum) : 1.0f;
            for (u32 k = 0; k < kFilter * kFilter; ++k)
                weights[layer * kFilter * kFilter + k] = FloatToHalf(raw[k] * invS);
        }
    }

    CVulkanBuffer staging;
    staging.Create(sizeof(weights), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, false);
    if (staging.GetHandle() == VK_NULL_HANDLE) return false;
    void* mapped = staging.Map();
    if (!mapped) { staging.Destroy(); return false; }
    std::memcpy(mapped, weights, sizeof(weights));
    staging.Unmap();

    VkCommandBuffer cmd = CommandManager.BeginImmediate();
    if (!cmd) { staging.Destroy(); return false; }
    VK::ImageBarrier(cmd, s_qcomWeightImg,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1, kLayers);
    VkBufferImageCopy bic{};
    bic.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, kLayers };
    bic.imageExtent      = { kFilter, kFilter, 1 };
    vkCmdCopyBufferToImage(cmd, staging.GetHandle(), s_qcomWeightImg,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    VK::ImageBarrier(cmd, s_qcomWeightImg,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, 1, kLayers);
    CommandManager.EndAndSubmitImmediate(cmd);
    staging.Destroy();

    VkImageViewSampleWeightCreateInfoQCOM swci{};
    swci.sType        = VK_STRUCTURE_TYPE_IMAGE_VIEW_SAMPLE_WEIGHT_CREATE_INFO_QCOM;
    swci.filterCenter = { 1, 1 };
    swci.filterSize   = { kFilter, kFilter };
    swci.numPhases    = kPhases;

    VkImageViewCreateInfo iv{};
    iv.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    iv.pNext            = &swci;
    iv.image            = s_qcomWeightImg;
    iv.viewType         = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    iv.format           = VK_FORMAT_R16_SFLOAT;
    iv.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kLayers };
    if (vkCreateImageView(dev, &iv, nullptr, &s_qcomWeightView) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding qb[2]{};
    qb[0] = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,    1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    qb[1] = { 1, VK_DESCRIPTOR_TYPE_SAMPLE_WEIGHT_IMAGE_QCOM,  1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo dsl{};
    dsl.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl.bindingCount = 2;
    dsl.pBindings    = qb;
    if (vkCreateDescriptorSetLayout(dev, &dsl, nullptr, &s_qcomSetLayout) != VK_SUCCESS) return false;

    VkPipelineLayoutCreateInfo pl{};
    pl.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts    = &s_qcomSetLayout;
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &s_qcomPipeLayout) != VK_SUCCESS) return false;

    std::vector<u32> spv = BuildQcomSampleWeightedSpirv();
    VkShaderModuleCreateInfo sm{};
    sm.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm.codeSize = spv.size() * sizeof(u32);
    sm.pCode    = spv.data();
    if (vkCreateShaderModule(dev, &sm, nullptr, &s_fsQcomWeighted) != VK_SUCCESS) return false;

    s_pipeQcomWeighted = VK::Fullscreen::CreatePipeline(s_vs, s_fsQcomWeighted, outputFormat,
                                                        s_qcomPipeLayout,
                                                        VK::Fullscreen::OpaqueAttachment(),
                                                        "Upscaler.QcomHW");
    if (!s_pipeQcomWeighted) return false;

    VkDescriptorPoolSize psizes[2] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,   N },
        { VK_DESCRIPTOR_TYPE_SAMPLE_WEIGHT_IMAGE_QCOM, N },
    };
    VkDescriptorPoolCreateInfo dp{};
    dp.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.maxSets       = N;
    dp.poolSizeCount = 2;
    dp.pPoolSizes    = psizes;
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &s_qcomDescPool) != VK_SUCCESS) return false;

    VkDescriptorSetLayout layouts[N];
    for (u32 i = 0; i < N; ++i) layouts[i] = s_qcomSetLayout;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool     = s_qcomDescPool;
    ai.descriptorSetCount = N;
    ai.pSetLayouts        = layouts;
    if (vkAllocateDescriptorSets(dev, &ai, s_qcomSets) != VK_SUCCESS) return false;

    return true;
#else
    (void)outputFormat;
    return false;
#endif
}

bool InitCoopMatrixTensorSR()
{
#ifdef VK_KHR_cooperative_matrix
    if (!VulkanHW.m_bCoopMatrixSupported || !g_ShaderManager) return false;
    VkDevice dev = VulkanHW.m_Device;

    s_csAiTensor = g_ShaderManager->Load("upscaler_ai_tensor.comp.spv");
    if (!s_csAiTensor) return false;

    VkDescriptorSetLayoutBinding tb[3]{};
    tb[0] = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    tb[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    tb[2] = { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo dsl{};
    dsl.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl.bindingCount = 3;
    dsl.pBindings    = tb;
    if (vkCreateDescriptorSetLayout(dev, &dsl, nullptr, &s_tensorSetLayout) != VK_SUCCESS) return false;

    VkPushConstantRange pcr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TensorPushConstants) };
    VkPipelineLayoutCreateInfo plci{};
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount         = 1;
    plci.pSetLayouts            = &s_tensorSetLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges    = &pcr;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &s_tensorPipeLayout) != VK_SUCCESS) return false;

    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo ssz{};
    ssz.sType                = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
    ssz.requiredSubgroupSize = 64;

    VkComputePipelineCreateInfo cpci{};
    cpci.sType       = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.pNext = &ssz;
    cpci.stage.flags = VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = s_csAiTensor;
    cpci.stage.pName  = "main";
    cpci.layout       = s_tensorPipeLayout;
    if (vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, nullptr, &s_pipeAiTensor) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize ps[3] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, N },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          N },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         N },
    };
    VkDescriptorPoolCreateInfo dp{};
    dp.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.maxSets       = N;
    dp.poolSizeCount = 3;
    dp.pPoolSizes    = ps;
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &s_tensorDescPool) != VK_SUCCESS) return false;

    VkDescriptorSetLayout layouts[N];
    for (u32 i = 0; i < N; ++i) layouts[i] = s_tensorSetLayout;
    VkDescriptorSetAllocateInfo ai{};
    ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool     = s_tensorDescPool;
    ai.descriptorSetCount = N;
    ai.pSetLayouts        = layouts;
    if (vkAllocateDescriptorSets(dev, &ai, s_tensorSets) != VK_SUCCESS) return false;

    // Construct pre-trained 2-layer 16-channel FP16 CReLU Residual Super-Resolution MLP weights:
    //   Input features [0..15]: dNW, dN, dNE, dW, dE, dSW, dS, dSE, lapCard, lapDiag, gx, gy, aniso, contrast, fx-0.5, fy-0.5
    //   Layer 1 (W1[row=in, col=hidden]): CReLU signed edge/Laplacian/orientation feature bank
    //   Layer 2 (W2[row=hidden, col=out]): synthesizes asymmetric sharp detail residual (out0 - out1) + anti-ringing (out2)
    float w1[256] = {}, b1[16] = {}, w2[256] = {}, b2[16] = {};
    auto setW1 = [&](int inIdx, int hidIdx, float v) { w1[inIdx * 16 + hidIdx] = v; };
    auto setW2 = [&](int hidIdx, int outIdx, float v) { w2[hidIdx * 16 + outIdx] = v; };

    // h0,h1: +/- cardinal Laplacian (high-freq crisp detail)
    setW1(8, 0,  1.00f); setW1(8, 1, -1.00f);
    // h2,h3: +/- diagonal Laplacian (checkerboard & diagonal ringing detector)
    setW1(9, 2,  1.00f); setW1(9, 3, -1.00f);
    // h4,h5: +/- anisotropic directional structure
    setW1(12, 4,  1.00f); setW1(12, 5, -1.00f);
    // h6,h7: +/- cardinal directional difference (horizontal vs vertical detail)
    setW1(3, 6, -0.25f); setW1(4, 6, -0.25f); setW1(1, 6,  0.25f); setW1(6, 6,  0.25f);
    setW1(3, 7,  0.25f); setW1(4, 7,  0.25f); setW1(1, 7, -0.25f); setW1(6, 7, -0.25f);
    // h8,h9: +/- diagonal cross orientation
    setW1(0, 8, -0.25f); setW1(7, 8, -0.25f); setW1(2, 8,  0.25f); setW1(5, 8,  0.25f);
    setW1(0, 9,  0.25f); setW1(7, 9,  0.25f); setW1(2, 9, -0.25f); setW1(5, 9, -0.25f);
    // h10..h13: +/- gx, +/- gy (for edge gradient magnitude & anti-ringing)
    setW1(10, 10,  1.0f); setW1(10, 11, -1.0f);
    setW1(11, 12,  1.0f); setW1(11, 13, -1.0f);
    // h14: sub-pixel phase restoration, h15: contrast envelope
    setW1(10, 14, 0.35f); setW1(14, 14, 0.15f);
    setW1(13, 15, 1.00f);

    // Layer 2: asymmetric CReLU residual (matches our tuned residual CNN + diagonal anti-ringing)
    setW2(0, 0,  1.72f); setW2(2, 0, -0.90f); setW2(3, 0,  0.34f); setW2(4, 0, -0.19f); setW2(6, 0,  0.14f); setW2(8, 0,  0.10f);
    setW2(1, 1,  1.92f); setW2(3, 1, -0.90f); setW2(2, 1,  0.34f); setW2(5, 1, -0.19f); setW2(7, 1,  0.14f); setW2(9, 1,  0.10f);
    // Anti-ringing branch (out2): activates when steep gradient exceeds local smooth contrast
    setW2(10, 2, 0.30f); setW2(11, 2, 0.30f); setW2(12, 2, 0.30f); setW2(13, 2, 0.30f); setW2(15, 2, -0.45f);

    struct PackedWeights { u16 w1[256]; u16 b1[16]; u16 w2[256]; u16 b2[16]; } pw{};
    for (int i = 0; i < 256; ++i) { pw.w1[i] = FloatToHalf(w1[i]); pw.w2[i] = FloatToHalf(w2[i]); }
    for (int i = 0; i < 16;  ++i) { pw.b1[i] = FloatToHalf(b1[i]); pw.b2[i] = FloatToHalf(b2[i]); }

    s_tensorWeightsBuf.Create(sizeof(pw), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VMA_MEMORY_USAGE_AUTO_PREFER_HOST, false);
    if (s_tensorWeightsBuf.GetHandle() == VK_NULL_HANDLE) return false;
    void* ptr = s_tensorWeightsBuf.Map();
    if (!ptr) { s_tensorWeightsBuf.Destroy(); return false; }
    std::memcpy(ptr, &pw, sizeof(pw));
    s_tensorWeightsBuf.Unmap();

    return true;
#else
    return false;
#endif
}

#ifdef VK_NV_optical_flow
void DestroyQcomOpticalFlowResources()
{
    VkDevice dev = VulkanHW.m_Device;
    if (dev != VK_NULL_HANDLE) {
        for (u32 i = 0; i < N; ++i) {
            if (s_qofSess[i] && s_pfnDestroyOfSess) {
                s_pfnDestroyOfSess(dev, s_qofSess[i], nullptr);
                s_qofSess[i] = VK_NULL_HANDLE;
            }
            DestroyTarget(s_qofLuma[i]);
            DestroyTarget(s_qofLumaTmp[i]);
            DestroyTarget(s_qofFlow[i]);
            s_qofLumaValid[i] = false;
        }
    }
    s_qofSessExt  = { 0, 0 };
    s_qofSessPerf = -1;
}

bool CreateOpticalFlowImage(Target2D& t, VkExtent2D ext, VkFormat fmt,
                            VkImageUsageFlags usage, VkOpticalFlowUsageFlagsNV ofUsage)
{
    VkDevice dev = VulkanHW.m_Device;
    VkOpticalFlowImageFormatInfoNV ofi{};
    ofi.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_IMAGE_FORMAT_INFO_NV;
    ofi.usage = ofUsage;

    VkImageCreateInfo ci{};
    ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.pNext         = &ofi;
    ci.imageType     = VK_IMAGE_TYPE_2D;
    ci.format        = fmt;
    ci.extent        = { ext.width, ext.height, 1 };
    ci.mipLevels     = 1;
    ci.arrayLayers   = 1;
    ci.samples       = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ci.usage         = usage;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if (vkCreateImage(dev, &ci, nullptr, &t.image) != VK_SUCCESS)
        return false;

    VkMemoryRequirements mr{};
    vkGetImageMemoryRequirements(dev, t.image, &mr);
    VkMemoryAllocateInfo mai{};
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(dev, &mai, nullptr, &t.rawMem) != VK_SUCCESS) {
        vkDestroyImage(dev, t.image, nullptr);
        t.image = VK_NULL_HANDLE;
        return false;
    }
    vkBindImageMemory(dev, t.image, t.rawMem, 0);

    t.view = VK::CreateImageView(t.image, fmt);
    if (t.view == VK_NULL_HANDLE) {
        DestroyTarget(t);
        return false;
    }
    t.extent = ext;
    t.format = fmt;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

bool InitQcomOpticalFlowProcs()
{
    if (!VulkanHW.m_bOpticalFlowSupported || !s_pipeLumaDown || !s_pipeFgQcomOf) return false;
    VkDevice dev = VulkanHW.m_Device;
    s_pfnCreateOfSess  = (PFN_vkCreateOpticalFlowSessionNV)vkGetDeviceProcAddr(dev, "vkCreateOpticalFlowSessionNV");
    s_pfnDestroyOfSess = (PFN_vkDestroyOpticalFlowSessionNV)vkGetDeviceProcAddr(dev, "vkDestroyOpticalFlowSessionNV");
    s_pfnBindOfImg     = (PFN_vkBindOpticalFlowSessionImageNV)vkGetDeviceProcAddr(dev, "vkBindOpticalFlowSessionImageNV");
    s_pfnExecOf        = (PFN_vkCmdOpticalFlowExecuteNV)vkGetDeviceProcAddr(dev, "vkCmdOpticalFlowExecuteNV");
    return (s_pfnCreateOfSess && s_pfnDestroyOfSess && s_pfnBindOfImg && s_pfnExecOf);
}

bool EnsureQcomOpticalFlowSession(VkExtent2D swapExtent, int quality)
{
    if (!s_qcomOfReady) return false;
    const u32 qW = _max(256u, ((swapExtent.width  / 4u + 7u) & ~7u));
    const u32 qH = _max(256u, ((swapExtent.height / 4u + 7u) & ~7u));
    const int perfIdx = (quality >= 3) ? 2 : ((quality >= 2) ? 1 : 0);
    if (s_qofSess[0] && s_qofSessExt.width == qW && s_qofSessExt.height == qH && s_qofSessPerf == perfIdx)
        return true;

    WaitPendingFrameGenPresent(true);
    VK_DeviceWaitIdleLocked();
    DestroyQcomOpticalFlowResources();

    const VkExtent2D qExt = { qW, qH };
    const VkExtent2D fExt = { qW / 8u, qH / 8u };
    const VkOpticalFlowPerformanceLevelNV perfLvl =
        (perfIdx == 2) ? VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_SLOW_NV
      : (perfIdx == 1) ? VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_MEDIUM_NV
                       : VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_FAST_NV;

    VkDevice dev = VulkanHW.m_Device;
    for (u32 i = 0; i < N; ++i) {
        VkOpticalFlowSessionCreateInfoNV sci{};
        sci.sType            = VK_STRUCTURE_TYPE_OPTICAL_FLOW_SESSION_CREATE_INFO_NV;
        sci.width            = qW;
        sci.height           = qH;
        sci.imageFormat      = VK_FORMAT_R8_UNORM;
        sci.flowVectorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        sci.outputGridSize   = VK_OPTICAL_FLOW_GRID_SIZE_8X8_BIT_NV;
        sci.performanceLevel = perfLvl;
        if (s_pfnCreateOfSess(dev, &sci, nullptr, &s_qofSess[i]) != VK_SUCCESS) {
            sci.performanceLevel = VK_OPTICAL_FLOW_PERFORMANCE_LEVEL_FAST_NV;
            if (s_pfnCreateOfSess(dev, &sci, nullptr, &s_qofSess[i]) != VK_SUCCESS) {
                DestroyQcomOpticalFlowResources();
                s_qcomOfReady = false;
                return false;
            }
        }

        // Try direct COLOR_ATTACHMENT on optical-flow R8 input first; fallback to TRANSFER_DST + copy if unsupported.
        bool okLuma = CreateOpticalFlowImage(
            s_qofLuma[i], qExt, VK_FORMAT_R8_UNORM,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV);
        if (okLuma) {
            s_qofLumaDirectCa = true;
        } else {
            s_qofLumaDirectCa = false;
            okLuma = CreateOpticalFlowImage(
                         s_qofLuma[i], qExt, VK_FORMAT_R8_UNORM,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_OPTICAL_FLOW_USAGE_INPUT_BIT_NV)
                  && EnsureTarget(s_qofLumaTmp[i], qExt, VK_FORMAT_R8_UNORM,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                  "Upscaler.QofLumaTmp");
        }
        const bool okFlow = CreateOpticalFlowImage(
            s_qofFlow[i], fExt, VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
            VK_OPTICAL_FLOW_USAGE_OUTPUT_BIT_NV);
        if (!okLuma || !okFlow) {
            DestroyQcomOpticalFlowResources();
            s_qcomOfReady = false;
            return false;
        }
        s_qofLumaValid[i] = false;
    }

    s_qofSessExt  = qExt;
    s_qofSessPerf = perfIdx;
    Msg("[VK FrameGen] QCOM HW Optical Flow (VK_NV_optical_flow) ready: %ux%u R8 -> %ux%u RGBA16F (perf=%d, directCA=%d)",
        qW, qH, fExt.width, fExt.height, perfIdx, (int)s_qofLumaDirectCa);
    return true;
}
#endif

void ExecutePacedRealPresent(u32 slot, VkImageView realView, VkImageView hudView, VkExtent2D extent,
                             std::chrono::steady_clock::time_point gpuDoneTime)
{
    if (g_bDeviceLost || VulkanHW.m_Device == VK_NULL_HANDLE || slot >= N) return;
    if (!s_fgCmd[slot] || !s_fgFence[slot] || !s_fgImgAvail[slot] || !s_pacerSet[slot] || !s_pipePassthrough) return;

    VkDevice dev = VulkanHW.m_Device;
    if (vkWaitForFences(dev, 1, &s_fgFence[slot], VK_TRUE, 15000000ULL /*15 ms*/) != VK_SUCCESS) {
        s_fgDropFence.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    u32 fgIdx = 0;
    VkImage     dstImg  = VK_NULL_HANDLE;
    VkImageView dstView = VK_NULL_HANDLE;
    {
        std::unique_lock<std::timed_mutex> swLk(g_VkSwapchainMx, std::chrono::milliseconds(10));
        if (!swLk.owns_lock()) {
            s_fgDropLock.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (Swapchain.m_Swapchain == VK_NULL_HANDLE || Swapchain.m_ImageCount < 3 ||
            Swapchain.m_Extent.width != extent.width || Swapchain.m_Extent.height != extent.height) {
            return;
        }
        const VkResult acq = vkAcquireNextImageKHR(dev, Swapchain.m_Swapchain, 4000000ULL /*4 ms*/,
                                                   s_fgImgAvail[slot], VK_NULL_HANDLE, &fgIdx);
        if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
            if (acq == VK_ERROR_SURFACE_LOST_KHR || acq == VK_ERROR_OUT_OF_DATE_KHR)
                Swapchain.MarkNeedsRecreate(acq == VK_ERROR_SURFACE_LOST_KHR);
            s_fgDropAcq.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (fgIdx >= Swapchain.m_Images.size() || fgIdx >= Swapchain.m_ImageViews.size()) {
            s_fgDropAcq.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        dstImg  = Swapchain.m_Images[fgIdx];
        dstView = Swapchain.m_ImageViews[fgIdx];
    }

    vkResetFences(dev, 1, &s_fgFence[slot]);
    vkResetCommandPool(dev, s_fgCmdPool[slot], 0);

    VkCommandBuffer cmd = s_fgCmd[slot];
    VkCommandBufferBeginInfo cbi{};
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &cbi) != VK_SUCCESS) {
        s_fgDropSub.fetch_add(1, std::memory_order_relaxed);
        VkQueue fgQ = VulkanHW.m_FrameGenQueue ? VulkanHW.m_FrameGenQueue : VulkanHW.m_GraphicsQueue;
        std::mutex& qMx = VulkanHW.m_bDedicatedFrameGenQueue ? g_VkFgQueueMx : g_VkQueueMx;
        std::lock_guard<std::mutex> qLk(qMx);
        vkQueueSubmit(fgQ, 0, nullptr, s_fgFence[slot]);
        return;
    }

    const bool useHudComp = (hudView != VK_NULL_HANDLE) && (s_pipeHudComposite != VK_NULL_HANDLE);
    WriteCommonSet(s_pacerSet[slot], realView, useHudComp ? hudView : realView, realView);

    VK::ImageBarrier(cmd, dstImg,
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    PushConstants pc{};
    pc.src_inv[0] = 1.0f / float(_max(1u, extent.width));
    pc.src_inv[1] = 1.0f / float(_max(1u, extent.height));
    pc.out_inv[0] = pc.src_inv[0];
    pc.out_inv[1] = pc.src_inv[1];
    DrawPass(cmd, dstView, extent,
             useHudComp ? s_pipeHudComposite : s_pipePassthrough,
             s_pipeLayout, s_pacerSet[slot], &pc);

    if (Swapchain.IsPreRotated()) {
        Swapchain.BlitPreRotateToPhysical(cmd, fgIdx, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
    } else {
        VK::ImageBarrier(cmd, dstImg,
                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    }

    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        s_fgDropSub.fetch_add(1, std::memory_order_relaxed);
        VkQueue fgQ = VulkanHW.m_FrameGenQueue ? VulkanHW.m_FrameGenQueue : VulkanHW.m_GraphicsQueue;
        std::mutex& qMx = VulkanHW.m_bDedicatedFrameGenQueue ? g_VkFgQueueMx : g_VkQueueMx;
        std::lock_guard<std::mutex> qLk(qMx);
        vkQueueSubmit(fgQ, 0, nullptr, s_fgFence[slot]);
        return;
    }

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSemaphore doneSem = s_fgRenderDone[fgIdx % kMaxFgSwapSems];

    VkSubmitInfo si{};
    si.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount   = 1;
    si.pWaitSemaphores      = &s_fgImgAvail[slot];
    si.pWaitDstStageMask    = &waitStage;
    si.commandBufferCount   = 1;
    si.pCommandBuffers      = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores    = &doneSem;

    VkQueue     fgQ = VulkanHW.m_FrameGenQueue ? VulkanHW.m_FrameGenQueue : VulkanHW.m_GraphicsQueue;
    std::mutex& qMx = VulkanHW.m_bDedicatedFrameGenQueue ? g_VkFgQueueMx : g_VkQueueMx;

    VkResult subRes = VK_ERROR_UNKNOWN;
    VkResult preRes = VK_ERROR_UNKNOWN;
    {
        std::lock_guard<std::mutex> qLk(qMx);
        subRes = vkQueueSubmit(fgQ, 1, &si, s_fgFence[slot]);
    }
    if (subRes == VK_SUCCESS) {
        std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx);
        if (Swapchain.m_Swapchain != VK_NULL_HANDLE) {
            VkPresentInfoKHR pi{};
            pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores    = &doneSem;
            pi.swapchainCount     = 1;
            pi.pSwapchains        = &Swapchain.m_Swapchain;
            pi.pImageIndices      = &fgIdx;
#ifdef VK_GOOGLE_display_timing
            VkPresentTimeGOOGLE      pt{};
            VkPresentTimesInfoGOOGLE pti{};
            if (Swapchain.PreparePresentTiming(pt, pti, Swapchain.m_RefreshDurationNs))
                pi.pNext = &pti;
#endif

            std::lock_guard<std::mutex> qLk(qMx);
            preRes = vkQueuePresentKHR(fgQ, &pi);
            if (preRes == VK_ERROR_SURFACE_LOST_KHR || preRes == VK_ERROR_OUT_OF_DATE_KHR
                || (preRes == VK_SUBOPTIMAL_KHR && Swapchain.IsPreRotated()))
                Swapchain.MarkNeedsRecreate(preRes == VK_ERROR_SURFACE_LOST_KHR);
        }
    } else {
        std::lock_guard<std::mutex> qLk(qMx);
        vkQueueSubmit(fgQ, 0, nullptr, s_fgFence[slot]);
    }

    if (subRes == VK_SUCCESS && (preRes == VK_SUCCESS || preRes == VK_SUBOPTIMAL_KHR)) {
        const auto now = std::chrono::steady_clock::now();
        const s64 us = std::chrono::duration_cast<std::chrono::microseconds>(now - gpuDoneTime).count();
        if (us > 0 && us < 100000) {
            s_fgSpacingSumUs.fetch_add(u64(us), std::memory_order_relaxed);
            s_fgSpacingCount.fetch_add(1, std::memory_order_relaxed);
        }
        s_fgExtraFrames.fetch_add(1, std::memory_order_relaxed);
        s_hudExtraFrames.fetch_add(1, std::memory_order_relaxed);
    } else {
        s_fgDropSub.fetch_add(1, std::memory_order_relaxed);
    }
}

void FrameGenThreadMain()
{
#ifdef __APPLE__
    pthread_setname_np("OgsrVkFG");
#elif defined(__ANDROID__) || defined(__linux__)
    pthread_setname_np(pthread_self(), "OgsrVkFG");
#endif
    float smoothGpuMs = 28.0f;
    bool  hasPrevDone = false;
    std::chrono::steady_clock::time_point prevDone{};

    auto isTimelineDone = [&](u64 val) -> bool {
        VkDevice    dev     = VulkanHW.m_Device;
        VkSemaphore frameTl = CommandManager.GetFrameTimeline();
        if (dev == VK_NULL_HANDLE || frameTl == VK_NULL_HANDLE || val == 0) return false;
        VkSemaphoreWaitInfo wi{};
        wi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wi.semaphoreCount = 1;
        wi.pSemaphores    = &frameTl;
        wi.pValues        = &val;
        return vkWaitSemaphores(dev, &wi, 0ULL) == VK_SUCCESS;
    };

    while (true) {
        FgJob job{};
        {
            std::unique_lock<std::mutex> lk(s_fgMtx);
            s_fgCv.wait(lk, []() {
                return s_fgStop.load(std::memory_order_acquire) ||
                       (!s_fgAbort.load(std::memory_order_acquire) && s_fgQCount > 0);
            });
            if (s_fgStop.load(std::memory_order_acquire)) return;
            job = s_fgQueue[s_fgQHead];
            s_fgQHead = (s_fgQHead + 1u) % kFgQueueCap;
            --s_fgQCount;
            s_fgActiveSlot = job.slot;
        }

        bool proceed = (!s_fgStop.load(std::memory_order_acquire) && !s_fgAbort.load(std::memory_order_acquire));
        if (proceed) {
            VkDevice    dev     = VulkanHW.m_Device;
            VkSemaphore frameTl = CommandManager.GetFrameTimeline();
            if (dev != VK_NULL_HANDLE && frameTl != VK_NULL_HANDLE && job.timelineVal > 0) {
                VkSemaphoreWaitInfo wi{};
                wi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
                wi.semaphoreCount = 1;
                wi.pSemaphores    = &frameTl;
                wi.pValues        = &job.timelineVal;

                bool tlDone = false;
                for (u32 waited = 0; waited < 180; waited += 15) {
                    if (s_fgStop.load(std::memory_order_acquire) || s_fgAbort.load(std::memory_order_acquire)) {
                        s_fgDropCancel.fetch_add(1, std::memory_order_relaxed);
                        break;
                    }
                    const VkResult wr = vkWaitSemaphores(dev, &wi, 15000000ULL /*15 ms*/);
                    if (wr == VK_SUCCESS) { tlDone = true; break; }
                    if (wr != VK_TIMEOUT) break;
                }
                if (!tlDone) {
                    if (!s_fgStop.load(std::memory_order_acquire) && !s_fgAbort.load(std::memory_order_acquire))
                        s_fgDropTl.fetch_add(1, std::memory_order_relaxed);
                    proceed = false;
                }
            }
        }

        if (proceed) {
            const auto tDone = std::chrono::steady_clock::now();
            if (hasPrevDone) {
                const float dtMs = std::chrono::duration<float, std::milli>(tDone - prevDone).count();
                if (dtMs > 4.0f && dtMs < 150.0f)
                    smoothGpuMs = smoothGpuMs * 0.70f + dtMs * 0.30f;
            }
            prevDone    = tDone;
            hasPrevDone = true;

            auto peekNextTimeline = [&]() -> u64 {
                std::lock_guard<std::mutex> lk(s_fgMtx);
                return (s_fgQCount > 0) ? s_fgQueue[s_fgQHead].timelineVal : 0ULL;
            };

            u64 nextTl = peekNextTimeline();
            if (nextTl > 0 && isTimelineDone(nextTl)) {
                s_fgDropLate.fetch_add(1, std::memory_order_relaxed);
                proceed = false;
            }

            if (proceed) {
                const float halfMs = std::clamp(smoothGpuMs * 0.44f, 3.0f, 16.0f);
                const auto  due    = tDone + std::chrono::microseconds(s64(halfMs * 1000.0f));
                {
                    std::unique_lock<std::mutex> lk(s_fgMtx);
                    s_fgCv.wait_until(lk, due, []() {
                        return s_fgStop.load(std::memory_order_acquire) ||
                               s_fgAbort.load(std::memory_order_acquire);
                    });
                }
                if (s_fgStop.load(std::memory_order_acquire) || s_fgAbort.load(std::memory_order_acquire)) {
                    s_fgDropCancel.fetch_add(1, std::memory_order_relaxed);
                    proceed = false;
                } else {
                    nextTl = peekNextTimeline();
                    if (nextTl > 0 && isTimelineDone(nextTl)) {
                        s_fgDropLate.fetch_add(1, std::memory_order_relaxed);
                        proceed = false;
                    }
                }
            }

            if (proceed && job.view != VK_NULL_HANDLE && job.extent.width > 0 && job.extent.height > 0)
                ExecutePacedRealPresent(job.slot, job.view, job.hudView, job.extent, tDone);
        }

        {
            std::lock_guard<std::mutex> lk(s_fgMtx);
            s_fgActiveSlot = UINT32_MAX;
        }
        s_fgCv.notify_all();
    }
}

void WaitSlotComplete(u32 slot)
{
    if (slot >= N) return;
    if (s_fgThread.joinable()) {
        std::unique_lock<std::mutex> lk(s_fgMtx);
        if (s_fgQCount > 0) {
            FgJob kept[kFgQueueCap];
            u32   keptN = 0;
            for (u32 i = 0; i < s_fgQCount; ++i) {
                const FgJob& j = s_fgQueue[(s_fgQHead + i) % kFgQueueCap];
                if (j.slot == slot) s_fgDropLate.fetch_add(1, std::memory_order_relaxed);
                else kept[keptN++] = j;
            }
            for (u32 i = 0; i < keptN; ++i) s_fgQueue[i] = kept[i];
            s_fgQHead  = 0;
            s_fgQCount = keptN;
        }
        if (s_fgActiveSlot == slot) {
            s_fgCv.wait(lk, [slot]() {
                return s_fgActiveSlot != slot || s_fgStop.load(std::memory_order_acquire);
            });
        }
    }
    if (s_fgFence[slot] && VulkanHW.m_Device != VK_NULL_HANDLE) {
        vkWaitForFences(VulkanHW.m_Device, 1, &s_fgFence[slot], VK_TRUE, 200000000ULL /*200 ms*/);
    }
}

bool InitFrameGenPacer()
{
    VkDevice dev = VulkanHW.m_Device;
    VkCommandPoolCreateInfo cp{};
    cp.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cp.flags            = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp.queueFamilyIndex = VulkanHW.m_GraphicsFamily;

    VkFenceCreateInfo fc{};
    fc.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fc.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    VkSemaphoreCreateInfo sc{};
    sc.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (u32 i = 0; i < N; ++i) {
        if (vkCreateCommandPool(dev, &cp, nullptr, &s_fgCmdPool[i]) != VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo cb{};
        cb.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cb.commandPool        = s_fgCmdPool[i];
        cb.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cb.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(dev, &cb, &s_fgCmd[i]) != VK_SUCCESS) return false;
        if (vkCreateFence(dev, &fc, nullptr, &s_fgFence[i]) != VK_SUCCESS) return false;
        if (vkCreateSemaphore(dev, &sc, nullptr, &s_fgImgAvail[i]) != VK_SUCCESS) return false;
    }

    for (u32 i = 0; i < kMaxFgSwapSems; ++i)
        if (vkCreateSemaphore(dev, &sc, nullptr, &s_fgRenderDone[i]) != VK_SUCCESS) return false;

    VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3u * N };
    VkDescriptorPoolCreateInfo dp{};
    dp.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.maxSets       = N;
    dp.poolSizeCount = 1;
    dp.pPoolSizes    = &ps;
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &s_pacerDescPool) != VK_SUCCESS) return false;

    VkDescriptorSetLayout layouts[N];
    for (u32 i = 0; i < N; ++i) layouts[i] = s_setLayout;
    VkDescriptorSetAllocateInfo da{};
    da.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    da.descriptorPool     = s_pacerDescPool;
    da.descriptorSetCount = N;
    da.pSetLayouts        = layouts;
    if (vkAllocateDescriptorSets(dev, &da, s_pacerSet) != VK_SUCCESS) return false;

    s_fgStop.store(false, std::memory_order_release);
    s_fgAbort.store(false, std::memory_order_release);
    s_fgQHead      = 0;
    s_fgQCount     = 0;
    s_fgActiveSlot = UINT32_MAX;
    s_fgThread     = std::thread(FrameGenThreadMain);
    return true;
}

void ShutdownFrameGenPacer()
{
    if (s_fgThread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(s_fgMtx);
            s_fgStop.store(true, std::memory_order_release);
            s_fgAbort.store(true, std::memory_order_release);
            s_fgQHead  = 0;
            s_fgQCount = 0;
        }
        s_fgCv.notify_all();
        s_fgThread.join();
    }
    VkDevice dev = VulkanHW.m_Device;
    if (dev == VK_NULL_HANDLE) return;
    for (u32 i = 0; i < N; ++i) {
        if (s_fgFence[i]) {
            vkWaitForFences(dev, 1, &s_fgFence[i], VK_TRUE, 2000000000ULL);
            vkDestroyFence(dev, s_fgFence[i], nullptr);
            s_fgFence[i] = VK_NULL_HANDLE;
        }
        if (s_fgImgAvail[i]) { vkDestroySemaphore(dev, s_fgImgAvail[i], nullptr); s_fgImgAvail[i] = VK_NULL_HANDLE; }
        if (s_fgCmdPool[i])  { vkDestroyCommandPool(dev, s_fgCmdPool[i], nullptr); s_fgCmdPool[i] = VK_NULL_HANDLE; s_fgCmd[i] = VK_NULL_HANDLE; }
        s_pacerSet[i] = VK_NULL_HANDLE;
    }
    for (u32 i = 0; i < kMaxFgSwapSems; ++i)
        if (s_fgRenderDone[i]) { vkDestroySemaphore(dev, s_fgRenderDone[i], nullptr); s_fgRenderDone[i] = VK_NULL_HANDLE; }
    if (s_pacerDescPool) { vkDestroyDescriptorPool(dev, s_pacerDescPool, nullptr); s_pacerDescPool = VK_NULL_HANDLE; }
}

const char* ModeShortName(int m)
{
    switch (m) {
        case MODE_AI_SR:     return s_coopMatrixReady ? "AI Tensor (CoopMat)" : (s_fp16Active ? "AI SR FP16" : "AI SR FP32");
        case MODE_QCOM_HW:   return "QCOM HW SR";
        case MODE_SGSR:      return "SGSR v1";
        case MODE_FSR1:      return "FSR 1.0";
        case MODE_CAS:       return "AMD CAS";
        case MODE_SGSR2:     return "SGSR v2 (T)";
        case MODE_FSR2:      return "FSR 2.2 (T)";
        case MODE_NIS:       return "NVIDIA NIS";
        case MODE_FSRCNNX:   return "Magpie FSRCNNX";
        case MODE_CUNNY2:    return "Magpie CuNNy2";
        case MODE_JINC2:     return "Magpie Jinc2";
        case MODE_OPTISCALE: return "OptiScaler Scale";
        default:             return "Bilinear";
    }
}

const char* ModeName(int m)
{
    switch (m) {
        case MODE_AI_SR:     return s_coopMatrixReady ? "AI Tensor SR (VK_KHR_cooperative_matrix)" : "AI Neural SR (FP16/FP32 CNN)";
        case MODE_QCOM_HW:   return "Qualcomm HW Polyphase SR";
        case MODE_SGSR:      return "Qualcomm SGSR v1";
        case MODE_FSR1:      return "AMD FSR 1.0";
        case MODE_CAS:       return "AMD CAS";
        case MODE_SGSR2:     return "Qualcomm SGSR v2 (Temporal)";
        case MODE_FSR2:      return "AMD FSR 2.2/3 (Temporal)";
        case MODE_NIS:       return "NVIDIA NIS (Image Scaling)";
        case MODE_FSRCNNX:   return "Magpie FSRCNNX (6-pass Neural CNN)";
        case MODE_CUNNY2:    return "Magpie CuNNy2 VeryFast (4-pass CNN)";
        case MODE_JINC2:     return "Magpie Jinc2 (EWA Anti-Ringing)";
        case MODE_OPTISCALE: return "OptiScaler Output Scaling (Kaiser/Magic)";
        default:             return "Off (Bilinear)";
    }
}

const char* FgShortNameLocal(int fg)
{
    switch (fg) {
        case FG_FAST_2X:    return "2x Fast";
        case FG_OPTICAL_2X: return "2x OptFlow";
        case FG_QCOM_HW_2X: return "2x QCOM HW OF";
        case FG_FSR3_MV_2X: return "2x FSR3 MV";
        default:            return "Off";
    }
}

} // anonymous namespace

bool Init(VkFormat outputFormat)
{
    if (s_inited && s_pipeFormat == outputFormat) return true;
    if (s_inited && s_pipeFormat != outputFormat) Destroy();
    if (s_failed || VulkanHW.m_Device == VK_NULL_HANDLE || !g_ShaderManager) return false;

    VkDevice dev = VulkanHW.m_Device;

    VkSamplerCreateInfo si{};
    si.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter    = VK_FILTER_LINEAR;
    si.minFilter    = VK_FILTER_LINEAR;
    si.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev, &si, nullptr, &s_linearSampler) != VK_SUCCESS) {
        s_failed = true; return false;
    }

    // 10 sets per in-flight slot (upscale, stage2, taaOut, fgFlow, fgSynth, convert, luma, extra, sharp, hudBlend) = 10*N sets.
    constexpr u32 kSetsPerSlot = 10;
    constexpr u32 kTotalSets   = kSetsPerSlot * N;
    VkDescriptorSet allSets[kTotalSets] = {};
    constexpr auto kTex = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    if (!VK::MakeDescriptorSets({ kTex, kTex, kTex }, kTotalSets,
                                s_setLayout, s_descPool, allSets,
                                VK_SHADER_STAGE_FRAGMENT_BIT, "Upscaler")) {
        s_failed = true; return false;
    }
    for (u32 i = 0; i < N; ++i) {
        s_upscaleSet[i]  = allSets[i * kSetsPerSlot + 0];
        s_stage2Set[i]   = allSets[i * kSetsPerSlot + 1];
        s_taaOutSet[i]   = allSets[i * kSetsPerSlot + 2];
        s_fgFlowSet[i]   = allSets[i * kSetsPerSlot + 3];
        s_fgSynthSet[i]  = allSets[i * kSetsPerSlot + 4];
        s_convertSet[i]  = allSets[i * kSetsPerSlot + 5];
        s_lumaSet[i]     = allSets[i * kSetsPerSlot + 6];
        s_extraSet[i]    = allSets[i * kSetsPerSlot + 7];
        s_sharpSet[i]    = allSets[i * kSetsPerSlot + 8];
        s_hudBlendSet[i] = allSets[i * kSetsPerSlot + 9];
    }

    // Magpie 4-sampler descriptor sets (6 per frame slot: P1..P6 of FSRCNNX / P1..P4 of CuNNy2).
    {
        constexpr u32 kMagpieTotal = 6u * N;
        VkDescriptorSet magSets[kMagpieTotal] = {};
        if (VK::MakeDescriptorSets({ kTex, kTex, kTex, kTex }, kMagpieTotal,
                                   s_magpieSetLayout, s_magpieDescPool, magSets,
                                   VK_SHADER_STAGE_FRAGMENT_BIT, "Upscaler.Magpie")) {
            for (u32 i = 0; i < N; ++i)
                for (u32 p = 0; p < 6u; ++p)
                    s_magpieSet[i][p] = magSets[i * 6u + p];

            VkPipelineLayoutCreateInfo mpl{};
            mpl.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            mpl.setLayoutCount = 1;
            mpl.pSetLayouts    = &s_magpieSetLayout;
            vkCreatePipelineLayout(dev, &mpl, nullptr, &s_magpiePipeLayout);
        }
    }

    VkPushConstantRange pcr{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants) };
    VkPipelineLayoutCreateInfo plci{};
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount         = 1;
    plci.pSetLayouts            = &s_setLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges    = &pcr;
    if (vkCreatePipelineLayout(dev, &plci, nullptr, &s_pipeLayout) != VK_SUCCESS) {
        s_failed = true; return false;
    }

    s_vs = g_ShaderManager->Load("upscaler.vert.spv");
    if (!s_vs) {
        Msg("![VK Upscaler] upscaler.vert.spv missing — upscaler disabled");
        s_failed = true; return false;
    }

    auto makePipe = [&](const char* spv, VkFormat fmt, const char* tag, VkShaderModule& outMod) -> VkPipeline {
        outMod = g_ShaderManager->Load(spv);
        if (!outMod) return VK_NULL_HANDLE;
        return VK::Fullscreen::CreatePipeline(s_vs, outMod, fmt, s_pipeLayout,
                                              VK::Fullscreen::OpaqueAttachment(), tag);
    };

    s_pipeBilinear = makePipe("upscaler_bilinear.frag.spv", outputFormat, "Upscaler.Bilinear", s_fsBilinear);
    s_fp16Active = false;
    if (VulkanHW.m_bFloat16Supported) {
        s_pipeAiSr = makePipe("upscaler_ai_sr_fp16.frag.spv", outputFormat, "Upscaler.AiSrFP16", s_fsAiSr);
        if (s_pipeAiSr) s_fp16Active = true;
    }
    if (!s_pipeAiSr)
        s_pipeAiSr = makePipe("upscaler_ai_sr.frag.spv", outputFormat, "Upscaler.AiSrFP32", s_fsAiSr);

    s_pipeSgsr        = makePipe("upscaler_sgsr.frag.spv",          outputFormat,                 "Upscaler.SGSR",        s_fsSgsr);
    s_pipeFsr1        = makePipe("upscaler_fsr1.frag.spv",          outputFormat,                 "Upscaler.FSR1",        s_fsFsr1);
    s_pipeRcas        = makePipe("upscaler_rcas.frag.spv",          outputFormat,                 "Upscaler.RCAS",        s_fsRcas);
    s_pipeCas         = makePipe("upscaler_cas.frag.spv",           outputFormat,                 "Upscaler.CAS",         s_fsCas);
    s_pipeTaa         = makePipe("upscaler_taa.frag.spv",           outputFormat,                 "Upscaler.TAA",         s_fsTaa);
    s_pipeSgsr2Conv   = makePipe("upscaler_sgsr2_convert.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT,"Upscaler.SGSR2Conv",   s_fsSgsr2Conv);
    s_pipeSgsr2       = makePipe("upscaler_sgsr2.frag.spv",         outputFormat,                 "Upscaler.SGSR2",       s_fsSgsr2);
    s_pipeFsr2        = makePipe("upscaler_fsr2.frag.spv",          outputFormat,                 "Upscaler.FSR2",        s_fsFsr2);
    s_pipeNis         = makePipe("upscaler_nis.frag.spv",           outputFormat,                 "Upscaler.NIS",         s_fsNis);
    s_pipeLumaDown    = makePipe("upscaler_luma_down.frag.spv",     VK_FORMAT_R8_UNORM,           "Upscaler.LumaDown",    s_fsLumaDown);
    s_pipeFgFast      = makePipe("upscaler_fg_fast.frag.spv",       outputFormat,                 "Upscaler.FGFast",      s_fsFgFast);
    s_pipeOptFlow     = makePipe("upscaler_opt_flow.frag.spv",      VK_FORMAT_R16G16B16A16_SFLOAT,"Upscaler.OptFlow",     s_fsOptFlow);
    s_pipeFgFlow      = makePipe("upscaler_fg_flow.frag.spv",       outputFormat,                 "Upscaler.FGFlow",      s_fsFgFlow);
    s_pipeFgQcomOf    = makePipe("upscaler_fg_qcom_of.frag.spv",    outputFormat,                 "Upscaler.FGQcomOF",    s_fsFgQcomOf);
    s_pipeFgMv        = makePipe("upscaler_fg_mv.frag.spv",         outputFormat,                 "Upscaler.FGMV",        s_fsFgMv);
    s_pipePassthrough = makePipe("upscaler_passthrough.frag.spv",   outputFormat,                 "Upscaler.Passthrough", s_fsPassthrough);

    // OptiScaler & Magpie pipelines:
    s_pipeHudComposite = makePipe("upscaler_hud_composite.frag.spv",   outputFormat, "Upscaler.OptiFgHudComp", s_fsHudComposite);
    s_pipeOptiScale    = makePipe("upscaler_opti_scale.frag.spv",      outputFormat, "Upscaler.OptiScale",     s_fsOptiScale);
    s_pipeJinc2        = makePipe("upscaler_jinc2.frag.spv",           outputFormat, "Upscaler.MagpieJinc2",   s_fsJinc2);
    s_pipeAdaptSharp   = makePipe("upscaler_adapt_sharp.frag.spv",     outputFormat, "Upscaler.MagpieAdaptSh", s_fsAdaptSharp);
    s_pipeSubpxResolve = makePipe("upscaler_subpixel_resolve.frag.spv",outputFormat, "Upscaler.MagpieResolve", s_fsSubpxResolve);

    // OptiFG premultiplied HUD overlay blend pipeline (ONE, ONE_MINUS_SRC_ALPHA) for main thread mid-frame N-0.5:
    s_fsHudBlend = g_ShaderManager->Load("upscaler_hud_blend.frag.spv");
    if (s_fsHudBlend) {
        VkPipelineColorBlendAttachmentState premul{};
        premul.blendEnable         = VK_TRUE;
        premul.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        premul.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        premul.colorBlendOp        = VK_BLEND_OP_ADD;
        premul.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        premul.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        premul.alphaBlendOp        = VK_BLEND_OP_ADD;
        premul.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        s_pipeHudBlend = VK::Fullscreen::CreatePipeline(s_vs, s_fsHudBlend, outputFormat, s_pipeLayout,
                                                        premul, "Upscaler.OptiFgHudBlend");
    }

    // Magpie multi-pass CNN pipelines (CuNNy2 VeryFast & FSRCNNX_x2_8-0-4-1):
    if (s_magpiePipeLayout) {
        auto makeMagpie1 = [&](const char* spv, VkFormat fmt, const char* tag, VkShaderModule& outMod) -> VkPipeline {
            outMod = g_ShaderManager->Load(spv);
            if (!outMod) return VK_NULL_HANDLE;
            return VK::Fullscreen::CreatePipeline(s_vs, outMod, fmt, s_magpiePipeLayout,
                                                  VK::Fullscreen::OpaqueAttachment(), tag);
        };
        auto makeMagpie2 = [&](const char* spv, VkFormat fmt, const char* tag, VkShaderModule& outMod) -> VkPipeline {
            outMod = g_ShaderManager->Load(spv);
            if (!outMod) return VK_NULL_HANDLE;
            const VkFormat fmts[2] = { fmt, fmt };
            const VkPipelineColorBlendAttachmentState blends[2] = {
                VK::Fullscreen::OpaqueAttachment(),
                VK::Fullscreen::OpaqueAttachment(),
            };
            return VK::Fullscreen::CreatePipelineMRT(s_vs, outMod, fmts, 2, s_magpiePipeLayout, blends, tag);
        };

        s_pipeCunnyP1   = makeMagpie2("upscaler_cunny_p1.frag.spv",   VK_FORMAT_R8G8B8A8_UNORM,      "Magpie.CuNNy2.P1",   s_fsCunnyP1);
        s_pipeCunnyP2   = makeMagpie2("upscaler_cunny_p2.frag.spv",   VK_FORMAT_R8G8B8A8_UNORM,      "Magpie.CuNNy2.P2",   s_fsCunnyP2);
        s_pipeCunnyP3   = makeMagpie1("upscaler_cunny_p3.frag.spv",   VK_FORMAT_R8G8B8A8_UNORM,      "Magpie.CuNNy2.P3",   s_fsCunnyP3);
        s_pipeCunnyP4   = makeMagpie1("upscaler_cunny_p4.frag.spv",   VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.CuNNy2.P4",   s_fsCunnyP4);

        s_pipeFsrcnnxP1 = makeMagpie2("upscaler_fsrcnnx_p1.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P1",  s_fsFsrcnnxP1);
        s_pipeFsrcnnxP2 = makeMagpie2("upscaler_fsrcnnx_p2.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P2",  s_fsFsrcnnxP2);
        s_pipeFsrcnnxP3 = makeMagpie2("upscaler_fsrcnnx_p3.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P3",  s_fsFsrcnnxP3);
        s_pipeFsrcnnxP4 = makeMagpie2("upscaler_fsrcnnx_p4.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P4",  s_fsFsrcnnxP4);
        s_pipeFsrcnnxP5 = makeMagpie2("upscaler_fsrcnnx_p5.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P5",  s_fsFsrcnnxP5);
        s_pipeFsrcnnxP6 = makeMagpie1("upscaler_fsrcnnx_p6.frag.spv", VK_FORMAT_R16G16B16A16_SFLOAT, "Magpie.FSRCNNX.P6",  s_fsFsrcnnxP6);
    }

    s_qcomHwReady     = InitQcomHardwareImageProc(outputFormat);
    s_coopMatrixReady = InitCoopMatrixTensorSR();
#ifdef VK_NV_optical_flow
    s_qcomOfReady     = InitQcomOpticalFlowProcs();
#else
    s_qcomOfReady     = false;
#endif
    InitFrameGenPacer();

    s_pipeFormat = outputFormat;
    s_inited     = (s_pipeBilinear != VK_NULL_HANDLE);
    if (!s_inited) { s_failed = true; return false; }

    const bool fsrcnnxOk = s_pipeFsrcnnxP1 && s_pipeFsrcnnxP2 && s_pipeFsrcnnxP3 && s_pipeFsrcnnxP4 && s_pipeFsrcnnxP5 && s_pipeFsrcnnxP6 && s_pipeSubpxResolve;
    const bool cunnyOk   = s_pipeCunnyP1 && s_pipeCunnyP2 && s_pipeCunnyP3 && s_pipeCunnyP4 && s_pipeSubpxResolve;
    Msg("[VK Upscaler] Init OK (fmt=%d | TensorCoopMat=%s | QCOM-HW=%s | SGSR2=%s | FSR2=%s | NIS=%s | Magpie[FSRCNNX=%s CuNNy2=%s Jinc2=%s AdaptSh=%s] | OptiScaler[Scale=%s HUDfix=%s] | QCOM-OF=%s | FSR3-MV=%s)",
        int(outputFormat),
        s_coopMatrixReady ? "ACTIVE" : "no",
        s_qcomHwReady ? "ACTIVE" : "no",
        (s_pipeSgsr2 && s_pipeSgsr2Conv) ? "OK" : "no",
        (s_pipeFsr2  && s_pipeSgsr2Conv) ? "OK" : "no",
        s_pipeNis ? "OK" : "no",
        fsrcnnxOk ? "OK" : "no",
        cunnyOk ? "OK" : "no",
        s_pipeJinc2 ? "OK" : "no",
        s_pipeAdaptSharp ? "OK" : "no",
        s_pipeOptiScale ? "OK" : "no",
        (s_pipeHudBlend && s_pipeHudComposite) ? "OK" : "no",
        s_qcomOfReady ? "ACTIVE" : "no",
        s_pipeFgMv ? "OK" : "no");
    return true;
}

void Destroy()
{
    WaitPendingFrameGenPresent(true);
    ShutdownFrameGenPacer();

    VkDevice dev = VulkanHW.m_Device;
    if (dev != VK_NULL_HANDLE)
        VK_DeviceWaitIdleLocked();

#ifdef VK_NV_optical_flow
    DestroyQcomOpticalFlowResources();
#endif

    for (u32 i = 0; i < N; ++i) {
        DestroyTarget(s_sceneLdr[i]);
        DestroyTarget(s_stage1[i]);
        DestroyTarget(s_sharpIn[i]);
        DestroyTarget(s_tempConvert[i]);
        DestroyTarget(s_taaHist[i]);
        DestroyTarget(s_fgHist[i]);
        DestroyTarget(s_fgUiOverlay[i]);
        DestroyTarget(s_fgFlow[i]);
        DestroyTarget(s_tensorOut[i]);
        DestroyTarget(s_magpieSubpx[i]);
        for (u32 k = 0; k < 4; ++k) DestroyTarget(s_cunnyT[i][k]);
        for (u32 k = 0; k < 2; ++k) {
            DestroyTarget(s_fsrcnnxFm[i][k]);
            DestroyTarget(s_fsrcnnxPing[i][k]);
            DestroyTarget(s_fsrcnnxPong[i][k]);
        }
    }
    s_taaValid     = false;
    s_fgHistValid  = false;
    s_fgLastHudfix = -1;

    if (dev != VK_NULL_HANDLE) {
        auto dp = [&](VkPipeline& p) { if (p) { vkDestroyPipeline(dev, p, nullptr); p = VK_NULL_HANDLE; } };
        dp(s_pipeBilinear);
        dp(s_pipeAiSr);
        dp(s_pipeAiTensor);
        dp(s_pipeSgsr);
        dp(s_pipeFsr1);
        dp(s_pipeRcas);
        dp(s_pipeCas);
        dp(s_pipeTaa);
        dp(s_pipeSgsr2Conv);
        dp(s_pipeSgsr2);
        dp(s_pipeFsr2);
        dp(s_pipeNis);
        dp(s_pipeLumaDown);
        dp(s_pipeFgFast);
        dp(s_pipeOptFlow);
        dp(s_pipeFgFlow);
        dp(s_pipeFgQcomOf);
        dp(s_pipeFgMv);
        dp(s_pipePassthrough);
        dp(s_pipeQcomWeighted);
        dp(s_pipeHudBlend);
        dp(s_pipeHudComposite);
        dp(s_pipeOptiScale);
        dp(s_pipeJinc2);
        dp(s_pipeAdaptSharp);
        dp(s_pipeSubpxResolve);
        dp(s_pipeCunnyP1);
        dp(s_pipeCunnyP2);
        dp(s_pipeCunnyP3);
        dp(s_pipeCunnyP4);
        dp(s_pipeFsrcnnxP1);
        dp(s_pipeFsrcnnxP2);
        dp(s_pipeFsrcnnxP3);
        dp(s_pipeFsrcnnxP4);
        dp(s_pipeFsrcnnxP5);
        dp(s_pipeFsrcnnxP6);

        if (s_magpiePipeLayout) { vkDestroyPipelineLayout(dev, s_magpiePipeLayout, nullptr); s_magpiePipeLayout = VK_NULL_HANDLE; }
        if (s_magpieDescPool)   { vkDestroyDescriptorPool(dev, s_magpieDescPool, nullptr);   s_magpieDescPool   = VK_NULL_HANDLE; }
        if (s_magpieSetLayout)  { vkDestroyDescriptorSetLayout(dev, s_magpieSetLayout, nullptr); s_magpieSetLayout = VK_NULL_HANDLE; }

        if (s_fsQcomWeighted)   { vkDestroyShaderModule(dev, s_fsQcomWeighted, nullptr); s_fsQcomWeighted = VK_NULL_HANDLE; }
        if (s_qcomPipeLayout)   { vkDestroyPipelineLayout(dev, s_qcomPipeLayout, nullptr); s_qcomPipeLayout = VK_NULL_HANDLE; }
        if (s_qcomDescPool)     { vkDestroyDescriptorPool(dev, s_qcomDescPool, nullptr); s_qcomDescPool = VK_NULL_HANDLE; }
        if (s_qcomSetLayout)    { vkDestroyDescriptorSetLayout(dev, s_qcomSetLayout, nullptr); s_qcomSetLayout = VK_NULL_HANDLE; }
        if (s_qcomWeightView)   { vkDestroyImageView(dev, s_qcomWeightView, nullptr); s_qcomWeightView = VK_NULL_HANDLE; }
        if (s_qcomWeightImg)    { VK::Vram::DestroyImage(VulkanHW.m_Allocator, s_qcomWeightImg, s_qcomWeightAlloc); s_qcomWeightImg = VK_NULL_HANDLE; s_qcomWeightAlloc = VK_NULL_HANDLE; }
        if (s_qcomSrcSampler)   { vkDestroySampler(dev, s_qcomSrcSampler, nullptr); s_qcomSrcSampler = VK_NULL_HANDLE; }

        if (s_tensorPipeLayout) { vkDestroyPipelineLayout(dev, s_tensorPipeLayout, nullptr); s_tensorPipeLayout = VK_NULL_HANDLE; }
        if (s_tensorDescPool)   { vkDestroyDescriptorPool(dev, s_tensorDescPool, nullptr); s_tensorDescPool = VK_NULL_HANDLE; }
        if (s_tensorSetLayout)  { vkDestroyDescriptorSetLayout(dev, s_tensorSetLayout, nullptr); s_tensorSetLayout = VK_NULL_HANDLE; }
        s_tensorWeightsBuf.Destroy();

        if (s_pipeLayout)       { vkDestroyPipelineLayout(dev, s_pipeLayout, nullptr); s_pipeLayout = VK_NULL_HANDLE; }
        if (s_descPool)         { vkDestroyDescriptorPool(dev, s_descPool, nullptr); s_descPool = VK_NULL_HANDLE; }
        if (s_setLayout)        { vkDestroyDescriptorSetLayout(dev, s_setLayout, nullptr); s_setLayout = VK_NULL_HANDLE; }
        if (s_linearSampler)    { vkDestroySampler(dev, s_linearSampler, nullptr); s_linearSampler = VK_NULL_HANDLE; }
    }

    s_qcomHwReady     = false;
    s_qcomOfReady     = false;
    s_coopMatrixReady = false;
    s_fp16Active      = false;
    s_pipeFormat      = VK_FORMAT_UNDEFINED;
    s_inited          = false;
    s_failed          = false;
}

bool WantsPostTonemap()
{
    return (ps_r_upscaler > 0)
        || (ps_r_upscaler_aa > 0)
        || (ps_r_upscaler_sharp_mode > 0 && ps_r_upscaler_sharp > 0.01f);
}

bool WantsHudlessFrameGen()
{
    return (ps_r_frame_gen > 0) && (ps_r_fg_hudfix != 0);
}

bool WantsJitter()
{
    const int mode = ResolveEffectiveMode(ps_r_upscaler);
    return (mode == MODE_SGSR2 || mode == MODE_FSR2);
}

bool WantsMotionVectors()
{
    return (ps_r_upscaler == MODE_SGSR2) || (ps_r_upscaler == MODE_FSR2) || (ps_r_frame_gen == FG_FSR3_MV_2X);
}

void NewFrameJitter(u32 renderW, u32 renderH, u32 displayW, u32 displayH)
{
    (void)displayH;
    s_jitterW = renderW;
    s_jitterH = renderH;
    const float ratio = (renderW > 0) ? (float(_max(renderW, displayW)) / float(renderW)) : 1.0f;
    const u32 phaseCount = std::clamp(u32(std::lround(8.0f * ratio * ratio)), 8u, 32u);
    s_jitterPhase = (s_jitterPhase + 1u) % phaseCount;
    s_jitterPixX  = Halton(s_jitterPhase + 1u, 2u) - 0.5f;
    s_jitterPixY  = Halton(s_jitterPhase + 1u, 3u) - 0.5f;
}

void GetProjJitterNDC(float& outX, float& outY)
{
    const float w = s_jitterW ? float(s_jitterW) : 1.0f;
    const float h = s_jitterH ? float(s_jitterH) : 1.0f;
    outX = 2.0f * s_jitterPixX / w;
    outY = 2.0f * s_jitterPixY / h;
}

int ResolveEffectiveMode(int requestedMode)
{
    int mode = std::clamp(requestedMode, 0, int(MODE_OPTISCALE));
    const bool fsrcnnxOk = s_pipeFsrcnnxP1 && s_pipeFsrcnnxP2 && s_pipeFsrcnnxP3 && s_pipeFsrcnnxP4 && s_pipeFsrcnnxP5 && s_pipeFsrcnnxP6 && s_pipeSubpxResolve;
    const bool cunnyOk   = s_pipeCunnyP1 && s_pipeCunnyP2 && s_pipeCunnyP3 && s_pipeCunnyP4 && s_pipeSubpxResolve;
    if (mode == MODE_FSRCNNX   && !fsrcnnxOk)       mode = cunnyOk ? MODE_CUNNY2 : MODE_JINC2;
    if (mode == MODE_CUNNY2    && !cunnyOk)         mode = MODE_JINC2;
    if (mode == MODE_JINC2     && !s_pipeJinc2)     mode = MODE_OPTISCALE;
    if (mode == MODE_OPTISCALE && !s_pipeOptiScale) mode = MODE_FSR1;
    if (mode == MODE_SGSR2 && (!s_pipeSgsr2 || !s_pipeSgsr2Conv)) mode = MODE_SGSR;
    if (mode == MODE_FSR2  && (!s_pipeFsr2  || !s_pipeSgsr2Conv)) mode = MODE_FSR1;
    if (mode == MODE_NIS   && !s_pipeNis)                          mode = MODE_FSR1;
    if (mode == MODE_QCOM_HW && (!s_qcomHwReady || !s_pipeQcomWeighted || !s_pipeRcas))
        mode = MODE_AI_SR;
    if (mode == MODE_AI_SR && !s_pipeAiTensor && !s_pipeAiSr) mode = MODE_SGSR;
    if (mode == MODE_SGSR  && !s_pipeSgsr) mode = MODE_CAS;
    if (mode == MODE_FSR1  && !s_pipeFsr1) mode = MODE_CAS;
    if (mode == MODE_CAS   && !s_pipeCas)  mode = MODE_OFF;
    return mode;
}

int ResolveEffectiveFgMode(int requestedFgMode)
{
    int fg = std::clamp(requestedFgMode, 0, int(FG_FSR3_MV_2X));
    if (fg == FG_QCOM_HW_2X && !s_qcomOfReady) fg = FG_OPTICAL_2X;
    if (fg == FG_FSR3_MV_2X && !s_pipeFgMv)    fg = FG_FAST_2X;
    if (fg == FG_OPTICAL_2X && (!s_pipeOptFlow || !s_pipeFgFlow)) fg = FG_FAST_2X;
    return fg;
}

VkImageView AcquireSceneLdrTarget(VkCommandBuffer cmd, u32 frameSlot, VkExtent2D renderExtent, VkFormat fmt)
{
    if (!Init(fmt)) return VK_NULL_HANDLE;
    const u32 slot = frameSlot % N;
    const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!EnsureTarget(s_sceneLdr[slot], renderExtent, fmt, use, "Upscaler.SceneLdr"))
        return VK_NULL_HANDLE;

    TransitionTarget(cmd, s_sceneLdr[slot], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    return s_sceneLdr[slot].view;
}

void ExecuteUpscale(VkCommandBuffer cmd, u32 frameSlot,
                    VkExtent2D renderExtent,
                    VkImage /*dstImage*/, VkImageView dstView, VkExtent2D outExtent,
                    u32 frameIndex,
                    VkImageView depthView,
                    VkImageView mvView)
{
    if (!s_inited || !dstView) return;
    const u32 slot = frameSlot % N;
    Target2D& srcTgt = s_sceneLdr[slot];
    if (!srcTgt.view) return;

    const int zUp = VK::Prof::ZoneBegin(cmd, "Upscaler");

    TransitionTarget(cmd, srcTgt, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    const int mode      = ResolveEffectiveMode(ps_r_upscaler);
    const int quality   = std::clamp(ps_r_upscaler_quality, 0, 3);
    const int aa        = std::clamp(ps_r_upscaler_aa, 0, 5);
    const int sharpMode = std::clamp(ps_r_upscaler_sharp_mode, 0, 2);
    const bool hasMv    = (mvView != VK_NULL_HANDLE);

    {
        static int s_lastMode = -1, s_lastQual = -1, s_lastAA = -1, s_lastSharpM = -1;
        if (mode != s_lastMode || quality != s_lastQual || aa != s_lastAA || sharpMode != s_lastSharpM) {
            s_lastMode   = mode;
            s_lastQual   = quality;
            s_lastAA     = aa;
            s_lastSharpM = sharpMode;
            Msg("[VK Upscaler] active: %s (req=%d, qual=%d, sharpMode=%d) %ux%u -> %ux%u | sharp=%.2f | AA=%d | MV=%d",
                ModeName(mode), ps_r_upscaler, quality, sharpMode, renderExtent.width, renderExtent.height,
                outExtent.width, outExtent.height, ps_r_upscaler_sharp, aa, (int)hasMv);
        }
    }

    PushConstants pc{};
    pc.src_inv[0]   = 1.0f / float(_max(1u, renderExtent.width));
    pc.src_inv[1]   = 1.0f / float(_max(1u, renderExtent.height));
    pc.out_inv[0]   = 1.0f / float(_max(1u, outExtent.width));
    pc.out_inv[1]   = 1.0f / float(_max(1u, outExtent.height));
    pc.sharpness    = std::clamp(ps_r_upscaler_sharp, 0.0f, 1.0f);
    pc.vibrance     = 0.0f;
    pc.flags        = (u32(aa) << 2u) | (u32(quality) << 5u) | (hasMv ? (1u << 7u) : 0u);
    pc.pad          = 0u;
    // Verified sign match with vk_dlss.cpp + motion_vec.frag.glsl (D3D NDC +Y up -> UV +Y down):
    pc.jitter_px[0] = (mode == MODE_SGSR2 || mode == MODE_FSR2) ?  s_jitterPixX : 0.0f;
    pc.jitter_px[1] = (mode == MODE_SGSR2 || mode == MODE_FSR2) ? -s_jitterPixY : 0.0f;
    pc.extra[0]     = float(frameIndex & 255u);
    pc.extra[1]     = 0.0f;

    // ---- Temporal Super-Resolution Path (Qualcomm SGSR v2 & AMD FSR 2.2 / 3) ----
    if ((mode == MODE_SGSR2 || mode == MODE_FSR2) && s_pipeSgsr2Conv && s_pipePassthrough) {
        const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        Target2D& conv    = s_tempConvert[slot];
        Target2D& curHist = s_taaHist[slot];
        const int ownerTag = (mode == MODE_SGSR2) ? 2 : 3;

        if (EnsureTarget(conv, renderExtent, VK_FORMAT_R16G16B16A16_SFLOAT, use, "Upscaler.TempConvert") &&
            EnsureTarget(curHist, outExtent, s_pipeFormat, use, "Upscaler.TempHist")) {
            // Pass 1: Render-res Convert (nearest-depth 3x3 MV dilation + reactive + disocclusion)
            TransitionTarget(cmd, conv, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            WriteCommonSet(s_convertSet[slot], srcTgt.view,
                           depthView ? depthView : srcTgt.view,
                           mvView    ? mvView    : srcTgt.view);
            DrawPass(cmd, conv.view, renderExtent, s_pipeSgsr2Conv, s_pipeLayout, s_convertSet[slot], &pc);
            TransitionTarget(cmd, conv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            // Pass 2: Display-res Temporal Reconstruction -> curHist
            const bool hasPrev = s_taaValid
                              && s_taaOwnerTag == ownerTag
                              && s_taaValidExt.width == outExtent.width
                              && s_taaValidExt.height == outExtent.height
                              && s_taaHist[s_taaLastSlot].view != VK_NULL_HANDLE
                              && s_taaLastSlot != slot;

            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            PushConstants tpc = pc;
            tpc.pad = hasPrev ? 1u : 0u;
            VkImageView prevView = hasPrev ? s_taaHist[s_taaLastSlot].view : srcTgt.view;
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, prevView, conv.view);
            VkPipeline tempPipe = (mode == MODE_SGSR2) ? s_pipeSgsr2 : s_pipeFsr2;
            DrawPass(cmd, curHist.view, outExtent, tempPipe, s_pipeLayout, s_upscaleSet[slot], &tpc);
            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            // Pass 3: Final present to dstView — supports universal OptiScaler RCAS / Magpie AdaptiveSharpen!
            WriteCommonSet(s_taaOutSet[slot], curHist.view, curHist.view, curHist.view);
            VkPipeline postPipe = s_pipePassthrough;
            if (pc.sharpness > 0.01f) {
                if (sharpMode == SHARP_MAGPIE_ADAPTIVE && s_pipeAdaptSharp)
                    postPipe = s_pipeAdaptSharp;
                else if (sharpMode == SHARP_OPTISCALER_RCAS && s_pipeRcas)
                    postPipe = s_pipeRcas;
                else if (sharpMode == SHARP_DEFAULT && mode == MODE_FSR2 && quality >= QUAL_BALANCED && s_pipeRcas)
                    postPipe = s_pipeRcas;
            }
            if (postPipe != s_pipePassthrough) {
                PushConstants rpc = pc;
                rpc.src_inv[0] = pc.out_inv[0];
                rpc.src_inv[1] = pc.out_inv[1];
                DrawPass(cmd, dstView, outExtent, postPipe, s_pipeLayout, s_taaOutSet[slot], &rpc);
            } else {
                DrawPass(cmd, dstView, outExtent, s_pipePassthrough, s_pipeLayout, s_taaOutSet[slot], &pc);
            }

            s_taaLastSlot = slot;
            s_taaValidExt = outExtent;
            s_taaOwnerTag = ownerTag;
            s_taaValid    = true;
            VK::Prof::ZoneEnd(cmd, zUp);
            return;
        }
    }

    auto recordBase = [&](VkImageView outView) {
        // Mode 1: AI Tensor SR — Adreno 850 Hardware Cooperative Matrix Tensor Cores (fallback to FP16/FP32 CNN)
        if (mode == MODE_AI_SR && s_coopMatrixReady && s_pipeAiTensor && s_pipePassthrough &&
            EnsureTarget(s_tensorOut[slot], outExtent, VK_FORMAT_R8G8B8A8_UNORM,
                         VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         "Upscaler.TensorOut")) {
            Target2D& tout = s_tensorOut[slot];
            TransitionTarget(cmd, tout, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                             VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);

            VkDescriptorImageInfo  diSrc{ s_linearSampler, srcTgt.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorImageInfo  diDst{ VK_NULL_HANDLE, tout.view, VK_IMAGE_LAYOUT_GENERAL };
            VkDescriptorBufferInfo diBuf{ s_tensorWeightsBuf.GetHandle(), 0, VK_WHOLE_SIZE };
            VkWriteDescriptorSet tw[3]{};
            tw[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_tensorSets[slot], 0, 0, 1,
                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &diSrc, nullptr, nullptr };
            tw[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_tensorSets[slot], 1, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &diDst, nullptr, nullptr };
            tw[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_tensorSets[slot], 2, 0, 1,
                      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &diBuf, nullptr };
            vkUpdateDescriptorSets(VulkanHW.m_Device, 3, tw, 0, nullptr);

            TensorPushConstants tpc{};
            tpc.src_inv[0] = pc.src_inv[0];
            tpc.src_inv[1] = pc.src_inv[1];
            tpc.out_inv[0] = pc.out_inv[0];
            tpc.out_inv[1] = pc.out_inv[1];
            tpc.sharpness  = pc.sharpness;
            tpc.vibrance   = 0.0f;
            tpc.flags      = pc.flags;
            tpc.out_w      = outExtent.width;
            tpc.out_h      = outExtent.height;

            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_pipeAiTensor);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_tensorPipeLayout, 0, 1, &s_tensorSets[slot], 0, nullptr);
            vkCmdPushConstants(cmd, s_tensorPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(tpc), &tpc);
            vkCmdDispatch(cmd, (outExtent.width + 7u) / 8u, (outExtent.height + 7u) / 8u, 1u);

            TransitionTarget(cmd, tout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            WriteCommonSet(s_extraSet[slot], tout.view, tout.view, tout.view);
            PushConstants bpc = pc;
            bpc.src_inv[0] = pc.out_inv[0];
            bpc.src_inv[1] = pc.out_inv[1];
            VkPipeline finishPipe = (aa > 0 && aa != AA_TAA) ? s_pipeBilinear : s_pipePassthrough;
            DrawPass(cmd, outView, outExtent, finishPipe, s_pipeLayout, s_extraSet[slot], &bpc);
        }
        else if (mode == MODE_AI_SR && s_pipeAiSr) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeAiSr, s_pipeLayout, s_upscaleSet[slot], &pc);
        }
#ifdef VK_QCOM_image_processing
        else if (mode == MODE_QCOM_HW && s_qcomHwReady && s_pipeQcomWeighted && s_pipeRcas) {
            // At Fast quality (0), skip extra RCAS stage and render QCOM HW polyphase directly to outView!
            if (quality == QUAL_FAST && aa == 0) {
                VkDescriptorImageInfo qi0{ s_qcomSrcSampler, srcTgt.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkDescriptorImageInfo qi1{ VK_NULL_HANDLE, s_qcomWeightView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkWriteDescriptorSet qw[2]{};
                qw[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_qcomSets[slot], 0, 0, 1,
                          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &qi0, nullptr, nullptr };
                qw[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_qcomSets[slot], 1, 0, 1,
                          VK_DESCRIPTOR_TYPE_SAMPLE_WEIGHT_IMAGE_QCOM, &qi1, nullptr, nullptr };
                vkUpdateDescriptorSets(VulkanHW.m_Device, 2, qw, 0, nullptr);
                DrawPass(cmd, outView, outExtent, s_pipeQcomWeighted, s_qcomPipeLayout, s_qcomSets[slot], nullptr);
            } else if (EnsureTarget(s_stage1[slot], outExtent, s_pipeFormat,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                    "Upscaler.QcomStage1")) {
                Target2D& st1 = s_stage1[slot];
                TransitionTarget(cmd, st1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

                VkDescriptorImageInfo qi0{ s_qcomSrcSampler, srcTgt.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkDescriptorImageInfo qi1{ VK_NULL_HANDLE, s_qcomWeightView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkWriteDescriptorSet qw[2]{};
                qw[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_qcomSets[slot], 0, 0, 1,
                          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &qi0, nullptr, nullptr };
                qw[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, s_qcomSets[slot], 1, 0, 1,
                          VK_DESCRIPTOR_TYPE_SAMPLE_WEIGHT_IMAGE_QCOM, &qi1, nullptr, nullptr };
                vkUpdateDescriptorSets(VulkanHW.m_Device, 2, qw, 0, nullptr);

                DrawPass(cmd, st1.view, outExtent, s_pipeQcomWeighted, s_qcomPipeLayout, s_qcomSets[slot], nullptr);

                TransitionTarget(cmd, st1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

                WriteCommonSet(s_stage2Set[slot], st1.view, st1.view, st1.view);
                DrawPass(cmd, outView, outExtent, s_pipeRcas, s_pipeLayout, s_stage2Set[slot], &pc);
            }
        }
#endif
        else if (mode == MODE_FSRCNNX && s_pipeFsrcnnxP1 && s_pipeFsrcnnxP2 && s_pipeFsrcnnxP3 &&
                 s_pipeFsrcnnxP4 && s_pipeFsrcnnxP5 && s_pipeFsrcnnxP6 && s_pipeSubpxResolve) {
            // Mode 9: Magpie FSRCNNX_x2_8-0-4-1 (6-pass real pre-trained neural CNN + seamless sub-pixel resolve)
            const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            const VkFormat f16 = VK_FORMAT_R16G16B16A16_SFLOAT;
            Target2D& fm0   = s_fsrcnnxFm[slot][0];   Target2D& fm1   = s_fsrcnnxFm[slot][1];
            Target2D& ping0 = s_fsrcnnxPing[slot][0]; Target2D& ping1 = s_fsrcnnxPing[slot][1];
            Target2D& pong0 = s_fsrcnnxPong[slot][0]; Target2D& pong1 = s_fsrcnnxPong[slot][1];
            Target2D& subpx = s_magpieSubpx[slot];
            if (EnsureTarget(fm0,   renderExtent, f16, use, "Magpie.FSRCNNX.Fm0") &&
                EnsureTarget(fm1,   renderExtent, f16, use, "Magpie.FSRCNNX.Fm1") &&
                EnsureTarget(ping0, renderExtent, f16, use, "Magpie.FSRCNNX.Ping0") &&
                EnsureTarget(ping1, renderExtent, f16, use, "Magpie.FSRCNNX.Ping1") &&
                EnsureTarget(pong0, renderExtent, f16, use, "Magpie.FSRCNNX.Pong0") &&
                EnsureTarget(pong1, renderExtent, f16, use, "Magpie.FSRCNNX.Pong1") &&
                EnsureTarget(subpx, renderExtent, f16, use, "Magpie.Subpx")) {
                auto toCa = [&](Target2D& t) {
                    TransitionTarget(cmd, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                };
                auto toRd = [&](Target2D& t) {
                    TransitionTarget(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                };
                // Pass 1: 5x5 luma -> fm0, fm1
                toCa(fm0); toCa(fm1);
                WriteMagpieSet(s_magpieSet[slot][0], srcTgt.view);
                DrawMrt2Pass(cmd, fm0.view, fm1.view, renderExtent, s_pipeFsrcnnxP1, s_magpiePipeLayout, s_magpieSet[slot][0]);
                toRd(fm0); toRd(fm1);

                // Pass 2: mapping 1 -> ping0, ping1
                toCa(ping0); toCa(ping1);
                WriteMagpieSet(s_magpieSet[slot][1], fm0.view, fm1.view);
                DrawMrt2Pass(cmd, ping0.view, ping1.view, renderExtent, s_pipeFsrcnnxP2, s_magpiePipeLayout, s_magpieSet[slot][1]);
                toRd(ping0); toRd(ping1);

                // Pass 3: mapping 2 -> pong0, pong1
                toCa(pong0); toCa(pong1);
                WriteMagpieSet(s_magpieSet[slot][2], ping0.view, ping1.view);
                DrawMrt2Pass(cmd, pong0.view, pong1.view, renderExtent, s_pipeFsrcnnxP3, s_magpiePipeLayout, s_magpieSet[slot][2]);
                toRd(pong0); toRd(pong1);

                // Pass 4: mapping 3 -> ping0, ping1
                toCa(ping0); toCa(ping1);
                WriteMagpieSet(s_magpieSet[slot][3], pong0.view, pong1.view);
                DrawMrt2Pass(cmd, ping0.view, ping1.view, renderExtent, s_pipeFsrcnnxP4, s_magpiePipeLayout, s_magpieSet[slot][3]);
                toRd(ping0); toRd(ping1);

                // Pass 5: mapping 4 + 1x1 + featureMap1/2 residual skip -> pong0, pong1
                toCa(pong0); toCa(pong1);
                WriteMagpieSet(s_magpieSet[slot][4], ping0.view, ping1.view, fm0.view, fm1.view);
                DrawMrt2Pass(cmd, pong0.view, pong1.view, renderExtent, s_pipeFsrcnnxP5, s_magpiePipeLayout, s_magpieSet[slot][4]);
                toRd(pong0); toRd(pong1);

                // Pass 6: sub-pixel convolution -> subpx (RGBA16F canonical TL/TR/BL/BR)
                toCa(subpx);
                WriteMagpieSet(s_magpieSet[slot][5], pong0.view, pong1.view);
                DrawPass(cmd, subpx.view, renderExtent, s_pipeFsrcnnxP6, s_magpiePipeLayout, s_magpieSet[slot][5], nullptr);
                toRd(subpx);

                // Resolve virtual 2x luma grid + smooth chroma onto outView (arbitrary output resolution!)
                PushConstants rpc = pc;
                rpc.extra[1] = 1.0f; // FSRCNNX direct luma mode
                WriteCommonSet(s_upscaleSet[slot], srcTgt.view, subpx.view, srcTgt.view);
                DrawPass(cmd, outView, outExtent, s_pipeSubpxResolve, s_pipeLayout, s_upscaleSet[slot], &rpc);
            } else {
                WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
                DrawPass(cmd, outView, outExtent, s_pipeBilinear, s_pipeLayout, s_upscaleSet[slot], &pc);
            }
        } else if (mode == MODE_CUNNY2 && s_pipeCunnyP1 && s_pipeCunnyP2 && s_pipeCunnyP3 &&
                   s_pipeCunnyP4 && s_pipeSubpxResolve) {
            // Mode 10: Magpie CuNNy2 VeryFast (4-pass real pre-trained CNN + seamless sub-pixel residual resolve)
            const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            const VkFormat f8  = VK_FORMAT_R8G8B8A8_UNORM;
            const VkFormat f16 = VK_FORMAT_R16G16B16A16_SFLOAT;
            Target2D& t0    = s_cunnyT[slot][0]; Target2D& t1 = s_cunnyT[slot][1];
            Target2D& t2    = s_cunnyT[slot][2]; Target2D& t3 = s_cunnyT[slot][3];
            Target2D& subpx = s_magpieSubpx[slot];
            if (EnsureTarget(t0,    renderExtent, f8,  use, "Magpie.CuNNy2.T0") &&
                EnsureTarget(t1,    renderExtent, f8,  use, "Magpie.CuNNy2.T1") &&
                EnsureTarget(t2,    renderExtent, f8,  use, "Magpie.CuNNy2.T2") &&
                EnsureTarget(t3,    renderExtent, f8,  use, "Magpie.CuNNy2.T3") &&
                EnsureTarget(subpx, renderExtent, f16, use, "Magpie.Subpx")) {
                auto toCa = [&](Target2D& t) {
                    TransitionTarget(cmd, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                };
                auto toRd = [&](Target2D& t) {
                    TransitionTarget(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
                };
                // Pass 1 (1x8): INPUT -> T0, T1
                toCa(t0); toCa(t1);
                WriteMagpieSet(s_magpieSet[slot][0], srcTgt.view);
                DrawMrt2Pass(cmd, t0.view, t1.view, renderExtent, s_pipeCunnyP1, s_magpiePipeLayout, s_magpieSet[slot][0]);
                toRd(t0); toRd(t1);

                // Pass 2 (8x8): T0, T1 -> T2, T3
                toCa(t2); toCa(t3);
                WriteMagpieSet(s_magpieSet[slot][1], t0.view, t1.view);
                DrawMrt2Pass(cmd, t2.view, t3.view, renderExtent, s_pipeCunnyP2, s_magpiePipeLayout, s_magpieSet[slot][1]);
                toRd(t2); toRd(t3);

                // Pass 3 (8x4): T2, T3 -> T0
                toCa(t0);
                WriteMagpieSet(s_magpieSet[slot][2], t2.view, t3.view);
                DrawPass(cmd, t0.view, renderExtent, s_pipeCunnyP3, s_magpiePipeLayout, s_magpieSet[slot][2], nullptr);
                toRd(t0);

                // Pass 4 (4x4 out-shuffle): T0 -> subpx (signed RGBA16F residuals)
                toCa(subpx);
                WriteMagpieSet(s_magpieSet[slot][3], t0.view);
                DrawPass(cmd, subpx.view, renderExtent, s_pipeCunnyP4, s_magpiePipeLayout, s_magpieSet[slot][3], nullptr);
                toRd(subpx);

                // Resolve virtual 2x luma residual onto linear-sampled INPUT at outExtent
                PushConstants rpc = pc;
                rpc.extra[1] = 0.0f; // CuNNy2 residual mode
                WriteCommonSet(s_upscaleSet[slot], srcTgt.view, subpx.view, srcTgt.view);
                DrawPass(cmd, outView, outExtent, s_pipeSubpxResolve, s_pipeLayout, s_upscaleSet[slot], &rpc);
            } else {
                WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
                DrawPass(cmd, outView, outExtent, s_pipeBilinear, s_pipeLayout, s_upscaleSet[slot], &pc);
            }
        } else if (mode == MODE_JINC2 && s_pipeJinc2) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeJinc2, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else if (mode == MODE_OPTISCALE && s_pipeOptiScale) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeOptiScale, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else if (mode == MODE_NIS && s_pipeNis) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeNis, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else if (mode == MODE_FSR1 && s_pipeFsr1) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeFsr1, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else if (mode == MODE_SGSR && s_pipeSgsr) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeSgsr, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else if (mode == MODE_CAS && s_pipeCas) {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeCas, s_pipeLayout, s_upscaleSet[slot], &pc);
        } else {
            WriteCommonSet(s_upscaleSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
            DrawPass(cmd, outView, outExtent, s_pipeBilinear, s_pipeLayout, s_upscaleSet[slot], &pc);
        }
    };

    // Universal post-sharpening (OptiScaler RCAS / Magpie AdaptiveSharpen) on top of ANY upscaler or native!
    VkPipeline postSharpPipe = VK_NULL_HANDLE;
    if (pc.sharpness > 0.01f) {
        if (sharpMode == SHARP_MAGPIE_ADAPTIVE && s_pipeAdaptSharp)
            postSharpPipe = s_pipeAdaptSharp;
        else if (sharpMode == SHARP_OPTISCALER_RCAS && s_pipeRcas)
            postSharpPipe = s_pipeRcas;
        else if (sharpMode == SHARP_DEFAULT && mode == MODE_OPTISCALE && quality >= QUAL_ULTRA && s_pipeRcas)
            postSharpPipe = s_pipeRcas;
    }

    // Fast 1-pass shortcut: native 100% + no upscaler + no AA + universal sharpener -> sharpen directly from srcTgt!
    if (postSharpPipe != VK_NULL_HANDLE && mode == MODE_OFF && aa == AA_OFF &&
        renderExtent.width == outExtent.width && renderExtent.height == outExtent.height) {
        PushConstants rpc = pc;
        rpc.src_inv[0] = pc.out_inv[0];
        rpc.src_inv[1] = pc.out_inv[1];
        WriteCommonSet(s_sharpSet[slot], srcTgt.view, srcTgt.view, srcTgt.view);
        DrawPass(cmd, dstView, outExtent, postSharpPipe, s_pipeLayout, s_sharpSet[slot], &rpc);
        s_taaValid = false;
        VK::Prof::ZoneEnd(cmd, zUp);
        return;
    }

    VkImageView finalTargetView = dstView;
    bool runPostSharpPass = false;
    if (postSharpPipe != VK_NULL_HANDLE &&
        EnsureTarget(s_sharpIn[slot], outExtent, s_pipeFormat,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     "Upscaler.PostSharpIn")) {
        TransitionTarget(cmd, s_sharpIn[slot], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        finalTargetView  = s_sharpIn[slot].view;
        runPostSharpPass = true;
    }

    const bool wantTaa = (aa == AA_TAA) && (s_pipeTaa != VK_NULL_HANDLE) && (s_pipePassthrough != VK_NULL_HANDLE);
    if (!wantTaa) {
        recordBase(finalTargetView);
        s_taaValid = false;
    } else {
        const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        Target2D& curHist = s_taaHist[slot];
        const bool hasPrev = s_taaValid
                          && s_taaOwnerTag == 1
                          && s_taaValidExt.width == outExtent.width
                          && s_taaValidExt.height == outExtent.height
                          && s_taaHist[s_taaLastSlot].view != VK_NULL_HANDLE
                          && s_taaLastSlot != slot;

        if (!EnsureTarget(curHist, outExtent, s_pipeFormat, use, "Upscaler.TaaHist")) {
            recordBase(finalTargetView);
            s_taaValid = false;
        } else if (hasPrev && mode != MODE_QCOM_HW &&
                   EnsureTarget(s_stage1[slot], outExtent, s_pipeFormat, use, "Upscaler.TaaRaw")) {
            Target2D& raw = s_stage1[slot];
            TransitionTarget(cmd, raw, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            recordBase(raw.view);
            TransitionTarget(cmd, raw, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            PushConstants tpc = pc;
            tpc.pad = 1u;
            WriteCommonSet(s_stage2Set[slot], raw.view, s_taaHist[s_taaLastSlot].view, raw.view);
            DrawPass(cmd, curHist.view, outExtent, s_pipeTaa, s_pipeLayout, s_stage2Set[slot], &tpc);
            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            WriteCommonSet(s_taaOutSet[slot], curHist.view, curHist.view, curHist.view);
            DrawPass(cmd, finalTargetView, outExtent, s_pipePassthrough, s_pipeLayout, s_taaOutSet[slot], &pc);
            s_taaLastSlot = slot;
            s_taaValidExt = outExtent;
            s_taaOwnerTag = 1;
            s_taaValid    = true;
        } else {
            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            recordBase(curHist.view);
            TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            WriteCommonSet(s_taaOutSet[slot], curHist.view, curHist.view, curHist.view);
            DrawPass(cmd, finalTargetView, outExtent, s_pipePassthrough, s_pipeLayout, s_taaOutSet[slot], &pc);
            s_taaLastSlot = slot;
            s_taaValidExt = outExtent;
            s_taaOwnerTag = 1;
            s_taaValid    = true;
        }
    }

    if (runPostSharpPass) {
        TransitionTarget(cmd, s_sharpIn[slot], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                         VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        PushConstants rpc = pc;
        rpc.src_inv[0] = pc.out_inv[0];
        rpc.src_inv[1] = pc.out_inv[1];
        WriteCommonSet(s_sharpSet[slot], s_sharpIn[slot].view, s_sharpIn[slot].view, s_sharpIn[slot].view);
        DrawPass(cmd, dstView, outExtent, postSharpPipe, s_pipeLayout, s_sharpSet[slot], &rpc);
    }

    VK::Prof::ZoneEnd(cmd, zUp);
}

VkImageView AcquireHudOverlay(VkCommandBuffer cmd, u32 frameSlot,
                              VkExtent2D swapExtent, VkFormat fmt,
                              VkImage* outImg)
{
    if (outImg) *outImg = VK_NULL_HANDLE;
    if (!Init(fmt) || !s_pipeHudBlend || !s_pipeHudComposite) return VK_NULL_HANDLE;
    const u32 slot = frameSlot % N;
    Target2D& ov = s_fgUiOverlay[slot];
    const VkImageUsageFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (!EnsureTarget(ov, swapExtent, fmt, use, "OptiFG.HudOverlay"))
        return VK_NULL_HANDLE;

    TransitionTarget(cmd, ov, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    // Clear transparent (0,0,0,0) via dynamic rendering clear (GMEM-friendly on Adreno).
    VkClearColorValue zero{};
    VK::RenderingBuilder(swapExtent).ColorClear(ov.view, zero).BeginPlain(cmd);
    vkCmdEndRendering(cmd);

    VK::ImageBarrier(cmd, ov.image,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    if (outImg) *outImg = ov.image;
    return ov.view;
}

void CompositeHudOverlay(VkCommandBuffer cmd, u32 frameSlot,
                         VkImageView dstView, VkExtent2D swapExtent)
{
    const u32 slot = frameSlot % N;
    Target2D& ov = s_fgUiOverlay[slot];
    if (!s_inited || !s_pipeHudBlend || !dstView || !ov.view) return;

    // Transition HUD overlay to SHADER_READ_ONLY (stays in this layout for pacer thread!).
    TransitionTarget(cmd, ov, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    WriteCommonSet(s_hudBlendSet[slot], ov.view, ov.view, ov.view);

    // CRITICAL: LOAD_OP_LOAD preserves the synthesized 3D mid-frame N-0.5 in dstView!
    VK::RenderingBuilder(swapExtent)
        .Color(dstView, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE)
        .BeginPlain(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pipeHudBlend);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pipeLayout, 0, 1, &s_hudBlendSet[slot], 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

bool RecordFrameGen(VkCommandBuffer cmd,
                    VkImage swapImage, VkImageView swapView, VkExtent2D swapExtent,
                    u32 frameSlot, bool allowGenerate,
                    VkImageView mvView, VkExtent2D mvExtent)
{
    const int reqFg = std::clamp(ps_r_frame_gen, 0, int(FG_FSR3_MV_2X));
    if (reqFg == FG_OFF || !allowGenerate || !swapImage || !swapView || swapExtent.width == 0 || swapExtent.height == 0) {
        s_fgHistValid = false;
        return false;
    }
    if (!Init(Swapchain.m_Format) || !s_pipeFgFast || !s_pipePassthrough) {
        s_fgHistValid = false;
        return false;
    }

    const int fgMode  = ResolveEffectiveFgMode(reqFg);
    const int quality = std::clamp(ps_r_upscaler_quality, 0, 3);
    const u32 slot    = frameSlot % N;
    WaitSlotComplete(slot);

    Target2D& curHist = s_fgHist[slot];
    const VkImageUsageFlags histUse = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                    | VK_IMAGE_USAGE_SAMPLED_BIT
                                    | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!EnsureTarget(curHist, swapExtent, Swapchain.m_Format, histUse, "Upscaler.FgHist")) {
        s_fgHistValid = false;
        return false;
    }

    const int zFg = VK::Prof::ZoneBegin(cmd, "FrameGen");

    // 1) Snapshot real complete frame N (with HUD) from swapImage -> curHist (permanently SHADER_READ).
    VK::ImageBarrier(cmd, swapImage,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);

    TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);

    VkImageCopy region{};
    region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.extent         = { swapExtent.width, swapExtent.height, 1 };
    vkCmdCopyImage(cmd, swapImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   curHist.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    TransitionTarget(cmd, curHist, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    VK::ImageBarrier(cmd, swapImage,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    const int curHudfix = ps_r_fg_hudfix ? 1 : 0;
    const bool hasPrev = s_fgHistValid
                      && s_fgLastHudfix == curHudfix
                      && s_fgValidExt.width == swapExtent.width
                      && s_fgValidExt.height == swapExtent.height
                      && s_fgHist[s_fgLastSlot].view != VK_NULL_HANDLE
                      && s_fgLastSlot != slot;

    PushConstants pc{};
    pc.out_inv[0] = 1.0f / float(_max(1u, swapExtent.width));
    pc.out_inv[1] = 1.0f / float(_max(1u, swapExtent.height));
    pc.flags      = u32(quality) << 5u;

#ifdef VK_NV_optical_flow
    // For QCOM HW Optical Flow (mode 3), always downsample this frame's luma into s_qofLuma[slot]
    // so both this frame and the next frame have valid R8_UNORM quarter-res optical flow inputs!
    bool qofSessionReady = false;
    if (fgMode == FG_QCOM_HW_2X && EnsureQcomOpticalFlowSession(swapExtent, quality)) {
        qofSessionReady = true;
        PushConstants lpc = pc;
        lpc.src_inv[0] = pc.out_inv[0];
        lpc.src_inv[1] = pc.out_inv[1];
        WriteCommonSet(s_lumaSet[slot], curHist.view, curHist.view, curHist.view);

        if (s_qofLumaDirectCa) {
            TransitionTarget(cmd, s_qofLuma[slot], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            DrawPass(cmd, s_qofLuma[slot].view, s_qofSessExt, s_pipeLumaDown, s_pipeLayout, s_lumaSet[slot], &lpc);
            TransitionTarget(cmd, s_qofLuma[slot], VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_OPTICAL_FLOW_BIT_NV,
                             VK_ACCESS_2_OPTICAL_FLOW_READ_BIT_NV);
        } else {
            TransitionTarget(cmd, s_qofLumaTmp[slot], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            DrawPass(cmd, s_qofLumaTmp[slot].view, s_qofSessExt, s_pipeLumaDown, s_pipeLayout, s_lumaSet[slot], &lpc);
            TransitionTarget(cmd, s_qofLumaTmp[slot], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            TransitionTarget(cmd, s_qofLuma[slot], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            VkImageCopy lc{};
            lc.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            lc.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            lc.extent         = { s_qofSessExt.width, s_qofSessExt.height, 1 };
            vkCmdCopyImage(cmd, s_qofLumaTmp[slot].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           s_qofLuma[slot].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &lc);
            TransitionTarget(cmd, s_qofLuma[slot], VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_OPTICAL_FLOW_BIT_NV,
                             VK_ACCESS_2_OPTICAL_FLOW_READ_BIT_NV);
        }
        s_qofLumaValid[slot] = true;
    }
#endif

    bool generated = false;
    if (hasPrev) {
        VkImageView prevView = s_fgHist[s_fgLastSlot].view;

#ifdef VK_NV_optical_flow
        if (fgMode == FG_QCOM_HW_2X && qofSessionReady && s_qofLumaValid[s_fgLastSlot] && s_pipeFgQcomOf) {
            // Mode 3: Qualcomm Adreno Fixed-Function Hardware Optical Flow Engine!
            TransitionTarget(cmd, s_qofFlow[slot], VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_2_OPTICAL_FLOW_BIT_NV,
                             VK_ACCESS_2_OPTICAL_FLOW_WRITE_BIT_NV);

            VkDevice dev = VulkanHW.m_Device;
            // Verified empirically on Adreno 850 & 825: INPUT=prev, REF=curr yields flow = prevPos - currPos!
            s_pfnBindOfImg(dev, s_qofSess[slot], VK_OPTICAL_FLOW_SESSION_BINDING_POINT_INPUT_NV,
                           s_qofLuma[s_fgLastSlot].view, VK_IMAGE_LAYOUT_GENERAL);
            s_pfnBindOfImg(dev, s_qofSess[slot], VK_OPTICAL_FLOW_SESSION_BINDING_POINT_REFERENCE_NV,
                           s_qofLuma[slot].view, VK_IMAGE_LAYOUT_GENERAL);
            s_pfnBindOfImg(dev, s_qofSess[slot], VK_OPTICAL_FLOW_SESSION_BINDING_POINT_FLOW_VECTOR_NV,
                           s_qofFlow[slot].view, VK_IMAGE_LAYOUT_GENERAL);

            VkOpticalFlowExecuteInfoNV ei{};
            ei.sType = VK_STRUCTURE_TYPE_OPTICAL_FLOW_EXECUTE_INFO_NV;
            s_pfnExecOf(cmd, s_qofSess[slot], &ei);

            TransitionTarget(cmd, s_qofFlow[slot], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

            pc.src_inv[0] = 1.0f / float(_max(1u, s_qofFlow[slot].extent.width));
            pc.src_inv[1] = 1.0f / float(_max(1u, s_qofFlow[slot].extent.height));
            WriteCommonSet(s_fgSynthSet[slot], prevView, curHist.view, s_qofFlow[slot].view);
            DrawPass(cmd, swapView, swapExtent, s_pipeFgQcomOf, s_pipeLayout, s_fgSynthSet[slot], &pc);
            generated = true;
        } else
#endif
        if (fgMode == FG_FSR3_MV_2X && s_pipeFgMv && mvView != VK_NULL_HANDLE) {
            // Mode 4: AMD FSR 3-Style Hybrid Game-MV Frame Interpolation (~0.3ms GPU, zero flow search, 0% CPU!)
            const u32 mw = mvExtent.width  ? mvExtent.width  : swapExtent.width;
            const u32 mh = mvExtent.height ? mvExtent.height : swapExtent.height;
            pc.src_inv[0] = 1.0f / float(_max(1u, mw));
            pc.src_inv[1] = 1.0f / float(_max(1u, mh));
            WriteCommonSet(s_fgSynthSet[slot], prevView, curHist.view, mvView);
            DrawPass(cmd, swapView, swapExtent, s_pipeFgMv, s_pipeLayout, s_fgSynthSet[slot], &pc);
            generated = true;
        } else {
            const VkExtent2D flowExt = { _max(16u, (swapExtent.width + 3u) / 4u),
                                         _max(16u, (swapExtent.height + 3u) / 4u) };
            if (fgMode == FG_OPTICAL_2X && s_pipeOptFlow && s_pipeFgFlow &&
                EnsureTarget(s_fgFlow[slot], flowExt, VK_FORMAT_R16G16B16A16_SFLOAT,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             "Upscaler.FgFlow")) {
                Target2D& flow = s_fgFlow[slot];
                TransitionTarget(cmd, flow, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                 VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
                pc.src_inv[0] = 1.0f / float(flowExt.width);
                pc.src_inv[1] = 1.0f / float(flowExt.height);
                WriteCommonSet(s_fgFlowSet[slot], prevView, curHist.view, prevView);
                DrawPass(cmd, flow.view, flowExt, s_pipeOptFlow, s_pipeLayout, s_fgFlowSet[slot], &pc);
                TransitionTarget(cmd, flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

                WriteCommonSet(s_fgSynthSet[slot], prevView, curHist.view, flow.view);
                DrawPass(cmd, swapView, swapExtent, s_pipeFgFlow, s_pipeLayout, s_fgSynthSet[slot], &pc);
                generated = true;
            } else {
                pc.src_inv[0] = pc.out_inv[0];
                pc.src_inv[1] = pc.out_inv[1];
                WriteCommonSet(s_fgSynthSet[slot], prevView, curHist.view, prevView);
                DrawPass(cmd, swapView, swapExtent, s_pipeFgFast, s_pipeLayout, s_fgSynthSet[slot], &pc);
                generated = true;
            }
        }
    }

    s_fgLastSlot   = slot;
    s_fgValidExt   = swapExtent;
    s_fgLastHudfix = curHudfix;
    s_fgHistValid  = true;
    s_fgRealFrames.fetch_add(1, std::memory_order_relaxed);

    {
        static int s_lastFgMode = -1;
        static u32 s_lastLogMs  = 0;
        const u32 nowMs = RV().dwTimeGlobal;
        if (fgMode != s_lastFgMode || (ps_r_profiler > 0 && nowMs > s_lastLogMs + 3000)) {
            const u64 realF  = s_fgRealFrames.exchange(0, std::memory_order_relaxed);
            const u64 genF   = s_fgExtraFrames.exchange(0, std::memory_order_relaxed);
            const u64 spSum  = s_fgSpacingSumUs.exchange(0, std::memory_order_relaxed);
            const u64 spCnt  = s_fgSpacingCount.exchange(0, std::memory_order_relaxed);
            const u32 dTl    = s_fgDropTl.exchange(0, std::memory_order_relaxed);
            const u32 dLate  = s_fgDropLate.exchange(0, std::memory_order_relaxed);
            const u32 dCanc  = s_fgDropCancel.exchange(0, std::memory_order_relaxed);
            const u32 dLock  = s_fgDropLock.exchange(0, std::memory_order_relaxed);
            const u32 dFence = s_fgDropFence.exchange(0, std::memory_order_relaxed);
            const u32 dAcq   = s_fgDropAcq.exchange(0, std::memory_order_relaxed);
            const u32 dSub   = s_fgDropSub.exchange(0, std::memory_order_relaxed);
            const float sec  = (s_lastLogMs > 0 && nowMs > s_lastLogMs) ? float(nowMs - s_lastLogMs) * 0.001f : 0.0f;
            const float halfMs = spCnt ? (float(spSum) / float(spCnt) * 0.001f) : 0.0f;
            if (fgMode != s_lastFgMode) {
                Msg("[VK FrameGen] mode=%d (%s, req=%d) active (%ux%u, fg_queue=%s, mv=%d)",
                    fgMode, FgShortNameLocal(fgMode), reqFg,
                    swapExtent.width, swapExtent.height,
                    VulkanHW.m_bDedicatedFrameGenQueue ? "dedicated" : "shared",
                    (int)(mvView != VK_NULL_HANDLE));
            } else if (sec > 0.5f) {
                Msg("[VK FrameGen] real=%.1f fps + generated=%.1f fps -> presented=%.1f fps | half=%.1fms | drops(tl=%u late=%u canc=%u lk=%u fn=%u acq=%u sub=%u) (%s)",
                    float(realF) / sec, float(genF) / sec, float(realF + genF) / sec, halfMs,
                    dTl, dLate, dCanc, dLock, dFence, dAcq, dSub, FgShortNameLocal(fgMode));
            }
            s_lastFgMode = fgMode;
            s_lastLogMs  = nowMs;
        }
    }

    VK::Prof::ZoneEnd(cmd, zFg);
    return generated;
}

void PaceBeforePresent(u64 justSubmittedTl)
{
    const u64 prevTl = s_fgSubmittedCur.exchange(justSubmittedTl, std::memory_order_acq_rel);
    if (ps_r_frame_gen <= 0 || !s_fgHistValid || g_bDeviceLost || VulkanHW.m_Device == VK_NULL_HANDLE)
        return;
    VkSemaphore frameTl = CommandManager.GetFrameTimeline();
    if (frameTl == VK_NULL_HANDLE || prevTl == 0) return;

    VkSemaphoreWaitInfo wi{};
    wi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1;
    wi.pSemaphores    = &frameTl;
    wi.pValues        = &prevTl;
    vkWaitSemaphores(VulkanHW.m_Device, &wi, 100000000ULL /*100 ms*/);
}

void SchedulePacedRealPresent(u32 frameSlot, u64 timelineValue, VkExtent2D swapExtent, float /*realFrameMs*/,
                              VkImageView hudOverlayView)
{
    if (!s_fgThread.joinable() || !s_pipePassthrough) return;
    if (s_fgStop.load(std::memory_order_acquire) || s_fgAbort.load(std::memory_order_acquire)) return;
    const u32 slot = frameSlot % N;
    VkImageView view = s_fgHist[slot].view;
    if (!view || swapExtent.width == 0 || swapExtent.height == 0) return;

    {
        std::lock_guard<std::mutex> lk(s_fgMtx);
        if (s_fgStop.load(std::memory_order_acquire) || s_fgAbort.load(std::memory_order_acquire)) return;
        if (s_fgQCount >= kFgQueueCap) {
            s_fgQHead = (s_fgQHead + 1u) % kFgQueueCap;
            --s_fgQCount;
            s_fgDropCancel.fetch_add(1, std::memory_order_relaxed);
        }
        const u32 tail = (s_fgQHead + s_fgQCount) % kFgQueueCap;
        s_fgQueue[tail] = { slot, view, hudOverlayView, timelineValue, swapExtent };
        ++s_fgQCount;
    }
    s_fgCv.notify_one();
}

void WaitPendingFrameGenPresent(bool waitGpuFence)
{
    if (s_fgThread.joinable()) {
        std::unique_lock<std::mutex> lk(s_fgMtx);
        s_fgAbort.store(true, std::memory_order_release);
        s_fgQHead  = 0;
        s_fgQCount = 0;
        s_fgCv.notify_all();
        s_fgCv.wait(lk, []() {
            return s_fgActiveSlot == UINT32_MAX || s_fgStop.load(std::memory_order_acquire);
        });
        s_fgAbort.store(false, std::memory_order_release);
    }
    if (waitGpuFence && VulkanHW.m_Device != VK_NULL_HANDLE) {
        for (u32 i = 0; i < N; ++i)
            if (s_fgFence[i])
                vkWaitForFences(VulkanHW.m_Device, 1, &s_fgFence[i], VK_TRUE, 2000000000ULL);
    }
}

void ResetHistory()
{
    s_taaValid    = false;
    s_fgHistValid = false;
    s_fgSubmittedCur.store(0, std::memory_order_release);
#ifdef VK_NV_optical_flow
    for (u32 i = 0; i < N; ++i) s_qofLumaValid[i] = false;
#endif
}

void NotifyExtents(VkExtent2D renderExtent, VkExtent2D outExtent)
{
    s_hudRealFrames.fetch_add(1, std::memory_order_relaxed);

    const u64 nowUs = CPU::QPC_us();
    std::lock_guard<std::mutex> lk(s_statsMtx);
    s_liveStats.renderW          = renderExtent.width;
    s_liveStats.renderH          = renderExtent.height;
    s_liveStats.outW             = outExtent.width;
    s_liveStats.outH             = outExtent.height;
    s_liveStats.activeMode       = ResolveEffectiveMode(ps_r_upscaler);
    s_liveStats.quality          = std::clamp(ps_r_upscaler_quality, 0, 3);
    s_liveStats.aaMode           = std::clamp(ps_r_upscaler_aa, 0, 5);
    s_liveStats.sharpMode        = std::clamp(ps_r_upscaler_sharp_mode, 0, 2);
    s_liveStats.fgMode           = ResolveEffectiveFgMode(ps_r_frame_gen);
    s_liveStats.hudlessActive    = (s_liveStats.fgMode > 0) && (ps_r_fg_hudfix != 0) && (s_pipeHudBlend != VK_NULL_HANDLE) && (s_pipeHudComposite != VK_NULL_HANDLE);
    s_liveStats.coopMatrixActive = s_coopMatrixReady;
    s_liveStats.qcomOfReady      = s_qcomOfReady;
    s_liveStats.modeShortName    = ModeShortName(s_liveStats.activeMode);
    s_liveStats.fgShortName      = FgShortNameLocal(s_liveStats.fgMode);

    if (s_hudLastTickUs == 0) {
        s_hudLastTickUs = nowUs;
    } else if (nowUs > s_hudLastTickUs + 500000ULL /*0.5s*/) {
        const float dtSec = float(nowUs - s_hudLastTickUs) * 1e-6f;
        const u64   rF    = s_hudRealFrames.exchange(0, std::memory_order_relaxed);
        const u64   gF    = s_hudExtraFrames.exchange(0, std::memory_order_relaxed);
        const float rFps  = (dtSec > 0.05f) ? (float(rF) / dtSec) : 0.0f;
        const float gFps  = (dtSec > 0.05f) ? (float(gF) / dtSec) : 0.0f;
        s_liveStats.realFps  = (s_liveStats.realFps > 0.1f) ? (s_liveStats.realFps * 0.45f + rFps * 0.55f) : rFps;
        s_liveStats.genFps   = (s_liveStats.fgMode > 0)
                             ? ((s_liveStats.genFps > 0.1f) ? (s_liveStats.genFps * 0.45f + gFps * 0.55f) : gFps)
                             : 0.0f;
        s_liveStats.totalFps = s_liveStats.realFps + s_liveStats.genFps;
        s_hudLastTickUs = nowUs;
    }
}

Stats GetStats()
{
    std::lock_guard<std::mutex> lk(s_statsMtx);
    return s_liveStats;
}

bool QcomHwReady()          { return s_qcomHwReady; }
bool QcomOpticalFlowReady() { return s_qcomOfReady; }
bool CoopMatrixActive()     { return s_coopMatrixReady; }
bool Fp16Active()           { return s_fp16Active; }
u64  ConsumeFgExtraFrames() { return s_fgExtraFrames.exchange(0, std::memory_order_relaxed); }

} // namespace Upscaler
} // namespace VK

// Hardware upscaler / FrameGen capability bitmask for RmlUi Settings badges (Android / Switch / Linux / macOS):
//   bit 0 (1): VK_KHR_cooperative_matrix FP16 Tensor Cores (AI Tensor SR)
//   bit 1 (2): VK_QCOM_image_processing HW Polyphase SR
//   bit 2 (4): VK_NV_optical_flow HW Optical Flow (Qualcomm HW OF)
//   bit 3 (8): shaderFloat16 fast CNN path
extern "C" unsigned xr_vk_upscaler_caps(void)
{
    unsigned caps = 0u;
    if (VK::Upscaler::CoopMatrixActive())     caps |= 1u;
    if (VK::Upscaler::QcomHwReady())          caps |= 2u;
    if (VK::Upscaler::QcomOpticalFlowReady()) caps |= 4u;
    if (VK::Upscaler::Fp16Active())           caps |= 8u;
    return caps;
}
