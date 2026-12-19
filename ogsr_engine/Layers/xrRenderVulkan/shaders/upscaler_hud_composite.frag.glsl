#version 450

// OptiScaler OptiFG HUD-less pass (background pacer thread):
// Composites premultiplied HUD overlay (u_aux) over pure HUD-less real 3D frame N (u_src)
// in a single opaque fullscreen pass: final = hud.rgb + scene.rgb * (1.0 - hud.a).

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(set = 0, binding = 1) uniform sampler2D u_aux;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main()
{
    vec3 scene = texture(u_src, v_uv).rgb;
    vec4 hud   = texture(u_aux, v_uv);
    vec3 outRgb = hud.rgb + scene * (1.0 - clamp(hud.a, 0.0, 1.0));
    o_color = vec4(clamp(outRgb, 0.0, 1.0), 1.0);
}
