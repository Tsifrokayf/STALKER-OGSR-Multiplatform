#version 450

// Magpie Neural CNN Sub-Pixel Resolve (shared by CuNNy2 and FSRCNNX):
// Unpacks the virtual 2x luma/residual grid packed in RGBA16F u_aux (render-res,
// .x=TL(0,0), .y=TR(1,0), .z=BL(0,1), .w=BR(1,1)) with seamless bilinear interpolation
// at ANY display resolution, and reconstructs full RGB with linear chroma from u_src.
//   pc.extra.y < 0.5  -> CuNNy2 residual mode  (Y = clamp(baseY + subVal, 0, 1))
//   pc.extra.y >= 0.5 -> FSRCNNX luma mode     (Y = clamp(subVal, 0, 1))

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(set = 0, binding = 1) uniform sampler2D u_aux;

layout(push_constant) uniform Push {
    vec2  src_inv;
    vec2  out_inv;
    float sharpness;
    float vibrance;
    uint  flags;
    uint  pad;
    vec2  jitter_px;
    vec2  extra;
} pc;

layout(location = 0) in  vec2 v_uv;
layout(location = 0) out vec4 o_color;

float fetchSubpx(ivec2 p, ivec2 srcSz)
{
    ivec2 cp = clamp(p, ivec2(0), srcSz * 2 - ivec2(1));
    vec4  q  = texelFetch(u_aux, cp >> 1, 0);
    int idx  = ((cp.y & 1) << 1) | (cp.x & 1);
    return (idx == 0) ? q.x : ((idx == 1) ? q.y : ((idx == 2) ? q.z : q.w));
}

void main()
{
    ivec2 srcSz = textureSize(u_aux, 0);
    vec2  p2    = v_uv * vec2(srcSz * 2) - 0.5;
    ivec2 i0    = ivec2(floor(p2));
    vec2  f     = clamp(p2 - vec2(i0), 0.0, 1.0);

    float v00 = fetchSubpx(i0,                 srcSz);
    float v10 = fetchSubpx(i0 + ivec2(1, 0),   srcSz);
    float v01 = fetchSubpx(i0 + ivec2(0, 1),   srcSz);
    float v11 = fetchSubpx(i0 + ivec2(1, 1),   srcSz);
    float subVal = mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);

    vec3 baseRgb = texture(u_src, v_uv).rgb;
    float baseY  = dot(vec3(0.299,  0.587,  0.114), baseRgb);
    float baseU  = dot(vec3(-0.169, -0.331,  0.500), baseRgb);
    float baseV  = dot(vec3( 0.500, -0.419, -0.081), baseRgb);

    float outY = (pc.extra.y < 0.5)
        ? clamp(baseY + subVal, 0.0, 1.0)
        : clamp(subVal, 0.0, 1.0);

    vec3 yuv = vec3(outY, baseU, baseV);
    vec3 outRgb = vec3(
        dot(vec3(1.0, -0.00093,  1.401687), yuv),
        dot(vec3(1.0, -0.34370, -0.714170), yuv),
        dot(vec3(1.0,  1.77216,  0.000990), yuv)
    );
    o_color = vec4(clamp(outRgb, 0.0, 1.0), 1.0);
}
