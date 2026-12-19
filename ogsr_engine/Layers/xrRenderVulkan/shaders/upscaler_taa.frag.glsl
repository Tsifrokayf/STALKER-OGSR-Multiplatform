#version 450
#extension GL_GOOGLE_include_directive : require
// Temporal Anti-Aliasing (TAA) with YCoCg 3x3 Variance Clipping Anti-Ghosting.
// u_src = current upscaled frame, u_aux = previous history frame.
#include "upscaler_common.glsl"

vec3 toYCoCg(vec3 c)
{
    float Y  =  0.25 * c.r + 0.50 * c.g + 0.25 * c.b;
    float Co =  0.50 * c.r              - 0.50 * c.b;
    float Cg = -0.25 * c.r + 0.50 * c.g - 0.25 * c.b;
    return vec3(Y, Co, Cg);
}

vec3 fromYCoCg(vec3 ycc)
{
    float t = ycc.x - ycc.z;
    return clamp(vec3(t + ycc.y, ycc.x + ycc.z, t - ycc.y), 0.0, 1.0);
}

void main()
{
    vec3 curr = texture(u_src, v_uv).rgb;
    if ((pc.pad & 1u) == 0u) {
        o_color = vec4(curr, 1.0);
        return;
    }
    highp vec2 d = pc.out_inv;
    vec3 m1 = vec3(0.0);
    vec3 m2 = vec3(0.0);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec3 ycc = toYCoCg(texture(u_src, v_uv + vec2(float(x) * d.x, float(y) * d.y)).rgb);
            m1 += ycc;
            m2 += ycc * ycc;
        }
    }
    m1 *= (1.0 / 9.0);
    vec3 sigma = sqrt(max(m2 * (1.0 / 9.0) - m1 * m1, vec3(0.0)));
    vec3 boxMin = m1 - sigma * 1.25;
    vec3 boxMax = m1 + sigma * 1.25;

    vec3 prev = texture(u_aux, v_uv).rgb;
    vec3 clampedPrev = fromYCoCg(clamp(toYCoCg(prev), boxMin, boxMax));
    float diff = length(curr - prev);
    float alpha = clamp(0.16 + diff * 1.45, 0.16, 0.72);
    o_color = vec4(mix(clampedPrev, curr, alpha), 1.0);
}
