// Android: the pad state behind nx/xr_nx_pad.h (the same plain C interface the Switch's libnx HID backend fills),
// so CInput::PollNxPad (xr_input_sdl.cpp) turns it into keyboard+mouse events with the Switch's scheme unchanged.
//
// Source: the first SDL game controller. SDL pumps it inside SDL_PollEvent, which CInput::OnFrame calls just
// before PollNxPad, so the values read here are this frame's.
//
// Buttons go by POSITION, not by label: the Switch scheme was designed on Nintendo's layout (A east, B south,
// X north, Y west), and SDL names buttons by the Xbox layout (A south, B east, X west, Y north). So the east
// button is XRPAD_A (use) on every pad, the south one XRPAD_B (jump), the west one XRPAD_Y (reload), the north
// one XRPAD_X (weapon wheel) -- which is also where an Xbox-layout shooter puts them.
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef __ANDROID__
#include <jni.h>
#include <SDL2/SDL_system.h>
#include <android/log.h>
#include <string.h>
#define XR_PAD_LOG(fmt, ...) __android_log_print(ANDROID_LOG_INFO, "ogsr", fmt, ##__VA_ARGS__)
#else
#define XR_PAD_LOG(fmt, ...) fprintf(stderr, "[ogsr] " fmt "\n", ##__VA_ARGS__)
#endif

#include "../nx/xr_nx_pad.h"

namespace
{
SDL_GameController* s_pad = nullptr;
SDL_Sensor* s_gyro = nullptr;
Uint32 s_nextScanMs = 0;
Uint32 s_lastVibeMs = 0;
#ifdef __ANDROID__
int s_cachedDispRot = 1; // Surface.ROTATION_90 default landscape
Uint32 s_nextRotQueryMs = 0;
int s_cachedThermal = 0;
Uint32 s_nextThermalQueryMs = 0;
#endif

// 1-frame latch for ultra-quick taps (< 1 frame duration) where SDL_FINGERDOWN and
// SDL_FINGERUP both drain inside SDL_PollEvent before xr_nx_pad_poll() snapshots active fingers.
struct FastTap { bool pending; uint32_t id; int32_t x; int32_t y; };
FastTap s_fastTap{};

void open_device_gyro()
{
    if (s_gyro)
        return;
    if (SDL_WasInit(SDL_INIT_SENSOR) == 0)
        SDL_InitSubSystem(SDL_INIT_SENSOR);
    const int n = SDL_NumSensors();
    for (int i = 0; i < n; ++i)
    {
        if (SDL_SensorGetDeviceType(i) == SDL_SENSOR_GYRO)
        {
            s_gyro = SDL_SensorOpen(i);
            if (s_gyro)
            {
                XR_PAD_LOG("[pad] gyro sensor %d opened: %s", i, SDL_SensorGetName(s_gyro));
                return;
            }
        }
    }
}

#ifdef __ANDROID__
int query_android_static_int(const char* methodName, int fallback)
{
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env)
        return fallback;
    jobject act = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!act)
        return fallback;
    jclass cls = env->GetObjectClass(act);
    int res = fallback;
    if (cls)
    {
        jmethodID mid = env->GetStaticMethodID(cls, methodName, "()I");
        if (mid)
        {
            res = int(env->CallStaticIntMethod(cls, mid));
            if (env->ExceptionCheck())
            {
                env->ExceptionClear();
                res = fallback;
            }
        }
        else if (env->ExceptionCheck())
        {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(act);
    return res;
}

void vibrate_android_device(int durationMs, int amplitude)
{
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env)
        return;
    jobject act = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!act)
        return;
    jclass cls = env->GetObjectClass(act);
    if (cls)
    {
        jmethodID mid = env->GetStaticMethodID(cls, "vibrateDevice", "(II)V");
        if (mid)
        {
            env->CallStaticVoidMethod(cls, mid, jint(durationMs), jint(amplitude));
            if (env->ExceptionCheck())
                env->ExceptionClear();
        }
        else if (env->ExceptionCheck())
        {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(cls);
    }
    env->DeleteLocalRef(act);
}
#endif

void open_first_controller()
{
    const Uint32 now = SDL_GetTicks();
    if (now < s_nextScanMs)
        return;
    s_nextScanMs = now + 1000; // re-scan once a second while nothing is connected
    for (int i = 0, n = SDL_NumJoysticks(); i < n; ++i)
    {
        if (!SDL_IsGameController(i))
            continue;
        if ((s_pad = SDL_GameControllerOpen(i)))
        {
            XR_PAD_LOG("[pad] game controller %d: %s", i, SDL_GameControllerName(s_pad));
            return;
        }
    }
}

int16_t axis(SDL_GameControllerAxis a, bool flip)
{
    const int v = SDL_GameControllerGetAxis(s_pad, a); // -32768..32767, +y = down
    const int c = v < -32767 ? -32767 : v;
    return int16_t(flip ? -c : c);
}

