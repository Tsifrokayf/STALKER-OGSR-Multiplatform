// xrRenderVulkan - Vulkan renderer for X-Ray Engine
// Copyright (c) 2024-2026 Egor Babushkin (https://github.com/babasha)
//
// Original work, "declared otherwise" per the root LICENSE.md. Non-commercial
// use only (per the X-Ray Engine license); redistribution in source or binary
// form must keep this notice and credit the author in-game (credits or splash).

#include "stdafx.h"
#include "../../xrCore/load_prof.h" // [rt prof]: named parts of a slow render-thread job
#include "vk_swapchain.h"
#include "vk_upscaler.h"
#include "HW_Vulkan.h"
#include "vk_barriers.h"
#include "vk_descriptors.h"
#include "vk_fullscreen.h"
#include "vk_shaders.h"
#include "vk_vram_stats.h"

std::timed_mutex g_VkSwapchainMx;
#include "vk_profiler.h"   // VK::Prof::DumpCheckpoints — GPU-hang post-mortem
#include "vk_framegraph.h" // VK::g_FrameGraph.Forget — drop layout entries on recreate

extern int ps_r_vk_prerotate;
extern int ps_r_vk_frame_pacing;

// Глобальный экземпляр
CVulkanSwapchain Swapchain;

// Выбор формата surface
VkSurfaceFormatKHR CVulkanSwapchain::ChooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& availableFormats)
{
    // Предпочитаем BGRA8 UNORM (без автоматической гамма-коррекции)
    // X-Ray Engine D3D11 не использует sRGB конверсию, поэтому для совместимости
    // цветов используем UNORM формат. Иначе текстуры будут выглядеть слишком яркими
    // и с розоватым оттенком из-за двойной гамма-коррекции.
    for (const auto& format : availableFormats) {
        if (format.format == VK_FORMAT_B8G8R8A8_UNORM) {
            Msg("[Vulkan] Selected BGRA8 UNORM swapchain format (D3D11 compatible)");
            return format;
        }
    }

    // Fallback: BGRA8 SRGB (если UNORM недоступен)
    for (const auto& format : availableFormats) {
        if (format.format == VK_FORMAT_B8G8R8A8_SRGB &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            Msg("[Vulkan] WARNING: Using SRGB swapchain format, colors may differ from D3D11");
            return format;
        }
    }

    // Fallback: первый доступный
    Msg("[Vulkan] WARNING: Using fallback swapchain format");
    return availableFormats[0];
}

#ifdef __SWITCH__
extern "C" int g_xr_nx_present_mode;   // xr_3da/x_ray.cpp, nx_present.txt (v118)
extern "C" int g_xr_nx_swap_images;    // xr_3da/x_ray.cpp, nx_present.txt "img=N" (v119)
#endif

extern u32 g_dwFPSlimit;   // xr_3da/device.cpp, r_fps_lock (0 = nofpslock)

u32 CVulkanSwapchain::PresentKey()
{
    return (psDeviceFlags.test(rsVSync) ? 1u : 0u)
         | (g_dwFPSlimit == 0 ? 2u : 0u)
         | (ps_r_vk_prerotate ? 4u : 0u);
}

// Выбор present mode
VkPresentModeKHR CVulkanSwapchain::ChoosePresentMode(const std::vector<VkPresentModeKHR>& availablePresentModes)
{
    auto has = [&](VkPresentModeKHR m) {
        return std::find(availablePresentModes.begin(), availablePresentModes.end(), m)
               != availablePresentModes.end();
    };

    // Launch-param overrides. FIFO (steady, every-frame vsync) is the most
    // compatible present mode for screen-recording / capture software — MAILBOX
    // lets the driver silently DROP already-queued frames, which OBS & co. see
    // as stutter/instability. Give the user a lever to force it (or to go fully
    // uncapped) without a rebuild.
    const bool forceVsync = Core.Params && strstr(Core.Params, "-vsync");
    const bool noVsync    = Core.Params && strstr(Core.Params, "-no_vsync");
#ifdef __SWITCH__
    {   // v118: one-shot nx_present.txt (x_ray.cpp) -- 1 immediate, 2 fifo_relaxed, 3 mailbox; 0 = the usual choice.
        static const VkPresentModeKHR kWant[4] = {VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR,
                                                  VK_PRESENT_MODE_FIFO_RELAXED_KHR, VK_PRESENT_MODE_MAILBOX_KHR};
        static const char* const kName[4] = {"FIFO", "IMMEDIATE", "FIFO_RELAXED", "MAILBOX"};
        const int w = g_xr_nx_present_mode;
        if (w > 0 && w < 4) {
            if (has(kWant[w])) { Msg("[Vulkan] Using %s present mode (nx_present.txt)", kName[w]); return kWant[w]; }
            Msg("![Vulkan] nx_present.txt asked for %s, the surface does not offer it -- usual choice", kName[w]);
        }
    }
#endif

    if (forceVsync) {
        Msg("[Vulkan] Using FIFO present mode (vsync — forced by -vsync, recorder-friendly)");
        return VK_PRESENT_MODE_FIFO_KHR;  // guaranteed available by the spec
    }
    if (noVsync && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
        Msg("[Vulkan] Using IMMEDIATE present mode (-no_vsync — uncapped, may tear)");
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }

    // ⭐rs_v_sync — the options-screen checkbox. It was bound to a psDeviceFlags
    // bit that no line of Vulkan code read: the present mode came from the launch
    // params and nothing else, so the box toggled and the frame pacing did not.
    // The launch params stay ABOVE it on purpose — they are a deliberate override
    // for a capture session and should not be argued with by a saved config.
    // Needs `vid_restart`; the swapchain owns the present mode.
    if (psDeviceFlags.test(rsVSync)) {
        Msg("[Vulkan] Using FIFO present mode (vsync — rs_v_sync on)");
        return VK_PRESENT_MODE_FIFO_KHR;  // guaranteed available by the spec
    }

#ifndef __SWITCH__
    // ⭐r_fps_lock "nofpslock" means NO CAP, and MAILBOX is not that. On Windows the
    // NVIDIA driver presents MAILBOX through a DXGI flip chain that releases images at
    // the refresh rate, so "unlimited" sat flat at the monitor's 240 Hz. 📏03-10.
    // IMMEDIATE is the only mode that never waits for a vblank (it may tear outside a
    // G-SYNC/FreeSync range — that is the deal the player picked). With a limit set,
    // MAILBOX stays: the limiter paces the frames and nothing tears.
    if (g_dwFPSlimit == 0 && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
        Msg("[Vulkan] Using IMMEDIATE present mode (r_fps_lock off — uncapped, may tear)");
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
#endif

    // NB (DLSS-G): the FG plugin reports "VSync with FG: not supported" — Frame
    // Generation wants vsync OFF (its pacer owns frame timing). FIFO (= vsync) makes
    // the pacer fight it (SyncInterval 0<->1 toggling -> "Out of order frame - skip
    // the present"), so we do NOT force FIFO here. MAILBOX below is vsync-off-ish
    // (no tearing, no hard vsync) and was the most stable with FG; for the cleanest
    // FG pacing use -no_vsync (IMMEDIATE) above.

    // Default: MAILBOX (triple buffering, low latency) when available.
    if (has(VK_PRESENT_MODE_MAILBOX_KHR)) {
        Msg("[Vulkan] Using MAILBOX present mode (triple buffering)");
        return VK_PRESENT_MODE_MAILBOX_KHR;
    }

    // Fallback: FIFO (vsync, always available)
    Msg("[Vulkan] Using FIFO present mode (vsync)");
    return VK_PRESENT_MODE_FIFO_KHR;
}

// Выбор extent
VkExtent2D CVulkanSwapchain::ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities, u32 width, u32 height)
{
    if (capabilities.currentExtent.width != UINT32_MAX) {
        return capabilities.currentExtent;
    }

    VkExtent2D actualExtent = { width, height };

    actualExtent.width = std::max(capabilities.minImageExtent.width,
                                   std::min(capabilities.maxImageExtent.width, actualExtent.width));
    actualExtent.height = std::max(capabilities.minImageExtent.height,
                                    std::min(capabilities.maxImageExtent.height, actualExtent.height));

    return actualExtent;
}

