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
#include <vector>

// Serialises vkAcquireNextImageKHR / vkQueuePresentKHR / swapchain recreate against the 2x FrameGen pacer thread.
extern std::timed_mutex g_VkSwapchainMx;

// Swapchain management
class CVulkanSwapchain
{
public:
    VkSwapchainKHR           m_Swapchain  = VK_NULL_HANDLE;
    std::vector<VkImage>     m_Images;       // Logical landscape render targets (alias m_PhysicalImages when !m_UsePreRotate)
    std::vector<VkImageView> m_ImageViews;
    VkFormat                 m_Format     = VK_FORMAT_UNDEFINED;
    VkExtent2D               m_Extent     = {};
    u32                      m_ImageCount = 0;

    // Android Hardware Pre-Rotation (VK_SURFACE_TRANSFORM_ROTATE_90/270_BIT_KHR):
    // When active, the swapchain owns portrait physical images (m_PhysicalImages, m_PhysicalExtent)
    // and m_Images holds logical landscape VMA targets rotated onto m_PhysicalImages right before Present.
    bool                          m_UsePreRotate   = false;
    VkSurfaceTransformFlagBitsKHR m_PreTransform   = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkExtent2D                    m_PhysicalExtent = {};
    std::vector<VkImage>          m_PhysicalImages;
    std::vector<VkImageView>      m_PhysicalImageViews;
    std::vector<VmaAllocation>    m_LogicalAllocs;

    // Lazy pre-rotate fullscreen pipeline + per-image descriptors
    std::mutex            m_PreRotMx;
    VkSampler             m_PreRotSampler    = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_PreRotDescLayout = VK_NULL_HANDLE;
    VkPipelineLayout      m_PreRotPipeLayout = VK_NULL_HANDLE;
    VkShaderModule        m_PreRotFs         = VK_NULL_HANDLE;
    VkPipeline            m_PreRotPipe       = VK_NULL_HANDLE;
    VkDescriptorPool      m_PreRotPool       = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_PreRotSets;

    // Android VK_GOOGLE_display_timing hardware frame pacing state
    u64 m_RefreshDurationNs    = 0;
    u32 m_NextPresentId        = 1;
    u64 m_LastActualPresentNs  = 0;
    u64 m_LastTargetPresentNs  = 0;

    // Per-swapchain-image "render finished" semaphores (signaled by the frame's
    // queue submit, waited by vkQueuePresentKHR). MUST be indexed by the acquired
    // imageIndex, NOT by frame-in-flight: a binary semaphore signaled by submit is
    // only freed once its present has executed, and an image isn't re-acquired
    // until its present completed — so a per-image semaphore is guaranteed
    // unsignaled before the next submit re-signals it. Indexing by frame-in-flight
    // (acquire can return images in any order) lets a submit re-signal a semaphore
    // a pending present still owns → VUID-vkQueueSubmit-pSignalSemaphores-00067.
    std::vector<VkSemaphore> m_RenderFinished;

    // Depth buffer
    VkImage       m_DepthImage      = VK_NULL_HANDLE;
    VkImageView   m_DepthView       = VK_NULL_HANDLE;
    VkImageView   m_DepthImageView  = VK_NULL_HANDLE;  // Alias for m_DepthView (for compatibility)
    VmaAllocation m_DepthAllocation = VK_NULL_HANDLE;
    VkFormat      m_DepthFormat     = VK_FORMAT_D32_SFLOAT;
    VkExtent2D    m_DepthExtent     = { 0, 0 };        // depth may be < m_Extent when DLSS renders below display
    u64           m_DepthGeneration = 0;               // bumped on every CreateDepthResources() (handle-recycle guard)

    bool m_IsMinimized = false;
    std::atomic<bool> m_NeedsSurfaceRecreate{ false };
    std::atomic<bool> m_NeedsSwapchainRecreate{ false };

    // Whether any pass wrote to the swapchain this frame (set by phase_combine / EndUIPass)
    bool m_bRenderedThisFrame = false;

    // Current frame tracking
    VkImage       m_CurrentImage     = VK_NULL_HANDLE;
    VkImageView   m_CurrentImageView = VK_NULL_HANDLE;
    u32           m_CurrentImageIndex = 0;

public:
    void Create(u32 width, u32 height);
    void Destroy(bool keepDepth = false);
    void Recreate(u32 width, u32 height);
    void MarkNeedsRecreate(bool surfaceLost);

    // Recreate the scene depth at a specific extent (DLSS render<display). No-op when
    // unchanged. Caller (CRender::Begin) MUST ensure the GPU is idle w.r.t. the old
    // depth (quality/size change only — rare). Updates m_DepthView/m_DepthImage;
    // depth-sampling passes rebind the view every frame, so they pick up the new handle.
    void ResizeDepth(VkExtent2D extent);

    u32 AcquireNextImage(VkSemaphore semaphore, VkFence fence = VK_NULL_HANDLE);
    void Present(VkSemaphore waitSemaphore, u32 imageIndex);

    // Pre-rotation: copies & rotates logical landscape m_Images[imageIndex] onto m_PhysicalImages[imageIndex]
    // and leaves m_PhysicalImages[imageIndex] in PRESENT_SRC_KHR. No-op when !m_UsePreRotate.
    bool IsPreRotated() const { return m_UsePreRotate; }
    void BlitPreRotateToPhysical(VkCommandBuffer cmd, u32 imageIndex,
                                 VkImageLayout srcCurrentLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                 bool trackFrameGraph = true);

#ifdef VK_GOOGLE_display_timing
    // Populates VkPresentTimesInfoGOOGLE for smooth hardware VSYNC pacing when supported & enabled.
    bool PreparePresentTiming(VkPresentTimeGOOGLE& outTime, VkPresentTimesInfoGOOGLE& outInfo, u64 overrideIntervalNs = 0);
#endif

    bool ShouldRender() const { return !m_IsMinimized && m_Swapchain != VK_NULL_HANDLE; }

    // The settings the present mode was chosen from (rs_v_sync, r_fps_lock off). They are
    // live console values; AcquireNextImage rebuilds the swapchain when they move, so the
    // options screen applies them without a vid_restart.
    static u32 PresentKey();
    u32        m_PresentKey = 0;

    // Accessors
    u32 GetWidth() const { return m_Extent.width; }
    u32 GetHeight() const { return m_Extent.height; }
    VkFormat GetFormat() const { return m_Format; }
    VkImage GetCurrentImage() const { return m_CurrentImage; }
    VkImageView GetCurrentImageView() const { return m_CurrentImageView; }

private:
    VkSurfaceFormatKHR ChooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& availableFormats);
    VkPresentModeKHR ChoosePresentMode(const std::vector<VkPresentModeKHR>& availablePresentModes);
    VkExtent2D ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities, u32 width, u32 height);

    // Depth buffer
    void CreateDepthResources();
    void DestroyDepthResources();
    void DestroyPreRotateResources(bool destroyPipeline);
    bool EnsurePreRotatePipeline();
    VkFormat FindDepthFormat();
    VkFormat FindSupportedFormat(const std::vector<VkFormat>& candidates, VkImageTiling tiling, VkFormatFeatureFlags features);
};

// Глобальный экземпляр
extern CVulkanSwapchain Swapchain;
