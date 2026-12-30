// xrRenderVulkan — Hardware-Measured 60 FPS Graphics Auto-Tuner.

#include "stdafx.h"
#include "vk_autotune.h"
#include "vk_profiler.h"
#include "vk_upscaler.h"
#include "HW_Vulkan.h"
#include "vk_swapchain.h"

#include "../../xr_3da/XR_IOConsole.h"
#include "../../xr_3da/device.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

extern float ps_r_render_scale;
extern int   ps_r_upscaler;
extern float ps_r_upscaler_sharp;
extern int   ps_r_upscaler_aa;
extern int   ps_r_frame_gen;
extern int   ps_r_vsm;
extern int   ps_r_vsm_soft;
extern int   ps_r_vsm_grass;
extern int   ps_r_vsm_tree_hull;
extern int   ps_r_vsm_tree_wind;
extern int   ps_r_vsm_cadence;
extern int   ps_r_vsm_hzb;
extern float ps_r_vsm_base;
extern int   ps_r_ssao_enable;
extern int   ps_r_ssil_enable;
extern int   ps_r_ddgi;
extern int   ps_r_gather;
extern float ps_r_wrc;
extern float ps_r_gi_froxel;
extern int   ps_r_vol;
extern float ps_r_vol_smoke;
extern int   ps_r_light_cones;
extern int   ps_r_clouds;
extern int   ps_r_pom;
extern int   ps_r_pom_terrain;
extern int   ps_r_vrs;
extern float ps_r_vrs_near;
extern float ps_r_vrs_far;
extern float ps_r_wet_refl;
extern float ps_r_tree_dist;
extern float ps_r_wtr_tess;
extern float ps_current_detail_density;
extern int   ps_r__detail_radius;
extern int   ps_r_thermal_guard;
extern u32   g_dwFPSlimit;
extern ENGINE_API float psVisDistance;
#ifdef __ANDROID__
extern "C" int xr_android_thermal_status(void);
#endif