// Создание swapchain
void CVulkanSwapchain::Create(u32 width, u32 height)
{
    // Проверка на минимизацию / потерянный surface
    if (VulkanHW.m_Device == VK_NULL_HANDLE || VulkanHW.m_Surface == VK_NULL_HANDLE || width == 0 || height == 0) {
        Msg("[Vulkan] Window minimized or surface absent, skipping swapchain creation");
        m_IsMinimized = true;
        return;
    }

    // Получаем capabilities
    VkSurfaceCapabilitiesKHR capabilities{};
    VkResult capRes = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VulkanHW.m_PhysicalDevice, VulkanHW.m_Surface, &capabilities);
    if (capRes != VK_SUCCESS) {
        Msg("![Vulkan] vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed (%d) — deferring swapchain creation", capRes);
        m_IsMinimized = true;
        if (capRes == VK_ERROR_SURFACE_LOST_KHR)
            m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
        return;
    }

    // Получаем форматы
    u32 formatCount = 0;
    VkResult fmtRes = vkGetPhysicalDeviceSurfaceFormatsKHR(VulkanHW.m_PhysicalDevice, VulkanHW.m_Surface, &formatCount, nullptr);
    if (fmtRes != VK_SUCCESS || formatCount == 0) {
        Msg("![Vulkan] vkGetPhysicalDeviceSurfaceFormatsKHR failed (%d, count=%u)", fmtRes, formatCount);
        m_IsMinimized = true;
        if (fmtRes == VK_ERROR_SURFACE_LOST_KHR)
            m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
        return;
    }
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(VulkanHW.m_PhysicalDevice, VulkanHW.m_Surface, &formatCount, formats.data());

    // Получаем present modes
    u32 presentModeCount = 0;
    VkResult pmRes = vkGetPhysicalDeviceSurfacePresentModesKHR(VulkanHW.m_PhysicalDevice, VulkanHW.m_Surface, &presentModeCount, nullptr);
    if (pmRes != VK_SUCCESS || presentModeCount == 0) {
        Msg("![Vulkan] vkGetPhysicalDeviceSurfacePresentModesKHR failed (%d, count=%u)", pmRes, presentModeCount);
        m_IsMinimized = true;
        if (pmRes == VK_ERROR_SURFACE_LOST_KHR)
            m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
        return;
    }
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(VulkanHW.m_PhysicalDevice, VulkanHW.m_Surface, &presentModeCount, presentModes.data());

    {   // v118: what the surface offers (the Switch run picked FIFO by fallback -- MAILBOX absent?)
        string256 ms; ms[0] = 0;
        for (VkPresentModeKHR m : presentModes) {
            const char* n = m == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : m == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX"
                          : m == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : m == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "FIFO_RELAXED" : "other";
            xr_strcat(ms, n); xr_strcat(ms, " ");
        }
        Msg("[Vulkan] Surface present modes: %s", ms);
    }

    // Выбираем параметры
    VkSurfaceFormatKHR surfaceFormat = ChooseSurfaceFormat(formats);
    VkPresentModeKHR presentMode = ChoosePresentMode(presentModes);
    m_PresentKey = PresentKey();
    VkExtent2D extent = ChooseSwapExtent(capabilities, width, height);
    if (extent.width == 0 || extent.height == 0) {
        Msg("[Vulkan] Surface extent is 0x0 — window minimized, deferring swapchain creation");
        m_IsMinimized = true;
        return;
    }

    // Количество images (triple buffering; 6 on Android so 3 frames-in-flight + display + 2x FrameGen pacer never starve)
    u32 imageCount = capabilities.minImageCount + 1;
