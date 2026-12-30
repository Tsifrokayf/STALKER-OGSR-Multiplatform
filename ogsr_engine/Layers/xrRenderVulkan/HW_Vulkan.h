// xrRenderVulkan - Vulkan renderer for X-Ray Engine
// Copyright (c) 2024-2026 Egor Babushkin (https://github.com/babasha)
//
// Original work, "declared otherwise" per the root LICENSE.md. Non-commercial
// use only (per the X-Ray Engine license); redistribution in source or binary
// form must keep this notice and credit the author in-game (credits or splash).

#pragma once
#include "vk_core.h"
#include <atomic>
#include <mutex>
#include "HWCaps_Vulkan.h"

// Аналог CHW из DirectX, но для Vulkan (переименован чтобы избежать конфликта с R4)
class CVulkanHW : public pureAppActivate, public pureAppDeactivate
{
public:
    // Vulkan Core handles
    VkInstance              m_Instance       = VK_NULL_HANDLE;
    VkPhysicalDevice        m_PhysicalDevice = VK_NULL_HANDLE;
    VkDevice                m_Device         = VK_NULL_HANDLE;
    VkSurfaceKHR            m_Surface        = VK_NULL_HANDLE;

    // Queues.
    // Compute/Transfer prefer DEDICATED families (async-capable) and fall back to
    // the graphics family when the GPU exposes none — in that case the handle
    // aliases m_GraphicsQueue and the *Family index equals m_GraphicsFamily, so
    // any future async submit must check `m_ComputeFamily != m_GraphicsFamily`
    // before assuming real overlap. Layer 1 only discovers + creates them; no
    // async submission is wired yet (see HW_Vulkan.cpp FindQueueFamilies).
    VkQueue     m_GraphicsQueue  = VK_NULL_HANDLE;
    VkQueue     m_PresentQueue   = VK_NULL_HANDLE;
    VkQueue     m_ComputeQueue   = VK_NULL_HANDLE;
    VkQueue     m_TransferQueue  = VK_NULL_HANDLE;
    VkQueue     m_FrameGenQueue  = VK_NULL_HANDLE; // Optional 2nd high-priority graphics/present queue for 2x FrameGen pacer
    u32         m_GraphicsFamily = UINT32_MAX;
    u32         m_PresentFamily  = UINT32_MAX;
    u32         m_ComputeFamily  = UINT32_MAX;
    u32         m_TransferFamily = UINT32_MAX;
    u32         m_GraphicsQueueCount      = 1;
    bool        m_bDedicatedFrameGenQueue = false;

    // Memory allocator
    VmaAllocator m_Allocator = VK_NULL_HANDLE;

    // Command pool for transfer operations
    VkCommandPool m_TransferCommandPool = VK_NULL_HANDLE;

    // Capabilities (аналог Caps из DX11)
    VulkanCaps Caps;

    // Bindless descriptor indexing support (Vulkan 1.2 core)
    bool m_bBindlessSupported = false;

    // Hardware ray tracing support (VK_KHR_ray_query + acceleration_structure)
    bool m_bRayQuerySupported = false;

    // tessellationShader device feature (world heightmap tessellation, R4 TESS_HM)
    bool m_bTessellationSupported = false;
    // Texture block compression device features: BC1-7 (desktop / Adreno 7xx+) vs ASTC (mobile).
    // When m_bBCTextureSupported is false (e.g. ARM Mali, older Adreno), vk_texture.cpp decodes
    // BC1-BC7 textures via bcdec into RGBA8/R8/RG8/RGBA16F before upload.
    bool m_bBCTextureSupported   = false;
    bool m_bASTCTextureSupported = false;
    // Exact samples-passed in occlusion queries (VK_QUERY_CONTROL_PRECISE_BIT).
    // Diagnostics only — the tree ledger's fill counter and r_fsinv_split.
    bool m_bOcclusionQueryPrecise = false;

    // VK_NV_device_diagnostic_checkpoints: named GPU progress markers, readable
    // AFTER a device loss — turns a TDR/DEVICE_LOST into "hung between pass X and Y"
    // in the log (see VK::Prof::DumpCheckpoints).
    bool m_bCheckpointsSupported = false;

    // Variable Rate Shading — VK_KHR_fragment_shading_rate (attachment-based):
    // coarse-shade distant/peripheral pixels via a shading-rate image. m_VRSTexelSize
    // is the SRI tile size queried from the device (NVIDIA = 16x16).
    bool       m_bVRSSupported = false;
    VkExtent2D m_VRSTexelSize  = { 16, 16 };
    // pipelineFragmentShadingRate: a per-pipeline coarse rate (no SRI image). Used to
    // 2x2-shade the volumetric light cones (low-freq media) — see vk_pass_lightcones.
    bool       m_bVRSPipelineSupported = false;

    // VK_EXT_memory_budget: real per-heap VRAM budget/usage (VMA queries the OS +
    // driver rather than guessing). Feeds the texture streamer's residency budget
    // and the ResourcesGetMemoryUsage report. See GetVramBudget() below.
    bool       m_bMemoryBudgetSupported   = false;
    // VK_EXT_memory_priority: per-allocation eviction priority (0..1). Streamable
    // world textures get LOW priority so the driver spills THEM to system RAM under
    // pressure before touching render targets / VSM / geometry (HIGH priority).
    bool       m_bMemoryPrioritySupported = false;
    // VK_KHR_pipeline_executable_properties — the driver's own register/occupancy
    // readout for a compiled pipeline. Costs nothing until a pipeline is created
    // with the capture bit (r_pipe_stats).
    bool       m_bPipeStatsSupported = false;

