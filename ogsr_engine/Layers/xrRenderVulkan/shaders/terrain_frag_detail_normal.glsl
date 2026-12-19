// Component of world_terrain.frag.glsl — textual include, not a standalone shader.
// Uses the set-0 uDn* samplers and the vDetailUV/vWorldPos inputs of the parent.

// ---- Detail NORMAL MAPPING (R4 CBlender_BmmD s_dn_*). The primary ground-relief
// mechanism on terrain. Blends the 4 per-channel tangent normals by the splat
// mask, then rotates into world space via a screen-space cotangent frame (terrain
// has no per-vertex tangents). Returns geomN unchanged when off.
vec3 detailNormal(vec3 geomN, vec2 uvs[4], vec4 mask, float strength, out float outCav, out float outGloss)
{
    outCav = 0.0; outGloss = 0.0;
    if (strength <= 0.0) return geomN;
    // Frame & explicit gradients from the UNparallaxed detail uv (stable across
    // divergent quads and lets us skip unused splat-channel normal fetches).
    vec3 dp1 = dFdx(vWorldPos), dp2 = dFdy(vWorldPos);
    vec2 du1 = dFdx(vDetailUV), du2 = dFdy(vDetailUV);
    float biasScale = (L.spot_flash.z != 0.0) ? exp2(L.spot_flash.z) : 1.0;
    vec2 gdx = du1 * biasScale, gdy = du2 * biasScale;

    // One sample per active channel AT THAT CHANNEL'S OWN parallaxed uv; decode normal
    // (R4: n = tex.wzy*2-1) AND gloss (R4: gloss = tex.r), blended by the mask.
    vec3 n = vec3(0.0);
    float gloss = 0.0;
    if (mask.r > 0.001) { vec4 s = textureGrad(uDnR, uvs[0], gdx, gdy); n += (s.wzy * 2.0 - 1.0) * mask.r; gloss += s.x * mask.r; }
    if (mask.g > 0.001) { vec4 s = textureGrad(uDnG, uvs[1], gdx, gdy); n += (s.wzy * 2.0 - 1.0) * mask.g; gloss += s.x * mask.g; }
    if (mask.b > 0.001) { vec4 s = textureGrad(uDnB, uvs[2], gdx, gdy); n += (s.wzy * 2.0 - 1.0) * mask.b; gloss += s.x * mask.b; }
    if (mask.a > 0.001) { vec4 s = textureGrad(uDnA, uvs[3], gdx, gdy); n += (s.wzy * 2.0 - 1.0) * mask.a; gloss += s.x * mask.a; }
    outGloss = gloss;
    n.xy *= strength;
    n = normalize(n);
    // Cavity: how far the micro-normal tilts off the surface (drives micro AO).
    outCav = clamp(1.0 - n.z, 0.0, 1.0);

    vec3 dp2p = cross(dp2, geomN), dp1p = cross(geomN, dp1);
    vec3 T = dp2p * du1.x + dp1p * du2.x;
    vec3 B = dp2p * du1.y + dp1p * du2.y;
    float inv = inversesqrt(max(dot(T, T), dot(B, B)));
    T *= inv; B *= inv;
    return normalize(T * n.x + B * n.y + geomN * n.z);
}
