// xrRenderVulkan — Hardware-Measured 60 FPS Graphics Auto-Tuner.
// Measures real per-pass GPU timestamps (World, VSM/Shadows, SSAO, DDGI/WRC/Gather GI,
// Volumetrics, Grass, Trees, Post/Upscaler) via VK::Prof, solves for the highest visual
// quality that fits inside the target frame budget (default 60 FPS = 15.7 ms GPU), applies
// the optimal settings, verifies the result in closed-loop, and persists to user.ltx.

#pragma once

#include "vk_core.h"

namespace VK
{
namespace AutoTune
{

enum class State : int
{
    Idle = 0,
    ArmedForLevel,   // triggered from main menu; will run live GPU calibration on level entry
    Warmup,          // waiting ~20 frames for scene/settings change to settle
    Measuring,       // sampling real per-pass GPU timestamps over ~45 frames
    Done,            // finished; displaying verdict banner for a few seconds
};

struct OverlayInfo
{
    State state          = State::Idle;
    int   targetFps      = 60;
    int   passIndex      = 0;
    int   maxPasses      = 3;
    float progress       = 0.0f;    // 0..1 within current stage
    float measuredGpuMs  = 0.0f;
    float measuredFps    = 0.0f;
    char  headline[96]   = {};
    char  detail[192]    = {};
    bool  visible        = false;
};

// Starts 60 FPS (or custom targetFps) auto-tuning.
// If currently in a live 3D level, begins GPU timestamp calibration immediately.
// If in main menu (no level loaded), applies a smart hardware-capability baseline immediately
// and arms live GPU calibration for when the player enters a level.
void Start(int targetFps = 60, bool inLiveLevel = false);

// Cancels an in-progress calibration.
void Cancel();

// Called once per frame on the MAIN thread (CRender::Begin_Extract).
// Advances warmup/measurement, runs the cost-benefit GPU solver, and executes Console commands safely.
void Tick(bool inLiveLevel);

// Thread-safe status query for the Vulkan HUD overlay.
bool        IsActive();
bool        OverlayVisible();
OverlayInfo GetOverlayInfo();

} // namespace AutoTune
} // namespace VK
