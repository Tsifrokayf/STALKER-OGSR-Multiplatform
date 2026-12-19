// xrRenderVulkan — Super-Resolution Upscaler, Multi-Mode AA, and 2x Hardware/MV Frame Generation.
//
// Upscaler modes (r_upscaler):
//   0  = Off (Bilinear)
//   1  = AI Tensor SR (Adreno 850 VK_KHR_cooperative_matrix 64x16x16 FP16 Tensor Cores, FP16/FP32 CNN fallback)
//   2  = Qualcomm HW Polyphase SR (VK_QCOM_image_processing OpImageSampleWeightedQCOM + AMD RCAS)
//   3  = Qualcomm SGSR v1 (Snapdragon Game Super Resolution 12-tap edge-directed Lanczos2)
//   4  = AMD FSR 1.0 (Single-pass fused EASU + inline RCAS)
//   5  = AMD CAS (Contrast Adaptive Sharpening)
//   6  = Qualcomm SGSR v2 (Temporal Super Resolution: Convert + Directional Lanczos + Catmull-Rom History)
//   7  = AMD FSR 2.2 / 3 (Temporal Super Resolution: Depth/MV Dilation + Lanczos2 + YCoCg Clip + RCAS)
//   8  = NVIDIA NIS (NVIDIA Image Scaling: 4-Directional 6-tap Edge Scaling + Adaptive NVSharpen)
//   9  = Magpie FSRCNNX (Blinue/Magpie FSRCNNX_x2_8-0-4-1: 6-pass real pre-trained neural CNN + sub-pixel resolve)
//   10 = Magpie CuNNy2 VeryFast (Blinue/Magpie CuNNy-veryfast-NVL: 4-pass real pre-trained neural CNN + resolve)
//   11 = Magpie Jinc2 (Blinue/Magpie Jinc.hlsl: 2-lobe EWA Jinc with anti-ringing)
//   12 = OptiScaler Output Scaling (optiscaler/OptiScaler OS_Common.h: Catmull-Rom / Magic Kernel / Kaiser-2)
//
// Universal Post-Sharpening (r_upscaler_sharp_mode):
//   0 = Default (upscaler built-in), 1 = OptiScaler RCAS, 2 = Magpie AdaptiveSharpen (Bacondither 25-tap)
//
// OptiScaler OptiFG HUD-less FrameGen (r_fg_hudfix):
//   0 = Post-UI (classic), 1 = HUD-less 3D FrameGen + premultiplied RGBA8 UI overlay composite (default)
//
// Independent Upscaler Quality (r_upscaler_quality — NEVER alters r_render_scale):
//   0 = Fast (Performance), 1 = Balanced, 2 = High (Default), 3 = Ultra
//
// Anti-Aliasing modes (r_upscaler_aa):
//   0 = Off, 1 = FXAA Fast, 2 = FXAA Ultra, 3 = SMAA 1x, 4 = TAA (YCoCg 3x3), 5 = DLAA (AI-AA)
//
// Frame Generation modes (r_frame_gen):
//   0 = Off
//   1 = 2x Fast (Single-pass GPU gradient optical flow + static HUD lock)
//   2 = 2x Optical Flow (2-pass GPU quarter-res block matching + bidirectional warp)
//   3 = 2x Qualcomm HW Optical Flow (Adreno fixed-function VK_NV_optical_flow hardware engine!)
//   4 = 2x AMD FSR 3 Hybrid MV (OGSR native scene Motion Vectors RG16F — ~0.3ms GPU, 0% CPU!)

#pragma once

#include "vk_core.h"

