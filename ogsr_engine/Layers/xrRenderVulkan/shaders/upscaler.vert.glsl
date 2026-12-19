#version 450
// Fullscreen triangle vertex shader for OGSR Super-Resolution Upscaler & FrameGen.
// Emits standard Vulkan top-left (0,0) -> bottom-right (1,1) UVs.
layout(location = 0) out highp vec2 v_uv;

void main()
{
    highp vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