#ifdef __ANDROID__
    if (imageCount < 6u) imageCount = 6u;
#endif
#ifdef __SWITCH__
    // v119: on Horizon a submission's acquire wait is enqueued ahead of the WHOLE frame, so the scene cannot start
    // until the display gives an image back; more images = the next one is usually free already.
    Msg("[Vulkan] Surface image count: min %u max %u", capabilities.minImageCount, capabilities.maxImageCount);
    if (g_xr_nx_swap_images > 0) {
        imageCount = (u32)g_xr_nx_swap_images < capabilities.minImageCount ? capabilities.minImageCount : (u32)g_xr_nx_swap_images;
        Msg("[Vulkan] Swapchain image count %u requested by nx_present.txt", imageCount);
    }
#endif
    if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
        imageCount = capabilities.maxImageCount;
    }

    Msg("[Vulkan] Creating swapchain: %dx%d, %u images", extent.width, extent.height, imageCount);

    // Создаём swapchain
    VkSwapchainCreateInfoKHR createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    createInfo.surface = VulkanHW.m_Surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                            (capabilities.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT));

    u32 queueFamilyIndices[] = { VulkanHW.m_GraphicsFamily, VulkanHW.m_PresentFamily };

    if (VulkanHW.m_GraphicsFamily != VulkanHW.m_PresentFamily) {
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = 2;
        createInfo.pQueueFamilyIndices = queueFamilyIndices;
    } else {
        createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        createInfo.queueFamilyIndexCount = 0;
        createInfo.pQueueFamilyIndices = nullptr;
    }

    createInfo.preTransform = capabilities.currentTransform;
    m_UsePreRotate = false;
    m_PreTransform = createInfo.preTransform;
    m_PhysicalExtent = extent;
#ifdef __ANDROID__
    Msg("[Vulkan] Surface transform: current 0x%x, supported 0x%x (r_vk_prerotate=%d)",
        capabilities.currentTransform, capabilities.supportedTransforms, ps_r_vk_prerotate);
    const bool is90or270 = (capabilities.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
                            capabilities.currentTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR);
    if (ps_r_vk_prerotate && is90or270) {
        // Hardware pre-rotation: match panel's native portrait orientation (swapped extent)
        // so SurfaceFlinger gets preTransform == currentTransform (zero SUBOPTIMAL, direct HWC scanout).
        VkExtent2D physExt = { extent.height, extent.width };
        physExt.width  = std::max(capabilities.minImageExtent.width,  std::min(capabilities.maxImageExtent.width,  physExt.width));
        physExt.height = std::max(capabilities.minImageExtent.height, std::min(capabilities.maxImageExtent.height, physExt.height));
        createInfo.preTransform = capabilities.currentTransform;
        createInfo.imageExtent  = physExt;
        m_UsePreRotate   = true;
        m_PreTransform   = capabilities.currentTransform;
        m_PhysicalExtent = physExt;
        Msg("[Vulkan] Hardware Pre-Rotation ENABLED: logical %ux%u -> physical swapchain %ux%u (transform 0x%x)",
            extent.width, extent.height, physExt.width, physExt.height, (unsigned)m_PreTransform);
    } else if (capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        createInfo.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        m_PreTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    }
