#version 450

// OptiScaler OptiFG HUD-less pass (main thread):
// Blends pre-accumulated premultiplied HUD overlay onto the interpolated mid-frame N-0.5
// using Vulkan hardware premultiplied alpha blend (ONE, ONE_MINUS_SRC_ALPHA).

layout(set = 0, binding = 0) uniform sampler2D u_src;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main()
{
    o_color = texture(u_src, v_uv);
}