namespace VK
{
namespace AutoTune
{

namespace
{

constexpr int kMaxPasses     = 4;
constexpr int kWarmupFrames  = 18;
constexpr int kMeasureFrames = 40;
constexpr u32 kBannerHoldMs  = 9000;

std::mutex  s_mtx;
State       s_state          = State::Idle;
int         s_targetFps      = 60;
int         s_pass           = 0;
int         s_frameCounter   = 0;
u32         s_doneAtMs       = 0;

// Per-effect accumulated GPU ms over kMeasureFrames
double s_sumTotal   = 0.0;
double s_sumWorldPx = 0.0;   // pixel-bound scene passes (scale ~ render_scale^2)
double s_sumGI      = 0.0;   // DDGI + WRC + World/Gather
double s_sumShadows = 0.0;   // VSMmark + VSMrender + VSMresolve + SunShadow
double s_sumSSAO    = 0.0;   // World/SSAO
double s_sumVol     = 0.0;   // VolInject + VolIntegrate + GiFroxel + VolSmoke + LightCones
double s_sumGrass   = 0.0;   // Grass
double s_sumTrees   = 0.0;   // Trees + LODs
double s_sumPost    = 0.0;   // Upscaler + FrameGen
int    s_samples    = 0;

float s_lastGpuMs   = 0.0f;
float s_lastFps     = 0.0f;
char  s_headline[96] = {};
char  s_detail[192]  = {};

void ResetAccum()
{
    s_sumTotal = s_sumWorldPx = s_sumGI = s_sumShadows = 0.0;
    s_sumSSAO = s_sumVol = s_sumGrass = s_sumTrees = s_sumPost = 0.0;
    s_samples = 0;
}

int CurrentGiLevel()
{
    if (!ps_r_ddgi && !ps_r_gather && ps_r_wrc <= 0.01f) return 0; // off
    if (ps_r_wrc > 0.01f) return 3;
    if (ps_r_gather)      return 2;
    return 1;
}

int CurrentShadowLevel()
{
    if (!ps_r_vsm) return 0; // Off
    if (ps_r_vsm_soft == 0) return 1; // Low
    if (ps_r_vsm_soft <= 4 && !ps_r_vsm_grass) return 2; // Medium
    if (ps_r_vsm_soft <= 8) return 3; // High
    return 4; // Ultra
}

const char* ShadowTierName(int lvl)
{
    switch (lvl) {
        case 0:  return "Off";
        case 1:  return "Low";
        case 2:  return "Medium";
        case 3:  return "High";
        default: return "Ultra";
    }
}

int BestHwUpscalerMode()
{
    if (VK::Upscaler::QcomHwReady() || VulkanHW.m_bQcomImageProcSupported)
        return VK::Upscaler::MODE_QCOM_HW;
    if (VulkanHW.m_bFloat16Supported)
        return VK::Upscaler::MODE_AI_SR;
    return VK::Upscaler::MODE_SGSR;
}

float SnapQualityScale(float s)
{
    // Snap cleanly to the standard upscaler quality tiers: 0.50, 0.58, 0.67, 0.75, 0.85, 1.00
    static constexpr float kTiers[] = { 0.50f, 0.58f, 0.67f, 0.75f, 0.85f, 1.00f };
    float best = kTiers[0];
    float bestD = fabsf(s - best);
    for (float t : kTiers) {
        const float d = fabsf(s - t);
        if (d < bestD) { bestD = d; best = t; }
    }
    return best;
}

void ExecCmd(const char* cmd, char* logBuf, size_t logCap)
{
    if (!Console || !cmd || !cmd[0]) return;
    Console->Execute(cmd);
    if (logBuf && logCap > 0) {
        const size_t cur = std::strlen(logBuf);
        if (cur + std::strlen(cmd) + 4 < logCap) {
            if (cur > 0) std::strcat(logBuf, ", ");
            std::strcat(logBuf, cmd);
        }
    }
}

// Minimum render scale that preserves at least Full HD (1920x1080 / 1080p).
// On <= 1080p displays (e.g. 2354x1080), returns 1.0f so AutoTune never lowers
// screen resolution below Full HD. On > 1080p displays (1440p / 4K), clamps scaling
// strictly to >= Full HD.
float MinScaleForFhd()
{
    const u32 outW = Swapchain.m_Extent.width;
    const u32 outH = Swapchain.m_Extent.height;
    if (outH <= 1080u) return 1.0f;
    float minS = 1080.0f / float(outH);
    if (outW > 1920u) {
        const float wMin = 1920.0f / float(outW);
        if (wMin > minS) minS = wMin;
    }
    return std::clamp(minS, 0.50f, 1.0f);
}

// Hardware capability fallback when triggered from the Main Menu (before any 3D level is loaded).
// Never reduces resolution below Full HD (and does not touch r_render_scale on <= 1080p displays).
void ApplyHardwareBaseline(int targetFps)
{
    if (!Console) return;
    const bool  qcomHw   = VulkanHW.m_bQcomImageProcSupported;
    const bool  hasRT    = VulkanHW.m_bRayQuerySupported;
    const bool  hasF16   = VulkanHW.m_bFloat16Supported;
    const int   upMode   = BestHwUpscalerMode();
    const float minFhd   = MinScaleForFhd();
    const bool  aboveFhd = (Swapchain.m_Extent.height > 1080u);

    char applied[256] = {};
    char buf[64];
    if (aboveFhd && ps_r_render_scale > minFhd + 0.01f) {
        _snprintf(buf, sizeof(buf), "r_upscaler %d", upMode);
        ExecCmd(buf, applied, sizeof(applied));
        ExecCmd("r_upscaler_sharp 0.55", applied, sizeof(applied));
    }
    ExecCmd("r_upscaler_aa 0", applied, sizeof(applied));

    if (qcomHw && hasRT && targetFps <= 60) {
        // Flagship Adreno 7xx/8xx with HW RayQuery + VK_QCOM_image_processing
        if (aboveFhd) {
            const float s = std::max(minFhd, 0.75f);
            _snprintf(buf, sizeof(buf), "r_render_scale %.2f", s);
            ExecCmd(buf, applied, sizeof(applied));
        }
        ExecCmd("r_shadows Medium", applied, sizeof(applied));
        ExecCmd("r_gi off", applied, sizeof(applied));
        ExecCmd("r_ssao 1", applied, sizeof(applied));
        ExecCmd("r_ssil 0", applied, sizeof(applied));
        ExecCmd("r_vol 1", applied, sizeof(applied));
        ExecCmd("r_vol_smoke 0", applied, sizeof(applied));
        ExecCmd("r__detail_density 0.55", applied, sizeof(applied));
        ExecCmd("r__detail_radius 85", applied, sizeof(applied));
        ExecCmd("rs_vis_distance 3.0", applied, sizeof(applied));
    } else if (hasF16 && targetFps <= 60) {
        // Mid-high mobile GPU (Mali-G7xx / Immortalis / Adreno 6xx-7xx)
        if (aboveFhd) {
            _snprintf(buf, sizeof(buf), "r_render_scale %.2f", minFhd);
            ExecCmd(buf, applied, sizeof(applied));
        }
        ExecCmd("r_shadows Low", applied, sizeof(applied));
        ExecCmd("r_gi off", applied, sizeof(applied));
        ExecCmd("r_ssao 0", applied, sizeof(applied));
        ExecCmd("r_ssil 0", applied, sizeof(applied));
        ExecCmd("r_vol 0", applied, sizeof(applied));
        ExecCmd("r_vol_smoke 0", applied, sizeof(applied));
        ExecCmd("r_pom 0", applied, sizeof(applied));
        ExecCmd("r__detail_density 0.60", applied, sizeof(applied));
        ExecCmd("r__detail_radius 70", applied, sizeof(applied));
        ExecCmd("rs_vis_distance 2.5", applied, sizeof(applied));
    } else {
        // Entry GPU or >60 FPS target — keep >= Full HD, cut effects aggressively
        if (aboveFhd) {
            _snprintf(buf, sizeof(buf), "r_render_scale %.2f", minFhd);
            ExecCmd(buf, applied, sizeof(applied));
        }
        ExecCmd("r_shadows Low", applied, sizeof(applied));
        ExecCmd("r_gi off", applied, sizeof(applied));
        ExecCmd("r_ssao 0", applied, sizeof(applied));
        ExecCmd("r_vol 0", applied, sizeof(applied));
        ExecCmd("r_vol_smoke 0", applied, sizeof(applied));
        ExecCmd("r_light_cones 0", applied, sizeof(applied));
        ExecCmd("r_pom 0", applied, sizeof(applied));
        ExecCmd("r_clouds 0", applied, sizeof(applied));
        ExecCmd("r__detail_density 0.65", applied, sizeof(applied));
        ExecCmd("r__detail_radius 60", applied, sizeof(applied));
        ExecCmd("rs_vis_distance 2.0", applied, sizeof(applied));
    }
    Console->Execute("cfg_save");
    Msg("[VK AutoTune] Main-menu baseline applied for %d FPS (qcomHw=%d rt=%d fp16=%d minFhd=%.2f): %s",
        targetFps, int(qcomHw), int(hasRT), int(hasF16), minFhd, applied);
}

void SampleOneFrame()
{
    const VK::Prof::ZoneStat* zones = nullptr;
    const u32 nz = VK::Prof::GetZones(&zones);
    if (!zones || nz == 0) return;

    float total = 0.f, worldPx = 0.f, gi = 0.f, shadows = 0.f;
    float ssao = 0.f, vol = 0.f, grass = 0.f, trees = 0.f, post = 0.f;

    for (u32 i = 0; i < nz; ++i) {
        const auto& z = zones[i];
        const float ms = z.gpuLast;
        if (ms <= 0.f || ms > 500.f) continue;

        if (z.depth == 0) total += ms;

        if (0 == strcmp(z.name, "World/Color") ||
            0 == strcmp(z.name, "World/Depth") ||
            0 == strcmp(z.name, "World/AOnormal") ||
            0 == strcmp(z.name, "World/MVresolve") ||
            0 == strcmp(z.name, "Tonemap/Comp") ||
            0 == strcmp(z.name, "Tonemap/Mips")) {
            worldPx += ms;
        } else if (0 == strcmp(z.name, "DDGI") ||
                   0 == strcmp(z.name, "WRC") ||
                   0 == strcmp(z.name, "World/Gather")) {
            gi += ms;
        } else if (0 == strcmp(z.name, "World/VSMmark") ||
                   0 == strcmp(z.name, "World/VSMrender") ||
                   0 == strcmp(z.name, "World/VSMresolve") ||
                   0 == strcmp(z.name, "SunShadow")) {
            shadows += ms;
        } else if (0 == strcmp(z.name, "World/SSAO")) {
            ssao += ms;
        } else if (0 == strcmp(z.name, "VolInject") ||
                   0 == strcmp(z.name, "VolIntegrate") ||
                   0 == strcmp(z.name, "GiFroxel") ||
                   0 == strcmp(z.name, "VolSmoke") ||
                   0 == strcmp(z.name, "LightCones")) {
            vol += ms;
        } else if (0 == strcmp(z.name, "Grass")) {
            grass += ms;
        } else if (0 == strcmp(z.name, "Trees") ||
                   0 == strcmp(z.name, "LODs")) {
            trees += ms;
        } else if (0 == strcmp(z.name, "Upscaler") ||
                   0 == strcmp(z.name, "FrameGen")) {
            post += ms;
        }
    }

    if (total <= 0.5f) return;
    s_sumTotal   += total;
    s_sumWorldPx += worldPx;
    s_sumGI      += gi;
    s_sumShadows += shadows;
    s_sumSSAO    += ssao;
    s_sumVol     += vol;
    s_sumGrass   += grass;
    s_sumTrees   += trees;
    s_sumPost    += post;
    ++s_samples;
}

void BuildSummaryDetail(char* out, size_t cap, float gpuMs, float fps)
{
    const VK::Upscaler::Stats st = VK::Upscaler::GetStats();
    const u32 rw = st.renderW ? st.renderW : u32(float(Swapchain.m_Extent.width) * ps_r_render_scale + 0.5f) & ~1u;
    const u32 rh = st.renderH ? st.renderH : u32(float(Swapchain.m_Extent.height) * ps_r_render_scale + 0.5f) & ~1u;
    _snprintf(out, cap - 1,
              "GPU %.1fms (~%.0f FPS) | %ux%u (%.0f%%) %s | Sh:%s | GI:%d | SSAO:%s",
              gpuMs, fps, rw, rh, ps_r_render_scale * 100.f,
              st.modeShortName ? st.modeShortName : "SR",
              ShadowTierName(CurrentShadowLevel()),
              CurrentGiLevel(),
              ps_r_ssao_enable ? "On" : "Off");
    out[cap - 1] = 0;
}

// Runs one closed-loop optimization pass based on ACTUAL measured per-pass GPU costs.
// Returns true if settings changed (another verification pass should follow), false if converged.
bool SolveAndApply(int passIdx)
{
    if (s_samples <= 0) return false;
    const float inv       = 1.0f / float(s_samples);
    const float msTotal   = float(s_sumTotal   * inv);
    const float msWorldPx = float(s_sumWorldPx * inv);
    const float msGI      = float(s_sumGI      * inv);
    const float msShadows = float(s_sumShadows * inv);
    const float msSSAO    = float(s_sumSSAO    * inv);
    const float msVol     = float(s_sumVol     * inv);
    const float msGrass   = float(s_sumGrass   * inv);
    const float msTrees   = float(s_sumTrees   * inv);
    const float msPost    = float(s_sumPost    * inv);

    const float frameBudget = 1000.0f / float(_max(30, s_targetFps));
    const float targetGpu   = frameBudget * 0.94f;   // 15.67 ms for 60 FPS
    const float estFps      = msTotal > 0.1f ? (1000.0f / msTotal) : 0.0f;

    s_lastGpuMs = msTotal;
    s_lastFps   = estFps;

    Msg("[VK AutoTune] pass %d/%d measured: total=%.2fms (target=%.2fms, ~%.0f FPS) | "
        "WorldPx=%.2f GI=%.2f Shadows=%.2f SSAO=%.2f Vol=%.2f Grass=%.2f Trees=%.2f Post=%.2f | scale=%.2f",
        passIdx + 1, kMaxPasses, msTotal, targetGpu, estFps,
        msWorldPx, msGI, msShadows, msSSAO, msVol, msGrass, msTrees, msPost, ps_r_render_scale);

    char applied[320] = {};
    bool changed = false;
    const float minFhd   = MinScaleForFhd();
    const bool  aboveFhd = (Swapchain.m_Extent.height > 1080u);

    // Ensure hardware upscaler is enabled whenever scaling < 100%.
    if (ps_r_upscaler == 0 && ps_r_render_scale < 0.99f) {
        char cmd[48];
        _snprintf(cmd, sizeof(cmd), "r_upscaler %d", BestHwUpscalerMode());
        ExecCmd(cmd, applied, sizeof(applied));
        ExecCmd("r_upscaler_sharp 0.55", applied, sizeof(applied));
        changed = true;
    }

    if (msTotal > targetGpu + 0.6f) {
        // ---- OVER BUDGET: trim highest-cost effects first, preserving Full HD (>= 1080p) ----
        float excess = msTotal - targetGpu;

        // 0) Heavy post-AA (DLAA / SMAA / FXAA) when over budget
        if (excess > 0.8f && ps_r_upscaler_aa > 0 && msPost > 1.2f) {
            ExecCmd("r_upscaler_aa 0", applied, sizeof(applied));
            excess -= _max(0.8f, msPost * 0.65f);
            changed = true;
        }

        // 1) Global Illumination (WRC + Gather + DDGI) — biggest non-resolution GPU cost on mobile!
        const int giLvl = CurrentGiLevel();
        if (excess > 0.5f && giLvl > 0 && msGI > 1.2f) {
            if (giLvl >= 3 && excess >= msGI * 0.70f) {
                ExecCmd("r_gi off", applied, sizeof(applied));
                excess -= msGI * 0.95f;
                changed = true;
            } else if (giLvl >= 2 && excess >= msGI * 0.40f) {
                ExecCmd("r_gi 1", applied, sizeof(applied));
                ExecCmd("r_gather 0", applied, sizeof(applied));
                excess -= msGI * 0.55f;
                changed = true;
            } else if (giLvl == 3) {
                ExecCmd("r_gi 2", applied, sizeof(applied));
                excess -= msGI * 0.25f;
                changed = true;
            } else if (giLvl == 1 && excess > 2.5f) {
                ExecCmd("r_gi off", applied, sizeof(applied));
                excess -= msGI * 0.90f;
                changed = true;
            }
        }

        // 2) Heavy volumetrics / smoke / light cones
        if (excess > 0.8f && msVol > 1.0f) {
            if (ps_r_vol_smoke > 0.01f) {
                ExecCmd("r_vol_smoke 0", applied, sizeof(applied));
                excess -= _min(msVol * 0.35f, 1.5f);
                changed = true;
            }
            if (excess > 1.0f && ps_r_vol) {
                ExecCmd("r_vol 0", applied, sizeof(applied));
                excess -= msVol * 0.65f;
                changed = true;
            }
            if (excess > 1.5f && ps_r_light_cones) {
                ExecCmd("r_light_cones 0", applied, sizeof(applied));
                excess -= 0.5f;
                changed = true;
            }
        }

        // 3) Shadows / VSM tier reduction
        const int shLvl = CurrentShadowLevel();
        if (excess > 0.8f && shLvl > 1 && msShadows > 2.0f) {
            const int targetSh = (excess > 5.0f && shLvl >= 3) ? _max(1, shLvl - 2) : (shLvl - 1);
            char cmd[48];
            _snprintf(cmd, sizeof(cmd), "r_shadows %s", ShadowTierName(targetSh));
            ExecCmd(cmd, applied, sizeof(applied));
            excess -= msShadows * ((shLvl - targetSh) >= 2 ? 0.65f : 0.40f);
            changed = true;
        }

        // 4) SSAO / SSIL
        if (excess > 0.8f && ps_r_ssao_enable && msSSAO > 1.2f) {
            if (ps_r_ssil_enable && excess < msSSAO * 0.6f) {
                ExecCmd("r_ssil 0", applied, sizeof(applied));
                excess -= msSSAO * 0.30f;
                changed = true;
            } else {
                ExecCmd("r_ssil 0", applied, sizeof(applied));
                ExecCmd("r_ssao 0", applied, sizeof(applied));
                excess -= msSSAO * 0.95f;
                changed = true;
            }
        }

        // 5) Pixel-shader effect savings at full resolution (POM, VRS distance, wet reflections, clouds)
        if (excess > 0.6f) {
            if (ps_r_pom_terrain) {
                ExecCmd("r_pom_terrain 0", applied, sizeof(applied));
                excess -= 1.2f;
                changed = true;
            }
            if (excess > 0.6f && ps_r_pom) {
                ExecCmd("r_pom 0", applied, sizeof(applied));
                excess -= 1.8f;
                changed = true;
            }
            if (excess > 0.6f && VulkanHW.m_bVRSSupported && (!ps_r_vrs || ps_r_vrs_near > 13.f || ps_r_vrs_far > 32.f)) {
                ExecCmd("r_vrs 1", applied, sizeof(applied));
                ExecCmd("r_vrs_near 12", applied, sizeof(applied));
                ExecCmd("r_vrs_far 30", applied, sizeof(applied));
                excess -= _min(msWorldPx * 0.22f, 2.5f);
                changed = true;
            }
            if (excess > 0.8f && ps_r_clouds) {
                ExecCmd("r_clouds 0", applied, sizeof(applied));
                excess -= 0.8f;
                changed = true;
            }
            if (excess > 0.8f && ps_r_wet_refl > 0.05f) {
                ExecCmd("r_wet_refl 0", applied, sizeof(applied));
                excess -= 0.6f;
                changed = true;
            }
            if (excess > 0.8f && ps_r_wtr_tess > 8.f) {
                ExecCmd("r_wtr_tess 8", applied, sizeof(applied));
                excess -= 0.4f;
                changed = true;
            }
        }

        // 6) Grass density & radius (in X-Ray larger r__detail_density = sparser)
        if (excess > 0.6f && msGrass > 0.8f) {
            const float newDens = _min(0.68f, _max(ps_current_detail_density + 0.14f, 0.56f));
            const int   newRad  = _max(55, _min(ps_r__detail_radius - 25, 80));
            if (newDens > ps_current_detail_density + 0.02f || newRad < ps_r__detail_radius - 5) {
                char cmd[64];
                _snprintf(cmd, sizeof(cmd), "r__detail_density %.2f", newDens);
                ExecCmd(cmd, applied, sizeof(applied));
                _snprintf(cmd, sizeof(cmd), "r__detail_radius %d", newRad);
                ExecCmd(cmd, applied, sizeof(applied));
                excess -= msGrass * 0.45f;
                changed = true;
            }
        }

        // 7) Tree & draw distance
        if (excess > 0.6f) {
            if (ps_r_tree_dist > 190.f) {
                const float td = _max(160.f, ps_r_tree_dist - 100.f);
                char cmd[48];
                _snprintf(cmd, sizeof(cmd), "r_tree_dist %.0f", td);
                ExecCmd(cmd, applied, sizeof(applied));
                excess -= 0.7f;
                changed = true;
            }
            if (excess > 0.6f && psVisDistance > 2.0f) {
                const float vd = _max(1.8f, psVisDistance - 0.8f);
                char cmd[48];
                _snprintf(cmd, sizeof(cmd), "rs_vis_distance %.1f", vd);
                ExecCmd(cmd, applied, sizeof(applied));
                excess -= 0.7f;
                changed = true;
            }
            if (excess > 0.8f && ps_r_upscaler_aa > 0) {
                ExecCmd("r_upscaler_aa 0", applied, sizeof(applied));
                changed = true;
            }
        }

        // 8) Resolution scaling ONLY on displays ABOVE Full HD (> 1080p, e.g. 1440p/4K),
        //    and NEVER below Full HD (minFhd). On <= 1080p screens, resolution is untouched!
        if (aboveFhd && excess > 0.5f && ps_r_render_scale > minFhd + 0.01f && msWorldPx > 2.5f) {
            const float curS  = std::clamp(ps_r_render_scale, minFhd, 1.00f);
            const float ratio = std::clamp((msWorldPx - excess) / msWorldPx, 0.36f, 0.92f);
            float wantS = std::max(minFhd, SnapQualityScale(std::clamp(curS * sqrtf(ratio), minFhd, curS - 0.05f)));
            if (wantS >= curS - 0.01f)
                wantS = minFhd;
            if (wantS < curS - 0.01f) {
                char cmd[48];
                _snprintf(cmd, sizeof(cmd), "r_render_scale %.2f", wantS);
                ExecCmd(cmd, applied, sizeof(applied));
                if (ps_r_upscaler == 0) {
                    _snprintf(cmd, sizeof(cmd), "r_upscaler %d", BestHwUpscalerMode());
                    ExecCmd(cmd, applied, sizeof(applied));
                }
                excess -= msWorldPx * (1.0f - (wantS * wantS) / (curS * curS));
                changed = true;
            }
        }
    } else if (msTotal < targetGpu * 0.78f && passIdx < kMaxPasses - 1) {
        // ---- HEADROOM (< 12.2 ms for 60 FPS): upgrade visual effects (never touch resolution on <=1080p)! ----
        float headroom = targetGpu - msTotal;
        if (CurrentShadowLevel() < 2 && headroom > 2.5f) {
            ExecCmd("r_shadows Medium", applied, sizeof(applied));
            headroom -= 2.5f;
            changed = true;
        } else if (!ps_r_ssao_enable && headroom > 2.5f) {
            ExecCmd("r_ssao 1", applied, sizeof(applied));
            headroom -= 2.5f;
            changed = true;
        } else if (!ps_r_vol && headroom > 2.5f) {
            ExecCmd("r_vol 1", applied, sizeof(applied));
            headroom -= 2.5f;
            changed = true;
        } else if (!ps_r_pom && headroom > 2.2f) {
            ExecCmd("r_pom 1", applied, sizeof(applied));
            headroom -= 2.2f;
            changed = true;
        } else if (!ps_r_clouds && headroom > 1.5f) {
            ExecCmd("r_clouds 1", applied, sizeof(applied));
            headroom -= 1.5f;
            changed = true;
        } else if (aboveFhd && ps_r_render_scale < 0.99f && headroom > 3.0f) {
            const float wantS = std::min(1.00f, SnapQualityScale(ps_r_render_scale + 0.10f));
            if (wantS > ps_r_render_scale + 0.01f) {
                char cmd[48];
                _snprintf(cmd, sizeof(cmd), "r_render_scale %.2f", wantS);
                ExecCmd(cmd, applied, sizeof(applied));
                headroom -= 3.0f;
                changed = true;
            }
        } else if (CurrentShadowLevel() < 3 && headroom > 4.0f) {
            ExecCmd("r_shadows High", applied, sizeof(applied));
            headroom -= 4.0f;
            changed = true;
        } else if (CurrentGiLevel() == 0 && headroom > 4.5f) {
            ExecCmd("r_gi 1", applied, sizeof(applied));
            ExecCmd("r_gather 0", applied, sizeof(applied));
            changed = true;
        }
    }

    if (changed) {
        Msg("[VK AutoTune] pass %d/%d applied: %s", passIdx + 1, kMaxPasses, applied);
    } else {
        Msg("[VK AutoTune] pass %d/%d converged (gpu=%.2fms, target=%.2fms)", passIdx + 1, kMaxPasses, msTotal, targetGpu);
    }
    return changed;
}

} // anonymous namespace

void Start(int targetFps, bool inLiveLevel)
{
    const int clampedFps = std::clamp(targetFps, 30, 120);
    std::lock_guard<std::mutex> lk(s_mtx);
    s_targetFps    = clampedFps;
    s_pass         = 0;
    s_frameCounter = 0;
    ResetAccum();

    if (inLiveLevel) {
        s_state = State::Warmup;
        _snprintf(s_headline, sizeof(s_headline), "AutoTune %d FPS: Analyzing GPU [1/%d]...", s_targetFps, kMaxPasses);
        _snprintf(s_detail, sizeof(s_detail), "Measuring per-pass GPU load (World, VSM, GI, SSAO, Vol)...");
        Msg("[VK AutoTune] Live GPU calibration started (target=%d FPS)", s_targetFps);
    } else {
        // Apply immediate hardware baseline in Main Menu and arm live calibration for when level loads.
        ApplyHardwareBaseline(clampedFps);
        s_state = State::ArmedForLevel;
        _snprintf(s_headline, sizeof(s_headline), "AutoTune %d FPS: Baseline Applied", s_targetFps);
        _snprintf(s_detail, sizeof(s_detail), "Hardware tier set. Live GPU calibration will run on level load.");
    }
}

void Cancel()
{
    std::lock_guard<std::mutex> lk(s_mtx);
    s_state = State::Idle;
}

void Tick(bool inLiveLevel)
{
    // Periodic Android Thermal Guard (checks PowerManager thermal status every 4 seconds on main thread).
#ifdef __ANDROID__
    if (ps_r_thermal_guard && inLiveLevel && Console) {
        static u32 s_lastThermCheckMs = 0;
        static int s_thermTierApplied = 0;
        const u32 nowMs = Device.dwTimeContinual;
        if (nowMs - s_lastThermCheckMs >= 4000u) {
            s_lastThermCheckMs = nowMs;
            const int th = xr_android_thermal_status(); // 0=NONE, 1=LIGHT, 2=MODERATE, 3=SEVERE, 4+=CRITICAL
            if (th >= 3 && s_thermTierApplied < 1) {
                s_thermTierApplied = 1;
                if (g_dwFPSlimit == 0 || g_dwFPSlimit > 60) {
                    Console->Execute("r_fps_lock fpslock60");
                    Msg("[VK ThermalGuard] Thermal SEVERE (%d): capping FPS to 60", th);
                }
            }
            if (th >= 4 && s_thermTierApplied < 2) {
                s_thermTierApplied = 2;
                if (ps_r_vol > 0) Console->Execute("r_vol 0");
                if (ps_r_vsm_soft > 4) Console->Execute("r_vsm_soft 4");
                Msg("[VK ThermalGuard] Thermal CRITICAL (%d): trimming volumetric/shadow softness", th);
            }
            if (th <= 1 && s_thermTierApplied > 0) {
                s_thermTierApplied = 0;
            }
        }
    }
#endif

    std::unique_lock<std::mutex> lk(s_mtx);
    if (s_state == State::Idle) return;

    if (s_state == State::Done) {
        if (Device.dwTimeContinual > s_doneAtMs + kBannerHoldMs)
            s_state = State::Idle;
        return;
    }

    if (s_state == State::ArmedForLevel) {
        if (inLiveLevel && Device.dwPrecacheFrame == 0) {
            s_state        = State::Warmup;
            s_pass         = 0;
            s_frameCounter = 0;
            ResetAccum();
            _snprintf(s_headline, sizeof(s_headline), "AutoTune %d FPS: Analyzing GPU [1/%d]...", s_targetFps, kMaxPasses);
            _snprintf(s_detail, sizeof(s_detail), "Measuring real GPU load per effect...");
            Msg("[VK AutoTune] Level live — starting GPU calibration (target=%d FPS)", s_targetFps);
        }
        return;
    }

    // Pause measurement while loading screen / pause menu is open.
    if (!inLiveLevel || Device.dwPrecacheFrame != 0) return;

    if (s_state == State::Warmup) {
        ++s_frameCounter;
        if (s_frameCounter >= kWarmupFrames) {
            s_state        = State::Measuring;
            s_frameCounter = 0;
            ResetAccum();
        }
        return;
    }

    if (s_state == State::Measuring) {
        SampleOneFrame();
        ++s_frameCounter;
        if (s_frameCounter < kMeasureFrames) {
            if (s_samples > 0) {
                const float avgGpu = float(s_sumTotal / double(s_samples));
                _snprintf(s_detail, sizeof(s_detail),
                          "GPU %.1fms (World %.1f | VSM %.1f | GI %.1f | SSAO %.1f | Vol %.1f)",
                          avgGpu,
                          float(s_sumWorldPx / double(s_samples)),
                          float(s_sumShadows / double(s_samples)),
                          float(s_sumGI / double(s_samples)),
                          float(s_sumSSAO / double(s_samples)),
                          float(s_sumVol / double(s_samples)));
            }
            return;
        }

        // Run solver (unlock while executing console commands just in case).
        const int curPass = s_pass;
        lk.unlock();
        const bool changed = SolveAndApply(curPass);
        lk.lock();

        if (changed && curPass + 1 < kMaxPasses) {
            s_pass         = curPass + 1;
            s_state        = State::Warmup;
            s_frameCounter = 0;
            ResetAccum();
            _snprintf(s_headline, sizeof(s_headline), "AutoTune %d FPS: Verifying [%d/%d]...",
                      s_targetFps, s_pass + 1, kMaxPasses);
            _snprintf(s_detail, sizeof(s_detail), "Applied adjustments, re-measuring GPU load...");
        } else {
            // Done — save tuned settings cleanly to user.ltx.
            lk.unlock();
            if (Console) Console->Execute("cfg_save");
            lk.lock();

            s_state    = State::Done;
            s_doneAtMs = Device.dwTimeContinual;
            _snprintf(s_headline, sizeof(s_headline), "AutoTune %d FPS: Complete!", s_targetFps);
            BuildSummaryDetail(s_detail, sizeof(s_detail), s_lastGpuMs, s_lastFps);
            Msg("[VK AutoTune] COMPLETE: %s", s_detail);
        }
    }
}

bool IsActive()
{
    std::lock_guard<std::mutex> lk(s_mtx);
    return s_state == State::Warmup || s_state == State::Measuring;
}

bool OverlayVisible()
{
    std::lock_guard<std::mutex> lk(s_mtx);
    return s_state == State::Warmup || s_state == State::Measuring || s_state == State::Done;
}

OverlayInfo GetOverlayInfo()
{
    std::lock_guard<std::mutex> lk(s_mtx);
    OverlayInfo info{};
    info.state         = s_state;
    info.targetFps     = s_targetFps;
    info.passIndex     = s_pass;
    info.maxPasses     = kMaxPasses;
    info.measuredGpuMs = s_lastGpuMs;
    info.measuredFps   = s_lastFps;
    info.visible       = (s_state == State::Warmup || s_state == State::Measuring || s_state == State::Done);
    if (s_state == State::Warmup)
        info.progress = (float(s_pass) + 0.25f * (float(s_frameCounter) / float(kWarmupFrames))) / float(kMaxPasses);
    else if (s_state == State::Measuring)
        info.progress = (float(s_pass) + 0.25f + 0.75f * (float(s_frameCounter) / float(kMeasureFrames))) / float(kMaxPasses);
    else if (s_state == State::Done)
        info.progress = 1.0f;
    xr_strcpy(info.headline, s_headline);
    xr_strcpy(info.detail, s_detail);
    return info;
}

} // namespace AutoTune
} // namespace VK