#endif
    createInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;

    VkResult scRes = vkCreateSwapchainKHR(VulkanHW.m_Device, &createInfo, nullptr, &m_Swapchain);
    if (scRes != VK_SUCCESS || m_Swapchain == VK_NULL_HANDLE) {
        Msg("![Vulkan] vkCreateSwapchainKHR failed (%d) — deferring recovery", scRes);
        m_Swapchain = VK_NULL_HANDLE;
        m_UsePreRotate = false;
        m_IsMinimized = true;
        if (scRes == VK_ERROR_SURFACE_LOST_KHR || scRes == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
            m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
        else
            m_NeedsSwapchainRecreate.store(true, std::memory_order_release);
        return;
    }

    // Получаем swapchain images
    vkGetSwapchainImagesKHR(VulkanHW.m_Device, m_Swapchain, &imageCount, nullptr);
    std::vector<VkImage> rawSwapImages(imageCount);
    vkGetSwapchainImagesKHR(VulkanHW.m_Device, m_Swapchain, &imageCount, rawSwapImages.data());

    m_Format = surfaceFormat.format;
    m_Extent = extent; // Always logical landscape extent for 3D, upscalers, FrameGen, UI, ImGui
    m_ImageCount = imageCount;

    auto makeView = [&](VkImage img) -> VkImageView {
        VkImageViewCreateInfo viewInfo = {};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = img;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = m_Format;
        viewInfo.components = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
        viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageView v = VK_NULL_HANDLE;
        VK_CHECK(vkCreateImageView(VulkanHW.m_Device, &viewInfo, nullptr, &v));
        return v;
    };

    if (m_UsePreRotate) {
        m_PhysicalImages = std::move(rawSwapImages);
        m_PhysicalImageViews.resize(imageCount);
        m_Images.resize(imageCount, VK_NULL_HANDLE);
        m_ImageViews.resize(imageCount, VK_NULL_HANDLE);
        m_LogicalAllocs.resize(imageCount, VK_NULL_HANDLE);
        for (u32 i = 0; i < imageCount; ++i) {
            m_PhysicalImageViews[i] = makeView(m_PhysicalImages[i]);

            VkImageCreateInfo lci{};
            lci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            lci.imageType     = VK_IMAGE_TYPE_2D;
            lci.format        = m_Format;
            lci.extent        = { m_Extent.width, m_Extent.height, 1 };
            lci.mipLevels     = 1;
            lci.arrayLayers   = 1;
            lci.samples       = VK_SAMPLE_COUNT_1_BIT;
            lci.tiling        = VK_IMAGE_TILING_OPTIMAL;
            lci.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                              | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            lci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            VmaAllocationCreateInfo vaci{};
            vaci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            VK_CHECK(VK::Vram::CreateImage(VulkanHW.m_Allocator, &lci, &vaci,
                                           &m_Images[i], &m_LogicalAllocs[i], nullptr));
            m_ImageViews[i] = makeView(m_Images[i]);
        }
    } else {
        m_PhysicalImages.clear();
        m_PhysicalImageViews.clear();
        m_LogicalAllocs.clear();
        m_Images = std::move(rawSwapImages);
        m_ImageViews.resize(imageCount);
        for (u32 i = 0; i < imageCount; i++) {
            m_ImageViews[i] = makeView(m_Images[i]);
        }
    }

    // Query display refresh cycle duration via VK_GOOGLE_display_timing if supported.
    m_RefreshDurationNs   = 0;
    m_LastActualPresentNs = 0;
    m_LastTargetPresentNs = 0;
#ifdef VK_GOOGLE_display_timing
    if (VulkanHW.m_bDisplayTimingSupported && VulkanHW.m_pfnGetRefreshCycleDuration) {
        VkRefreshCycleDurationGOOGLE rcd{};
        if (VulkanHW.m_pfnGetRefreshCycleDuration(VulkanHW.m_Device, m_Swapchain, &rcd) == VK_SUCCESS && rcd.refreshDuration > 0) {
            m_RefreshDurationNs = rcd.refreshDuration;
            Msg("[Vulkan] VK_GOOGLE_display_timing refresh cycle: %.3f ms (%.1f Hz)",
                double(m_RefreshDurationNs) * 1e-6, 1e9 / double(m_RefreshDurationNs));
        }
    }
#endif

    // Per-image "render finished" semaphores — one per swapchain image, waited by
    // vkQueuePresentKHR (see m_RenderFinished doc in the header). Created here and
    // destroyed in Destroy() so they track the image set across resizes.
    m_RenderFinished.resize(imageCount);
    for (u32 i = 0; i < imageCount; i++) {
        VkSemaphoreCreateInfo semInfo = {};
        semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(VulkanHW.m_Device, &semInfo, nullptr, &m_RenderFinished[i]));
    }

    // Создаём depth buffer (only if not preserved across swapchain/surface recreate;
    // CRender::Begin_Render's ResizeDepth() adjusts it if renderExtent changed).
    if (m_DepthImage == VK_NULL_HANDLE) {
        m_DepthExtent = { 0, 0 };
        CreateDepthResources();
    }

    m_IsMinimized = false;
    m_NeedsSurfaceRecreate.store(false, std::memory_order_release);
    m_NeedsSwapchainRecreate.store(false, std::memory_order_release);

    Msg("[Vulkan] Swapchain created successfully");
}

// Уничтожение swapchain
void CVulkanSwapchain::Destroy(bool keepDepth)
{
    if (VulkanHW.m_Device == VK_NULL_HANDLE) return;

    VK::Upscaler::WaitPendingFrameGenPresent(true);
    std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx);

    // Уничтожаем depth buffer только при полном закрытии (при сворачивании/resize
    // offscreen VMA depth buffer можно сохранить, чтобы не пересоздавать HZB/дескрипторы).
    if (!keepDepth) {
        DestroyDepthResources();
    }

    // Per-image render-finished semaphores. Recreate() calls vkDeviceWaitIdle
    // first, so no submit/present still references them here.
    for (auto sem : m_RenderFinished) {
        if (sem != VK_NULL_HANDLE) vkDestroySemaphore(VulkanHW.m_Device, sem, nullptr);
    }
    m_RenderFinished.clear();

    // Destroy pre-rotation descriptor sets (and pipeline on full teardown).
    DestroyPreRotateResources(!keepDepth);

    // Уничтожаем image views (logical & physical)
    for (auto imageView : m_ImageViews) {
        if (imageView != VK_NULL_HANDLE) vkDestroyImageView(VulkanHW.m_Device, imageView, nullptr);
    }
    m_ImageViews.clear();
    for (auto imageView : m_PhysicalImageViews) {
        if (imageView != VK_NULL_HANDLE) vkDestroyImageView(VulkanHW.m_Device, imageView, nullptr);
    }
    m_PhysicalImageViews.clear();

    // Drop the frame graph's layout entry for every image BEFORE the swapchain
    // (and with it the images) goes away.
    for (auto image : m_Images) {
        if (image != VK_NULL_HANDLE) VK::g_FrameGraph.Forget(image);
    }
    for (auto image : m_PhysicalImages) {
        if (image != VK_NULL_HANDLE) VK::g_FrameGraph.Forget(image);
    }
    // Free logical VMA images if pre-rotation allocated them.
    if (!m_LogicalAllocs.empty()) {
        for (size_t i = 0; i < m_Images.size() && i < m_LogicalAllocs.size(); ++i) {
            if (m_Images[i] != VK_NULL_HANDLE && m_LogicalAllocs[i] != VK_NULL_HANDLE)
                VK::Vram::DestroyImage(VulkanHW.m_Allocator, m_Images[i], m_LogicalAllocs[i]);
        }
        m_LogicalAllocs.clear();
    }
    m_PhysicalImages.clear();
    m_UsePreRotate = false;

    // Уничтожаем swapchain
    if (m_Swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(VulkanHW.m_Device, m_Swapchain, nullptr);
        m_Swapchain = VK_NULL_HANDLE;
    }

    m_Images.clear();
    m_ImageCount = 0;
    m_CurrentImage = VK_NULL_HANDLE;
    m_CurrentImageView = VK_NULL_HANDLE;
    m_CurrentImageIndex = 0;

    Msg("[Vulkan] Swapchain destroyed");
}

