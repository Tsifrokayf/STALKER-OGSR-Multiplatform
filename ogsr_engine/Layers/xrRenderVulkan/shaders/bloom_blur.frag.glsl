#version 450
// Separable 9-tap gaussian blur for the bloom chain (R4 bloom_filter port).
// Run twice: horizontal (dir = (1,0)) then vertical (dir = (0,1)).

layout(set = 0, binding = 0) uniform sampler2D uSrc;

layout(push_constant) uniform PC {
    vec4 dir;   // xy = blur direction in texels ((1,0) or (0,1))
} pc;

layout(location = 0) out vec4 outColor;

const float W[5] = float[](0.227027, 0.194594, 0.121622, 0.054054, 0.016216);

void main()
{
    vec2 sz = vec2(textureSize(uSrc, 0));
    vec2 uv = gl_FragCoord.xy / sz;
    vec2 step = pc.dir.xy / sz;

    vec3 s0 = texture(uSrc, uv).rgb;
    s0 = mix(clamp(s0, vec3(0.0), vec3(65504.0)), vec3(0.0), bvec3(isnan(s0.r) || isinf(s0.r), isnan(s0.g) || isinf(s0.g), isnan(s0.b) || isinf(s0.b)));
    vec3 acc = s0 * W[0];
    for (int i = 1; i < 5; ++i) {
        vec3 sp = texture(uSrc, uv + step * float(i)).rgb;
        vec3 sm = texture(uSrc, uv - step * float(i)).rgb;
        sp = mix(clamp(sp, vec3(0.0), vec3(65504.0)), vec3(0.0), bvec3(isnan(sp.r) || isinf(sp.r), isnan(sp.g) || isinf(sp.g), isnan(sp.b) || isinf(sp.b)));
        sm = mix(clamp(sm, vec3(0.0), vec3(65504.0)), vec3(0.0), bvec3(isnan(sm.r) || isinf(sm.r), isnan(sm.g) || isinf(sm.g), isnan(sm.b) || isinf(sm.b)));
        acc += (sp + sm) * W[i];
    }
    outColor = vec4(acc, 1.0);
}