// The screen as the Switch's touch panel: the RmlUi screens make taps, swipes, long presses and pinches of it
// (xrGame/ui_rml.cpp TouchFrame). SDL keeps the fingers' state up to date while pumping events (the touch->mouse
// emulation is off, x_ray.cpp) and gives 0..1 across the window; the pad state carries 1280x720 panel space.
// SDL registers a touch device per Android input device that ever touched (the OnePlus 12 reports three), so the
// fingers are gathered from all of them, not from device 0.
void read_touch(xr_nx_pad_state* out)
{
    static int s_last = -1; // -1: the first poll says it is running
    const int devs = SDL_GetNumTouchDevices();
    int n = 0;
    for (int d = 0; d < devs; ++d)
    {
        const SDL_TouchID dev = SDL_GetTouchDevice(d);
        for (int i = 0, k = SDL_GetNumTouchFingers(dev); i < k; ++i, ++n)
        {
            const SDL_Finger* f = n < 4 ? SDL_GetTouchFinger(dev, i) : nullptr;
            if (!f)
                continue;
            out->touch_id[n] = uint32_t(f->id);
            out->touch_x[n] = int32_t(f->x * 1280.f);
            out->touch_y[n] = int32_t(f->y * 720.f);
        }
    }
    if (n == 0 && s_fastTap.pending)
    {
        out->touch_id[0] = s_fastTap.id;
        out->touch_x[0] = s_fastTap.x;
        out->touch_y[0] = s_fastTap.y;
        n = 1;
    }
    s_fastTap.pending = false;
    out->touch_count = uint32_t(n);
    if (n != s_last)
    {
        s_last = n;
        XR_PAD_LOG("[pad] touch: %d finger(s) on %d device(s)", n, devs);
    }
}
} // namespace

extern "C" void xr_android_pad_finger_down(uint32_t id, float x01, float y01)
{
    s_fastTap.pending = true;
    s_fastTap.id = id;
    s_fastTap.x = int32_t(x01 * 1280.f);
    s_fastTap.y = int32_t(y01 * 720.f);
}

extern "C" void xr_android_pad_clear(void)
{
    s_fastTap = {};
}

// Unified native keyboard dialog on Android (same C ABI as Switch nx/xr_nx_swkbd.c).
// Blocks the calling engine thread until the user confirms or cancels the Android IME AlertDialog.
extern "C" int xr_nx_text_input(const char* initial, const char* guide, int numeric, int max_len, char* out, unsigned out_size)
{
    if (!out || out_size == 0)
        return 0;
    out[0] = 0;
#ifdef __ANDROID__
    JNIEnv* env = static_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
    if (!env)
        return 0;
    jobject act = static_cast<jobject>(SDL_AndroidGetActivity());
    if (!act)
        return 0;
    jclass cls = env->GetObjectClass(act);
    jmethodID mid = cls ? env->GetStaticMethodID(cls, "showTextInputDialog", "(Ljava/lang/String;Ljava/lang/String;ZI)Ljava/lang/String;") : nullptr;
    int confirmed = 0;
    if (mid)
    {
        jstring jInit = env->NewStringUTF(initial ? initial : "");
        jstring jGuide = env->NewStringUTF(guide ? guide : "");
        jstring jRes = static_cast<jstring>(env->CallStaticObjectMethod(cls, mid, jInit, jGuide, numeric ? JNI_TRUE : JNI_FALSE, jint(max_len)));
        if (env->ExceptionCheck())
        {
            env->ExceptionDescribe();
            env->ExceptionClear();
            jRes = nullptr;
        }
        if (jRes)
        {
            const char* utf = env->GetStringUTFChars(jRes, nullptr);
            if (utf)
            {
                snprintf(out, size_t(out_size), "%s", utf);
                env->ReleaseStringUTFChars(jRes, utf);
                confirmed = 1;
            }
            env->DeleteLocalRef(jRes);
        }
        if (jInit)
            env->DeleteLocalRef(jInit);
        if (jGuide)
            env->DeleteLocalRef(jGuide);
    }
    else if (env->ExceptionCheck())
    {
        env->ExceptionClear();
    }
    if (cls)
        env->DeleteLocalRef(cls);
    env->DeleteLocalRef(act);
    s_fastTap = {};
    return confirmed;
#else
    (void)initial;
    (void)guide;
    (void)numeric;
    (void)max_len;
    return 0;
#endif
}

extern "C" int xr_android_thermal_status(void)
{
#ifdef __ANDROID__
    const Uint32 now = SDL_GetTicks();
    if (now >= s_nextThermalQueryMs)
    {
        s_nextThermalQueryMs = now + 2000;
        s_cachedThermal = query_android_static_int("getThermalStatus", 0);
    }
    return s_cachedThermal;
#else
    return 0;
#endif
}