// Пересоздание swapchain (при resize)
void CVulkanSwapchain::Recreate(u32 width, u32 height)
{
    Msg("[Vulkan] Recreating swapchain: %dx%d", width, height);

    // Stop any pending FrameGen half-frame pacer before waiting idle and rebuilding swapchain.
    VK::Upscaler::WaitPendingFrameGenPresent(true);
    VK::Upscaler::ResetHistory();

    // Ждём завершения работы
    VK_DeviceWaitIdleLocked();

    // Уничтожаем старый swapchain (preserve offscreen depth buffer)
    Destroy(true);

    // Создаём новый
    Create(width, height);
}

void CVulkanSwapchain::MarkNeedsRecreate(bool surfaceLost)
{
    if (surfaceLost)
        m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
    else
        m_NeedsSwapchainRecreate.store(true, std::memory_order_release);
}

// Получение следующего image
u32 CVulkanSwapchain::AcquireNextImage(VkSemaphore semaphore, VkFence fence)
{
    if (VulkanHW.IsAndroidSuspended()) {
        return UINT32_MAX;
    }

    // Full surface + swapchain rebuild needed (e.g. Android minimize/resume or VK_ERROR_SURFACE_LOST_KHR).
    if (m_NeedsSurfaceRecreate.load(std::memory_order_acquire) || VulkanHW.m_Surface == VK_NULL_HANDLE) {
        if (!VulkanHW.RecreateSurfaceAndSwapchain()) {
            return UINT32_MAX;
        }
    } else if (m_NeedsSwapchainRecreate.load(std::memory_order_acquire) || m_Swapchain == VK_NULL_HANDLE) {
        const u32 rw = m_Extent.width  ? m_Extent.width  : Device.dwWidth;
        const u32 rh = m_Extent.height ? m_Extent.height : Device.dwHeight;
        Recreate(rw, rh);
        if (m_Swapchain == VK_NULL_HANDLE) {
#ifdef XR_PLATFORM_MOBILE
            if (!VulkanHW.RecreateSurfaceAndSwapchain())
                return UINT32_MAX;
#else
            return UINT32_MAX;
#endif
        }
    }

    // rs_v_sync / r_fps_lock moved since the swapchain was made: rebuild it now, the
    // same way an OUT_OF_DATE acquire does below (that is all vid_restart does here too).
    if (m_Swapchain != VK_NULL_HANDLE && PresentKey() != m_PresentKey) {
        Msg("[Vulkan] Present settings changed (vsync %d, fps lock %s) - recreating swapchain",
            psDeviceFlags.test(rsVSync) ? 1 : 0, g_dwFPSlimit ? "on" : "off");
        Recreate(m_Extent.width, m_Extent.height);
        if (m_Swapchain == VK_NULL_HANDLE)
            return UINT32_MAX;
    }

    u32 imageIndex = 0;
    VkResult result;
    {
        LoadProf::Scope _lp("rt.acquire");
        std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx);
        if (m_Swapchain == VK_NULL_HANDLE) return UINT32_MAX;
        result = vkAcquireNextImageKHR(VulkanHW.m_Device, m_Swapchain, UINT64_MAX, semaphore, fence, &imageIndex);
    }

    if (result == VK_ERROR_SURFACE_LOST_KHR) {
        Msg("[Vulkan] Surface lost during acquire — recreating surface & swapchain");
        if (!VulkanHW.RecreateSurfaceAndSwapchain()) {
            return UINT32_MAX;
        }
        {
            std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx);
            if (m_Swapchain == VK_NULL_HANDLE) return UINT32_MAX;
            result = vkAcquireNextImageKHR(VulkanHW.m_Device, m_Swapchain, UINT64_MAX,
                                           semaphore, fence, &imageIndex);
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            Msg("![Vulkan] Failed to acquire after surface recreate: %d", result);
            if (result == VK_ERROR_SURFACE_LOST_KHR)
                m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
            return UINT32_MAX;
        }
    } else if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        Msg("[Vulkan] Swapchain out of date during acquire - recreating");
        Recreate(m_Extent.width, m_Extent.height);
#ifdef XR_PLATFORM_MOBILE
        if (m_Swapchain == VK_NULL_HANDLE) {
            if (!VulkanHW.RecreateSurfaceAndSwapchain())
                return UINT32_MAX;
        }
#endif
        {
            std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx);
            if (m_Swapchain == VK_NULL_HANDLE) return UINT32_MAX;
            result = vkAcquireNextImageKHR(VulkanHW.m_Device, m_Swapchain, UINT64_MAX,
                                           semaphore, fence, &imageIndex);
        }
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
            Msg("![Vulkan] Failed to acquire after swapchain recreate: %d", result);
            if (result == VK_ERROR_SURFACE_LOST_KHR)
                m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
            return UINT32_MAX;
        }
    } else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        Msg("![Vulkan] Failed to acquire swapchain image: %d", result);
        return UINT32_MAX;
    }

    if (imageIndex >= m_Images.size() || imageIndex >= m_ImageViews.size()) {
        return UINT32_MAX;
    }

    // Update current image tracking
    m_CurrentImageIndex = imageIndex;
    m_CurrentImage = m_Images[imageIndex];
    m_CurrentImageView = m_ImageViews[imageIndex];

    return imageIndex;
}

