#version 450
// xrRenderVulkan — Android Hardware Pre-Rotation final copy shader.
// Maps logical landscape color target (W x H) onto a hardware-rotated portrait swapchain (H x W)
// so Android SurfaceFlinger receives preTransform == currentTransform (zero SUBOPTIMAL, direct HWC scanout).

layout(set = 0, binding = 0) uniform sampler2D u_Src;

layout(push_constant) uniform PreRotPC
{
    int rotMode; // 1 = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR, 2 = ROTATE_270, 3 = ROTATE_180
} pc;

layout(location = 0) in vec2 v_UV;
layout(location = 0) out vec4 o_Color;

void main()
{
    vec2 uv = v_UV;
    if (pc.rotMode == 1)
    {
        // ROTATE_90_BIT_KHR (standard landscape, top of phone left)
        uv = vec2(v_UV.y, 1.0 - v_UV.x);
    }
    else if (pc.rotMode == 2)
    {
        // ROTATE_270_BIT_KHR (reverse landscape, top of phone right)
        uv = vec2(1.0 - v_UV.y, v_UV.x);
    }
    else if (pc.rotMode == 3)
    {
        // ROTATE_180_BIT_KHR
        uv = vec2(1.0 - v_UV.x, 1.0 - v_UV.y);
    }
    o_Color = texture(u_Src, uv);
}