extern "C" void xr_nx_pad_rumble(float low_amp, float high_amp, uint32_t duration_ms)
{
    if (duration_ms == 0)
        return;
    if (low_amp < 0.f) low_amp = 0.f;
    if (low_amp > 1.f) low_amp = 1.f;
    if (high_amp < 0.f) high_amp = 0.f;
    if (high_amp > 1.f) high_amp = 1.f;
    if (low_amp <= 0.001f && high_amp <= 0.001f)
        return;

    if (s_pad && SDL_GameControllerGetAttached(s_pad))
    {
        const Uint16 lo = Uint16(low_amp * 65535.f);
        const Uint16 hi = Uint16(high_amp * 65535.f);
        SDL_GameControllerRumble(s_pad, lo, hi, duration_ms);
        return;
    }
#ifdef __ANDROID__
    const Uint32 now = SDL_GetTicks();
    if (now - s_lastVibeMs < 35)
        return; // rate-limit phone haptic motor during full-auto fire
    s_lastVibeMs = now;
    const float peak = (low_amp > high_amp) ? low_amp : high_amp;
    int amp = int(peak * 255.f);
    if (amp < 18) amp = 18;
    if (amp > 255) amp = 255;
    int ms = int(duration_ms);
    if (ms < 12) ms = 12;
    if (ms > 300) ms = 300;
    vibrate_android_device(ms, amp);
#endif
}

extern "C" void xr_nx_pad_init(void)
{
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0"); // positions, see the header
    open_first_controller();
    open_device_gyro();
}

extern "C" void xr_nx_pad_poll(xr_nx_pad_state* out)
{
    *out = {};
    read_touch(out); // with or without a pad

    if (s_gyro)
    {
        float g[3] = {0.f, 0.f, 0.f};
        if (SDL_SensorGetData(s_gyro, g, 3) == 0)
        {
#ifdef __ANDROID__
            const Uint32 now = SDL_GetTicks();
            if (now >= s_nextRotQueryMs)
            {
                s_nextRotQueryMs = now + 500;
                s_cachedDispRot = query_android_static_int("getDisplayRotation", 1);
            }
            // Android sensor frame (portrait natural): +X right, +Y up, +Z out of screen.
            // ROTATION_90 (standard landscape): ScreenUp = +X, ScreenRight = -Y -> lookRight = -g[0], lookUp = +g[1].
            // ROTATION_270 (reverse landscape): ScreenUp = -X, ScreenRight = +Y -> lookRight = +g[0], lookUp = -g[1].
            if (s_cachedDispRot == 3) // Surface.ROTATION_270
            {
                out->gyro_yaw = g[0];
                out->gyro_pitch = -g[1];
            }
            else if (s_cachedDispRot == 0) // Portrait fallback
            {
                out->gyro_yaw = -g[1];
                out->gyro_pitch = -g[0];
            }
            else // Surface.ROTATION_90 (default landscape)
            {
                out->gyro_yaw = -g[0];
                out->gyro_pitch = g[1];
            }
#else
            out->gyro_yaw = -g[1];
            out->gyro_pitch = -g[0];
#endif
            out->gyro_valid = 1;
        }
    }
    if (s_pad && !SDL_GameControllerGetAttached(s_pad))
    {
        XR_PAD_LOG("[pad] game controller disconnected");
        SDL_GameControllerClose(s_pad);
        s_pad = nullptr;
    }
    if (!s_pad)
        open_first_controller();
    if (!s_pad)
        return;
    out->pad_attached = 1;

    struct Map { SDL_GameControllerButton b; uint32_t bit; };
    static constexpr Map kMap[] = {
        {SDL_CONTROLLER_BUTTON_B, XRPAD_A},             {SDL_CONTROLLER_BUTTON_A, XRPAD_B},
        {SDL_CONTROLLER_BUTTON_Y, XRPAD_X},             {SDL_CONTROLLER_BUTTON_X, XRPAD_Y},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, XRPAD_LSTICK}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, XRPAD_RSTICK},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, XRPAD_L},  {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, XRPAD_R},
        {SDL_CONTROLLER_BUTTON_START, XRPAD_PLUS},      {SDL_CONTROLLER_BUTTON_BACK, XRPAD_MINUS},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, XRPAD_DLEFT}, {SDL_CONTROLLER_BUTTON_DPAD_UP, XRPAD_DUP},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, XRPAD_DRIGHT}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, XRPAD_DDOWN},
    };
    for (const Map& m : kMap)
        if (SDL_GameControllerGetButton(s_pad, m.b))
            out->buttons |= m.bit;
    // Analog triggers -> the Switch's digital ZL/ZR, past a third of the travel.
    constexpr int kTrigger = 10000;
    if (SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > kTrigger)
        out->buttons |= XRPAD_ZL;
    if (SDL_GameControllerGetAxis(s_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > kTrigger)
        out->buttons |= XRPAD_ZR;

    out->lx = axis(SDL_CONTROLLER_AXIS_LEFTX, false);
    out->ly = axis(SDL_CONTROLLER_AXIS_LEFTY, true); // the pad state is +y = up
    out->rx = axis(SDL_CONTROLLER_AXIS_RIGHTX, false);
    out->ry = axis(SDL_CONTROLLER_AXIS_RIGHTY, true);
}