void CVulkanSwapchain::DestroyPreRotateResources(bool destroyPipeline)
{
    std::lock_guard<std::mutex> lk(m_PreRotMx);
    VkDevice dev = VulkanHW.m_Device;
    if (dev == VK_NULL_HANDLE) return;

    if (m_PreRotPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(dev, m_PreRotPool, nullptr);
        m_PreRotPool = VK_NULL_HANDLE;
    }
    m_PreRotSets.clear();

    if (destroyPipeline) {
        if (m_PreRotPipe != VK_NULL_HANDLE)       { vkDestroyPipeline(dev, m_PreRotPipe, nullptr); m_PreRotPipe = VK_NULL_HANDLE; }
        m_PreRotFs = VK_NULL_HANDLE; // owned by g_ShaderManager
        if (m_PreRotPipeLayout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(dev, m_PreRotPipeLayout, nullptr); m_PreRotPipeLayout = VK_NULL_HANDLE; }
        if (m_PreRotDescLayout != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(dev, m_PreRotDescLayout, nullptr); m_PreRotDescLayout = VK_NULL_HANDLE; }
        if (m_PreRotSampler != VK_NULL_HANDLE)    { vkDestroySampler(dev, m_PreRotSampler, nullptr); m_PreRotSampler = VK_NULL_HANDLE; }
    }
}

bool CVulkanSwapchain::EnsurePreRotatePipeline()
{
    std::lock_guard<std::mutex> lk(m_PreRotMx);
    VkDevice dev = VulkanHW.m_Device;
    if (dev == VK_NULL_HANDLE || !m_UsePreRotate || m_ImageViews.empty()) return false;

    if (m_PreRotSampler == VK_NULL_HANDLE) {
        VkSamplerCreateInfo sci{};
        sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter    = VK_FILTER_NEAREST;
        sci.minFilter    = VK_FILTER_NEAREST;
        sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev, &sci, nullptr, &m_PreRotSampler) != VK_SUCCESS) return false;
    }

    if (m_PreRotDescLayout == VK_NULL_HANDLE) {
        m_PreRotDescLayout = VK::MakeSetLayout(
            { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER },
            VK_SHADER_STAGE_FRAGMENT_BIT, "Swapchain.PreRot");
        if (m_PreRotDescLayout == VK_NULL_HANDLE) return false;
    }

    if (m_PreRotPipeLayout == VK_NULL_HANDLE) {
        VkPushConstantRange pcr{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(int) };
        VkPipelineLayoutCreateInfo plci{};
        plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount         = 1;
        plci.pSetLayouts            = &m_PreRotDescLayout;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges    = &pcr;
        if (vkCreatePipelineLayout(dev, &plci, nullptr, &m_PreRotPipeLayout) != VK_SUCCESS) return false;
    }

    if (m_PreRotPipe == VK_NULL_HANDLE) {
        if (!g_ShaderManager) return false;
        VkShaderModule vs = g_ShaderManager->Load("upscaler.vert.spv");
        m_PreRotFs        = g_ShaderManager->Load("vk_prerotate.frag.spv");
        if (!vs || !m_PreRotFs) return false;
        m_PreRotPipe = VK::Fullscreen::CreatePipeline(
            vs, m_PreRotFs, m_Format, m_PreRotPipeLayout,
            VK::Fullscreen::OpaqueAttachment(), "Swapchain.PreRotate");
        if (m_PreRotPipe == VK_NULL_HANDLE) return false;
    }

    if (m_PreRotSets.size() != m_ImageViews.size()) {
        if (m_PreRotPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(dev, m_PreRotPool, nullptr);
            m_PreRotPool = VK_NULL_HANDLE;
        }
        m_PreRotSets.clear();
        const u32 cnt = u32(m_ImageViews.size());
        m_PreRotPool = VK::MakeDescriptorPool({ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER }, cnt, "Swapchain.PreRot");
        if (m_PreRotPool == VK_NULL_HANDLE) return false;
        m_PreRotSets.resize(cnt, VK_NULL_HANDLE);
        if (!VK::AllocSets(m_PreRotPool, m_PreRotDescLayout, cnt, m_PreRotSets.data(), "Swapchain.PreRot")) {
            m_PreRotSets.clear();
            return false;
        }
        for (u32 i = 0; i < cnt; ++i) {
            VkDescriptorImageInfo imgInfo{};
            imgInfo.sampler     = m_PreRotSampler;
            imgInfo.imageView   = m_ImageViews[i];
            imgInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            VK::DescriptorWriter(m_PreRotSets[i])
                .Image(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, imgInfo)
                .Flush();
        }
    }
    return true;
}