    // Super-Resolution upscaler & FrameGen hardware capabilities:
    //   m_bFloat16Supported:       Vulkan 1.2 shaderFloat16 (FP16 Residual CNN AI SR)
    //   m_bQcomImageProcSupported: VK_QCOM_image_processing textureSampleWeighted (Adreno HW polyphase SR)
    //   m_bOpticalFlowSupported:   VK_NV_optical_flow (Adreno 8xx fixed-function HW Optical Flow Engine, 8x8 R8->RGBA16F)
    //   m_bCoopMatrixSupported:    VK_KHR_cooperative_matrix (Adreno 850 HW Matrix/Tensor cores, 64x16x16 FP16)
    bool       m_bFloat16Supported       = false;
    bool       m_bQcomImageProcSupported = false;
    bool       m_bOpticalFlowSupported   = false;
    bool       m_bCoopMatrixSupported    = false;

    // Android Frame Pacing (VK_GOOGLE_display_timing): hardware refresh duration + presentation timestamps
    bool       m_bDisplayTimingSupported = false;
#ifdef VK_GOOGLE_display_timing
    PFN_vkGetRefreshCycleDurationGOOGLE   m_pfnGetRefreshCycleDuration   = nullptr;
    PFN_vkGetPastPresentationTimingGOOGLE m_pfnGetPastPresentationTiming = nullptr;
#endif

    // Window handle (аналог m_hWnd из DX11)
    HWND m_hWnd = nullptr;

    VkDebugUtilsMessengerEXT m_DebugMessenger = VK_NULL_HANDLE;

public:
    CVulkanHW();
    ~CVulkanHW();

    // Основные методы (аналог DX11)
    bool CreateDevice(HWND hWnd);  // Returns true on success, false on error
    void DestroyDevice();
    void Reset(HWND hWnd);

    // Android surface lifecycle (minimize / background -> ANativeWindow destroy -> resume recreate)
    std::atomic<bool> m_bAndroidSuspended{ false };
    bool IsAndroidSuspended() const { return m_bAndroidSuspended.load(std::memory_order_acquire); }
    void SuspendSurface();
    bool RecreateSurfaceAndSwapchain(u32 hintW = 0, u32 hintH = 0);

    // App activation/deactivation
    virtual void OnAppActivate() override;
    virtual void OnAppDeactivate() override;

    // Single-time command helpers (for buffer uploads, etc.)
    VkCommandBuffer BeginSingleTimeCommands();
    void EndSingleTimeCommands(VkCommandBuffer cmd);

    // Accessor methods
    VmaAllocator GetAllocator() const { return m_Allocator; }
    VkDevice GetDevice() const { return m_Device; }

    // Real device-local VRAM budget/usage in bytes, summed over all DEVICE_LOCAL
    // heaps. When VK_EXT_memory_budget is active these are the driver's live figures
    // (what the OS + other apps actually left us); otherwise they fall back to the
    // static heap size (budget) and VMA's own bookkeeping (usage). Safe to call every
    // frame — VMA caches the vkGetPhysicalDeviceMemoryProperties2 query internally.
    void GetVramBudget(VkDeviceSize& outUsage, VkDeviceSize& outBudget) const;

    // ⚠Switch: the driver's live budget is NVK's os_get_available_system_memory = newlib mallinfo(), a walk of
    // the whole heap under the malloc lock (📏08-10-2026 v242-v244: 19-24 ms, [rt prof] pb.mem / rt.profbegin,
    // about every 25 s -- VMA refetched it every 30 allocations). There VMA runs WITHOUT the budget extension and
    // this reads the driver figures by hand, at level load only; GetVramBudget carries them forward with VMA's
    // own block total in between -- the same extrapolation VMA does between its fetches.
    void RefreshDriverBudget();
    bool         m_bManualBudget   = false;
    bool         m_drvBudgetValid  = false;
    VkDeviceSize m_drvUsage0 = 0, m_drvBudget0 = 0, m_vmaBlocks0 = 0;

private:
    // Вспомогательные методы
    bool FindQueueFamilies();
    bool CreateLogicalDevice();
    bool CreateVMA();
};

// Глобальный экземпляр Vulkan HW (переименован чтобы избежать конфликта с R4)
extern ECORE_API CVulkanHW VulkanHW;

// RENDER_THREAD_PLAN step 10: the graphics/present/compute queues are one VkQueue per family and
// vkQueueSubmit / vkQueuePresentKHR / vkQueueWaitIdle are externally synchronised. Every call site takes this
// (the immediate path from loader threads, Submit/Present from the render side, async compute, debug waits).
extern std::mutex g_VkQueueMx;
extern std::mutex g_VkFgQueueMx;

// vkDeviceWaitIdle needs EVERY queue externally synchronised, and the main thread submits (immediate uploads) while the render
// thread may resize a target. Two-slot pipeline: always wait through here so the wait and those submits exclude each other.
// Never call it while holding g_VkQueueMx or g_VkFgQueueMx (non-recursive).
inline VkResult VK_DeviceWaitIdleLocked()
{
    std::scoped_lock lk(g_VkQueueMx, g_VkFgQueueMx);
    return vkDeviceWaitIdle(VulkanHW.m_Device);
}