namespace VK
{
namespace Upscaler
{

enum Mode : int
{
    MODE_OFF       = 0,
    MODE_AI_SR     = 1,
    MODE_QCOM_HW   = 2,
    MODE_SGSR      = 3,
    MODE_FSR1      = 4,
    MODE_CAS       = 5,
    MODE_SGSR2     = 6,
    MODE_FSR2      = 7,
    MODE_NIS       = 8,
    MODE_FSRCNNX   = 9,
    MODE_CUNNY2    = 10,
    MODE_JINC2     = 11,
    MODE_OPTISCALE = 12,
};

enum SharpMode : int
{
    SHARP_DEFAULT         = 0,
    SHARP_OPTISCALER_RCAS = 1,
    SHARP_MAGPIE_ADAPTIVE = 2,
};

enum Quality : int
{
    QUAL_FAST     = 0,
    QUAL_BALANCED = 1,
    QUAL_HIGH     = 2,
    QUAL_ULTRA    = 3,
};

enum AAMode : int
{
    AA_OFF        = 0,
    AA_FXAA_FAST  = 1,
    AA_FXAA_ULTRA = 2,
    AA_SMAA       = 3,
    AA_TAA        = 4,
    AA_DLAA_AI    = 5,
};

enum FrameGenMode : int
{
    FG_OFF        = 0,
    FG_FAST_2X    = 1,
    FG_OPTICAL_2X = 2,
    FG_QCOM_HW_2X = 3,
    FG_FSR3_MV_2X = 4,
};

// Lifecycle (safe to call lazily or repeatedly).
bool Init(VkFormat outputFormat);
void Destroy();

// True when Pass_TonemapComposite should render into the internal render-res LDR target
// and let ExecuteUpscale() write the final display-res swapchain image.
bool WantsPostTonemap();

// True when the active upscaler (SGSR v2 / AMD FSR 2.2) uses Halton(2,3) camera sub-pixel jitter.
bool WantsJitter();

// True when the active upscaler or FrameGen mode benefits from OGSR's scene MotionVec pass.
bool WantsMotionVectors();

// Advances Halton(2,3) sub-pixel camera jitter for temporal upscalers (called from CRender::Begin).
void NewFrameJitter(u32 renderW, u32 renderH, u32 displayW, u32 displayH);
void GetProjJitterNDC(float& outX, float& outY);

// Ensures and transitions the internal render-res LDR target to COLOR_ATTACHMENT_OPTIMAL
// so Tonemap/Comp can render into it at ctx.extent. Returns VK_NULL_HANDLE on failure.
VkImageView AcquireSceneLdrTarget(VkCommandBuffer cmd, u32 frameSlot, VkExtent2D renderExtent, VkFormat fmt);

// Transitions the render-res LDR target to SHADER_READ_ONLY_OPTIMAL and executes the
// active super-resolution upscaler + spatial/temporal AA into dstView (at outExtent,
// already in COLOR_ATTACHMENT_OPTIMAL). Leaves dstView in COLOR_ATTACHMENT_OPTIMAL for UI.
// Optional depthView / mvView (already in SHADER_READ_ONLY_OPTIMAL) feed SGSR v2 & AMD FSR 2.2.
void ExecuteUpscale(VkCommandBuffer cmd, u32 frameSlot,
                    VkExtent2D renderExtent,
                    VkImage dstImage, VkImageView dstView, VkExtent2D outExtent,
                    u32 frameIndex,
                    VkImageView depthView = VK_NULL_HANDLE,
                    VkImageView mvView    = VK_NULL_HANDLE);

// Post-UI 2x Frame Generation (Fast / Optical Flow / Qualcomm HW Optical Flow / AMD FSR 3 Game-MV).
// Expects swapImage in COLOR_ATTACHMENT_OPTIMAL containing the complete real frame N (with HUD).
// Optional mvView (OGSR MotionVec RG16F in SHADER_READ_ONLY_OPTIMAL) drives FG_FSR3_MV_2X.
bool RecordFrameGen(VkCommandBuffer cmd,
                    VkImage swapImage, VkImageView swapView, VkExtent2D swapExtent,
                    u32 frameSlot, bool allowGenerate,
                    VkImageView mvView = VK_NULL_HANDLE,
                    VkExtent2D mvExtent = { 0, 0 });

// True when OptiScaler OptiFG HUD-less FrameGen is active (runs FrameGen on pure 3D before UI pass).
bool WantsHudlessFrameGen();

// Acquires and clears to transparent (0,0,0,0) the per-slot RGBA8 HUD overlay for OptiFG HUDfix.
VkImageView AcquireHudOverlay(VkCommandBuffer cmd, u32 frameSlot,
                              VkExtent2D swapExtent, VkFormat fmt,
                              VkImage* outImg = nullptr);

// Transitions the HUD overlay to SHADER_READ and hardware-blends premultiplied UI over dstView (mid-frame N-0.5).
void CompositeHudOverlay(VkCommandBuffer cmd, u32 frameSlot,
                         VkImageView dstView, VkExtent2D swapExtent);

// Low-latency GPU pacing when FrameGen is active.
void PaceBeforePresent(u64 justSubmittedTl);

// Schedules the background half-frame pacer thread (OgsrVkFG) to present real frame N at the half-frame beat.
// Optional hudOverlayView (OptiFG HUDfix) composites premultiplied UI over pure 3D real frame N in 1 pass.
void SchedulePacedRealPresent(u32 frameSlot, u64 timelineValue, VkExtent2D swapExtent, float realFrameMs,
                              VkImageView hudOverlayView = VK_NULL_HANDLE);

// Cancels any sleeping half-frame job and waits for any in-flight pacer submit to finish.
void WaitPendingFrameGenPresent(bool waitGpuFence = false);

// Drops temporal upscaler, TAA & FrameGen history (call on Android pause/resume or swapchain recreate).
void ResetHistory();

// Live telemetry snapshot for the detailed FPS HUD & 60 FPS Auto-Tuner.
struct Stats
{
    float       realFps          = 0.0f;
    float       genFps           = 0.0f;
    float       totalFps         = 0.0f;
    float       fgHalfMs         = 0.0f;
    int         activeMode       = 0;
    int         quality          = 2;
    int         aaMode           = 0;
    int         sharpMode        = 0;
    int         fgMode           = 0;
    bool        hudlessActive    = false;
    u32         renderW          = 0;
    u32         renderH          = 0;
    u32         outW             = 0;
    u32         outH             = 0;
    bool        coopMatrixActive = false;
    bool        qcomOfReady      = false;
    const char* modeShortName    = "Bilinear";
    const char* fgShortName      = "Off";
};

void  NotifyExtents(VkExtent2D renderExtent, VkExtent2D outExtent);
Stats GetStats();

// Capability & telemetry helpers.
int  ResolveEffectiveMode(int requestedMode);
int  ResolveEffectiveFgMode(int requestedFgMode);
bool QcomHwReady();
bool QcomOpticalFlowReady();
bool CoopMatrixActive();
bool Fp16Active();
u64  ConsumeFgExtraFrames();

} // namespace Upscaler
} // namespace VK