void CVulkanSwapchain::BlitPreRotateToPhysical(VkCommandBuffer cmd, u32 imageIndex,
                                               VkImageLayout srcCurrentLayout, bool trackFrameGraph)
{
    if (!m_UsePreRotate || imageIndex >= m_PhysicalImages.size() || imageIndex >= m_Images.size())
        return;

    if (!EnsurePreRotatePipeline() || imageIndex >= m_PreRotSets.size()) {
        // Safe fallback: transition physical swapchain image to PRESENT_SRC even if shaders not ready yet.
        VK::ImageBarrier(cmd, m_PhysicalImages[imageIndex],
                         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                         VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                         VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
        return;
    }

    if (trackFrameGraph) {
        VK::g_FrameGraph.Track(m_Images[imageIndex], VK_IMAGE_ASPECT_COLOR_BIT, srcCurrentLayout)
            .Require(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    } else {
        VK::ImageBarrier(cmd, m_Images[imageIndex],
                         srcCurrentLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }

    VK::ImageBarrier(cmd, m_PhysicalImages[imageIndex],
                     VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    int rotMode = 0;
    if (m_PreTransform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR)       rotMode = 1;
    else if (m_PreTransform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR) rotMode = 2;
    else if (m_PreTransform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR) rotMode = 3;

    VK::Fullscreen::DrawSimple(cmd, m_PhysicalImageViews[imageIndex], m_PhysicalExtent,
                               m_PreRotPipe, m_PreRotPipeLayout, m_PreRotSets[imageIndex],
                               &rotMode, sizeof(rotMode));

    VK::ImageBarrier(cmd, m_PhysicalImages[imageIndex],
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                     VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
}

#ifdef VK_GOOGLE_display_timing
bool CVulkanSwapchain::PreparePresentTiming(VkPresentTimeGOOGLE& outTime, VkPresentTimesInfoGOOGLE& outInfo, u64 overrideIntervalNs)
{
    if (!ps_r_vk_frame_pacing || !VulkanHW.m_bDisplayTimingSupported || !VulkanHW.m_pfnGetPastPresentationTiming ||
        m_Swapchain == VK_NULL_HANDLE || m_RefreshDurationNs == 0)
        return false;

    // Drain completed presentation timestamps to anchor to real display VSYNC phase.
    u32 count = 0;
    if (VulkanHW.m_pfnGetPastPresentationTiming(VulkanHW.m_Device, m_Swapchain, &count, nullptr) == VK_SUCCESS && count > 0) {
        if (count > 16) count = 16;
        VkPastPresentationTimingGOOGLE past[16];
        if (VulkanHW.m_pfnGetPastPresentationTiming(VulkanHW.m_Device, m_Swapchain, &count, past) == VK_SUCCESS) {
            for (u32 i = 0; i < count; ++i) {
                if (past[i].actualPresentTime > m_LastActualPresentNs)
                    m_LastActualPresentNs = past[i].actualPresentTime;
            }
        }
    }

    u64 targetInterval = overrideIntervalNs;
    if (targetInterval == 0 && g_dwFPSlimit > 0) {
        const u64 fpsNs = 1000000000ULL / u64(g_dwFPSlimit);
        // Quantize to integer multiple of display refresh cycle so frame pacing stays jitter-free.
        const u64 mult = std::max<u64>(1ULL, (fpsNs + m_RefreshDurationNs / 2ULL) / m_RefreshDurationNs);
        targetInterval = mult * m_RefreshDurationNs;
    }

    outTime.presentID = m_NextPresentId++;
    if (targetInterval > m_RefreshDurationNs && m_LastActualPresentNs > 0) {
        // Place desiredPresentTime half a refresh period before the target VSYNC edge so
        // SurfaceFlinger never misses the target refresh by sub-millisecond jitter.
        const u64 base = std::max(m_LastActualPresentNs, m_LastTargetPresentNs);
        const u64 desired = base + targetInterval - (m_RefreshDurationNs / 2ULL);
        outTime.desiredPresentTime = desired;
        m_LastTargetPresentNs = base + targetInterval;
    } else {
        outTime.desiredPresentTime = 0; // ASAP (native refresh rate or uncapped)
    }

    outInfo.sType          = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE;
    outInfo.pNext          = nullptr;
    outInfo.swapchainCount = 1;
    outInfo.pTimes         = &outTime;
    return true;
}
#endif

// Present
void CVulkanSwapchain::Present(VkSemaphore waitSemaphore, u32 imageIndex)
{
    if (VulkanHW.IsAndroidSuspended() || m_Swapchain == VK_NULL_HANDLE) {
        return;
    }

    VkPresentInfoKHR presentInfo = {};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &waitSemaphore;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &m_Swapchain;
    presentInfo.pImageIndices = &imageIndex;
    presentInfo.pResults = nullptr;

    VkResult result = VK_SUCCESS;
    {
        LoadProf::Scope _lp("rt.present"); // with the queue lock's wait
        std::lock_guard<std::timed_mutex> swLk(g_VkSwapchainMx); // lock order: g_VkSwapchainMx -> g_VkQueueMx
        if (m_Swapchain == VK_NULL_HANDLE) return;
#ifdef VK_GOOGLE_display_timing
        VkPresentTimeGOOGLE      pt{};
        VkPresentTimesInfoGOOGLE pti{};
        if (PreparePresentTiming(pt, pti))
            presentInfo.pNext = &pti;
#endif
        std::lock_guard<std::mutex> queueLock(g_VkQueueMx);   // RENDER_THREAD_PLAN step 10: one lock for every queue submit/present/wait
        result = vkQueuePresentKHR(VulkanHW.m_PresentQueue, &presentInfo);
    }

    // SUBOPTIMAL: with pre-rotation active, SUBOPTIMAL means device rotated (e.g. 90 <-> 270) -> rebuild!
    // With IDENTITY fallback, SUBOPTIMAL is expected on every frame -> log once.
    static bool s_said_suboptimal = false;
    if (result == VK_ERROR_SURFACE_LOST_KHR) {
        Msg("[Vulkan] Surface lost during present — flagging surface rebuild");
        m_NeedsSurfaceRecreate.store(true, std::memory_order_release);
    } else if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        Msg("[Vulkan] Swapchain out of date during present — flagging swapchain rebuild");
        m_NeedsSwapchainRecreate.store(true, std::memory_order_release);
    } else if (result == VK_SUBOPTIMAL_KHR) {
        if (m_UsePreRotate) {
            Msg("[Vulkan] Swapchain suboptimal under pre-rotation (orientation changed) — rebuilding swapchain");
            m_NeedsSwapchainRecreate.store(true, std::memory_order_release);
        } else if (!s_said_suboptimal) {
            s_said_suboptimal = true;
            Msg("[Vulkan] Swapchain suboptimal during present (result=%d, normal with IDENTITY preTransform)", result);
        }
    } else if (result != VK_SUCCESS) {
        Msg("![Vulkan] Failed to present swapchain image: %d", result);
        if (result == VK_ERROR_DEVICE_LOST) VK::Prof::DumpCheckpoints("Present");
    }
}

// ============================================================================
// Depth Buffer
// ============================================================================

// Поиск поддерживаемого формата
VkFormat CVulkanSwapchain::FindSupportedFormat(const std::vector<VkFormat>& candidates,
                                                VkImageTiling tiling,
                                                VkFormatFeatureFlags features)
{
    for (VkFormat format : candidates) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(VulkanHW.m_PhysicalDevice, format, &props);

        if (tiling == VK_IMAGE_TILING_LINEAR && (props.linearTilingFeatures & features) == features) {
            return format;
        } else if (tiling == VK_IMAGE_TILING_OPTIMAL && (props.optimalTilingFeatures & features) == features) {
            return format;
        }
    }

    Msg("!Failed to find supported format");
    return VK_FORMAT_UNDEFINED;
}

// Поиск depth формата
VkFormat CVulkanSwapchain::FindDepthFormat()
{
    // Prefer the depth-only D32_SFLOAT. The forward Vulkan renderer never uses
    // stencil (every pipeline leaves stencilAttachmentFormat = UNDEFINED and
    // stencilTestEnable = FALSE). Picking a depth+stencil format would force the
    // depth barrier/view to carry a stencil aspect while the attachment layout is
    // DEPTH_ATTACHMENT_OPTIMAL (depth-only) — that mismatch trips
    // VUID-VkImageMemoryBarrier2-aspectMask-08703. Depth+stencil formats stay as
    // fallbacks (D32_SFLOAT is a mandatory format, so they should never be reached).
    // When the deferred path is un-parked and needs stencil, revisit this.
    std::vector<VkFormat> candidates = {
        VK_FORMAT_D32_SFLOAT,           // 32-bit float depth only (preferred, no stencil)
        VK_FORMAT_D32_SFLOAT_S8_UINT,   // 32-bit float depth + 8-bit stencil (fallback)
        VK_FORMAT_D24_UNORM_S8_UINT,    // 24-bit depth + 8-bit stencil (fallback)
    };

    VkFormat format = FindSupportedFormat(
        candidates,
        VK_IMAGE_TILING_OPTIMAL,
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
    );

    if (format != VK_FORMAT_UNDEFINED) {
        Msg("[Vulkan] Selected depth format: %d", format);
        return format;
    }

    Msg("!Failed to find depth format");
    return VK_FORMAT_D32_SFLOAT;  // Fallback
}

// Создание depth resources
void CVulkanSwapchain::CreateDepthResources()
{
    // Находим подходящий depth format
    m_DepthFormat = FindDepthFormat();

    // Depth defaults to the swapchain extent; ResizeDepth() can shrink it to the DLSS
    // render resolution (render<display upscale). Track the actual depth size separately.
    if (m_DepthExtent.width == 0 || m_DepthExtent.height == 0) m_DepthExtent = m_Extent;

    // Создаём depth image через VMA
    VkImageCreateInfo imageInfo = {};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.extent.width = m_DepthExtent.width;
    imageInfo.extent.height = m_DepthExtent.height;
    imageInfo.extent.depth = 1;
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.format = m_DepthFormat;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // SAMPLED_BIT lets the grass HZB-build compute pass sample this depth buffer
    // (max-reduce into the Hi-Z pyramid). Harmless for attachment usage.
    imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo = {};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    allocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    allocInfo.priority = 1.0f;   // main depth buffer — hot, never evict before streamable textures

    VK_CHECK(VK::Vram::CreateImage(VulkanHW.m_Allocator, &imageInfo, &allocInfo,
                            &m_DepthImage, &m_DepthAllocation, nullptr));

    // Создаём image view для depth
    VkImageViewCreateInfo viewInfo = {};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = m_DepthImage;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = m_DepthFormat;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (m_DepthFormat == VK_FORMAT_D32_SFLOAT_S8_UINT || m_DepthFormat == VK_FORMAT_D24_UNORM_S8_UINT)
        viewInfo.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    viewInfo.subresourceRange.baseMipLevel = 0;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.baseArrayLayer = 0;
    viewInfo.subresourceRange.layerCount = 1;

    VK_CHECK(vkCreateImageView(VulkanHW.m_Device, &viewInfo, nullptr, &m_DepthView));
    m_DepthImageView = m_DepthView;  // Sync alias
    ++m_DepthGeneration;

    Msg("[Vulkan] Depth buffer created: %dx%d, format %d (gen %llu)",
        m_DepthExtent.width, m_DepthExtent.height, m_DepthFormat, (unsigned long long)m_DepthGeneration);
}

// Recreate the scene depth at a specific extent (DLSS render<display). No-op when the
// depth already has that size. The caller (CRender::Begin) guarantees the GPU is idle
// w.r.t. the old depth before calling (it only fires on a render-resolution change).
void CVulkanSwapchain::ResizeDepth(VkExtent2D extent)
{
    if (extent.width == 0 || extent.height == 0) return;
    if (m_DepthImage != VK_NULL_HANDLE && extent.width == m_DepthExtent.width && extent.height == m_DepthExtent.height)
        return;   // already the right size
    DestroyDepthResources();
    m_DepthExtent = extent;
    CreateDepthResources();
}

// Уничтожение depth resources
void CVulkanSwapchain::DestroyDepthResources()
{
    if (m_DepthView != VK_NULL_HANDLE) {
        vkDestroyImageView(VulkanHW.m_Device, m_DepthView, nullptr);
        m_DepthView = VK_NULL_HANDLE;
        m_DepthImageView = VK_NULL_HANDLE;  // Clear alias
    }

    if (m_DepthImage != VK_NULL_HANDLE) {
        VK::Vram::DestroyImage(VulkanHW.m_Allocator, m_DepthImage, m_DepthAllocation);
        m_DepthImage = VK_NULL_HANDLE;
        m_DepthAllocation = VK_NULL_HANDLE;
    }
}
