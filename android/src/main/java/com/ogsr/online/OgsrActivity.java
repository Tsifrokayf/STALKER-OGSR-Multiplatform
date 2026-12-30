package com.ogsr.online;

import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.PowerManager;
import android.os.Process;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.system.Os;
import android.text.InputFilter;
import android.text.InputType;
import android.view.Display;
import android.view.KeyEvent;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicReference;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Main native engine activity hosting SDL2 + OGSR Vulkan engine (libmain.so).
 */
public class OgsrActivity extends SDLActivity {

    public static final String EXTRA_GAME_PATH     = "ogsr_game_path";
    public static final String EXTRA_GAME_NAME     = "ogsr_game_name";
    public static final String EXTRA_ARGS          = "ogsr_args";
    public static final String EXTRA_TOUCH_MODE    = "ogsr_touch_mode"; // "rml", "classic", "off"
    public static final String EXTRA_PRESET        = "ogsr_preset";
    public static final String EXTRA_RENDER_SCALE  = "ogsr_render_scale";
    public static final String EXTRA_FPS_LIMIT     = "ogsr_fps_limit";
    public static final String EXTRA_UPSCALER      = "ogsr_upscaler";
    public static final String EXTRA_UPSCALER_QUAL = "ogsr_upscaler_qual";
    public static final String EXTRA_FRAMEGEN      = "ogsr_framegen";
    public static final String EXTRA_OVERRIDE_GFX  = "ogsr_override_gfx";
    public static final String EXTRA_FORCE_OVERLAY = "ogsr_force_overlay";

    private static final String RUNNING_STATE_FILE = "running_engine.txt";

    public static final class RunningEngineInfo {
        public final int pid;
        public final String gamePath;
        public final String gameName;

        public RunningEngineInfo(int pid, String gamePath, String gameName) {
            this.pid = pid;
            this.gamePath = gamePath != null ? gamePath : "";
            this.gameName = gameName != null ? gameName : "";
        }
    }

    private static volatile boolean sEngineRunning = false;
    private static volatile WeakReference<OgsrActivity> sInstance = new WeakReference<>(null);
    private static volatile boolean sNativeReady = false;
    public static boolean isEngineRunning() { return sEngineRunning; }

    private static native void nativeSetAudioPaused(boolean paused);

    private static void safeSetAudioPaused(boolean paused) {
        if (!sNativeReady) return;
        try {
            nativeSetAudioPaused(paused);
        } catch (UnsatisfiedLinkError ignored) {}
    }

    /**
     * Native JNI bridge for Android device haptics (touch gameplay fallback when no gamepad rumble).
     */
    public static void vibrateDevice(int durationMs, int amplitude) {
        final OgsrActivity act = sInstance.get();
        if (act == null || durationMs <= 0) return;
        try {
            Vibrator vib = null;
            if (Build.VERSION.SDK_INT >= 31) {
                VibratorManager vm = (VibratorManager) act.getSystemService(Context.VIBRATOR_MANAGER_SERVICE);
                if (vm != null) vib = vm.getDefaultVibrator();
            } else {
                vib = (Vibrator) act.getSystemService(Context.VIBRATOR_SERVICE);
            }
            if (vib == null || !vib.hasVibrator()) return;
            int amp = Math.max(1, Math.min(255, amplitude));
            if (Build.VERSION.SDK_INT >= 26) {
                vib.vibrate(VibrationEffect.createOneShot(durationMs, amp));
            } else {
                vib.vibrate(durationMs);
            }
        } catch (Exception ignored) {}
    }

    /**
     * Native JNI bridge returning current display rotation (Surface.ROTATION_0/90/180/270) for Gyro Aim.
     */
    @SuppressWarnings("deprecation")
    public static int getDisplayRotation() {
        final OgsrActivity act = sInstance.get();
        if (act == null) return Surface.ROTATION_90;
        try {
            Display d = (Build.VERSION.SDK_INT >= 30) ? act.getDisplay() : act.getWindowManager().getDefaultDisplay();
            return d != null ? d.getRotation() : Surface.ROTATION_90;
        } catch (Exception e) {
            return Surface.ROTATION_90;
        }
    }

    /**
     * Native JNI bridge returning PowerManager thermal status (API 29+):
     * 0=NONE, 1=LIGHT, 2=MODERATE, 3=SEVERE, 4=CRITICAL, 5=EMERGENCY, 6=SHUTDOWN.
     */
    public static int getThermalStatus() {
        final OgsrActivity act = sInstance.get();
        if (act == null || Build.VERSION.SDK_INT < 29) return 0;
        try {
            PowerManager pm = (PowerManager) act.getSystemService(Context.POWER_SERVICE);
            return pm != null ? pm.getCurrentThermalStatus() : 0;
        } catch (Exception e) {
            return 0;
        }
    }

    /**
     * Native JNI bridge for xr_nx_text_input() on Android.
     * Opens an Android IME AlertDialog on the UI thread, blocks the calling engine thread until
     * confirmed/cancelled, and returns the UTF-8 string (or null on cancel).
     */
    public static String showTextInputDialog(final String initial, final String guide,
                                             final boolean numeric, final int maxLen) {
        final OgsrActivity act = sInstance.get();
        if (act == null || act.isFinishing() || act.isDestroyed()) {
            return null;
        }
        final CountDownLatch latch = new CountDownLatch(1);
        final AtomicReference<String> result = new AtomicReference<>(null);
        act.runOnUiThread(() -> {
            try {
                final EditText edit = new EditText(act);
                edit.setSingleLine(true);
                edit.setTextColor(Color.rgb(236, 226, 200));
                edit.setHintTextColor(Color.rgb(142, 134, 114));
                edit.setBackgroundColor(Color.rgb(26, 30, 24));
                int pad = Math.round(12 * act.getResources().getDisplayMetrics().density);
                edit.setPadding(pad, pad, pad, pad);
                if (numeric) {
                    edit.setInputType(InputType.TYPE_CLASS_NUMBER);
                } else {
                    edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
                }
                edit.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
                if (maxLen > 0) {
                    edit.setFilters(new InputFilter[] { new InputFilter.LengthFilter(maxLen) });
                }
                if (guide != null && !guide.isEmpty()) {
                    edit.setHint(guide);
                }
                if (initial != null && !initial.isEmpty()) {
                    edit.setText(initial);
                    edit.setSelection(initial.length());
                }

                FrameLayout container = new FrameLayout(act);
                FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                lp.setMargins(pad, pad / 2, pad, pad / 2);
                container.addView(edit, lp);

                String title = (guide != null && !guide.isEmpty()) ? guide : "Ввод текста";
                final AlertDialog dialog = new AlertDialog.Builder(act, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                        .setTitle(title)
                        .setView(container)
                        .setPositiveButton("OK", (d, w) -> {
                            result.set(edit.getText() != null ? edit.getText().toString() : "");
                        })
                        .setNegativeButton("Отмена", (d, w) -> {
                            result.set(null);
                        })
                        .setOnCancelListener(d -> result.set(null))
                        .create();

                edit.setOnEditorActionListener((v, actionId, event) -> {
                    if (actionId == EditorInfo.IME_ACTION_DONE
                            || (event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER && event.getAction() == KeyEvent.ACTION_DOWN)) {
                        result.set(edit.getText() != null ? edit.getText().toString() : "");
                        dialog.dismiss();
                        return true;
                    }
                    return false;
                });

                dialog.setOnDismissListener(d -> {
                    try {
                        InputMethodManager imm = (InputMethodManager) act.getSystemService(Context.INPUT_METHOD_SERVICE);
                        if (imm != null) imm.hideSoftInputFromWindow(edit.getWindowToken(), 0);
                    } catch (Exception ignored) {}
                    act.hideSystemUI();
                    latch.countDown();
                });

                if (dialog.getWindow() != null) {
                    dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
                }
                dialog.show();
                edit.requestFocus();
                edit.postDelayed(() -> {
                    try {
                        InputMethodManager imm = (InputMethodManager) act.getSystemService(Context.INPUT_METHOD_SERVICE);
                        if (imm != null) imm.showSoftInput(edit, InputMethodManager.SHOW_IMPLICIT);
                    } catch (Exception ignored) {}
                }, 100);
            } catch (Exception e) {
                AppLog.e("OgsrActivity", "showTextInputDialog failed", e);
                latch.countDown();
            }
        });
        try {
            latch.await();
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
        return result.get();
    }

    /**
     * Cross-process check: verifies whether the dedicated :engine process is currently alive
     * and returns its PID + mounted game directory.
     */
    public static RunningEngineInfo getRunningEngineInfo(Context ctx) {
        if (ctx == null) return null;
        int enginePid = findEngineProcessPid(ctx);
        if (enginePid <= 0) {
            clearRunningStateFile(ctx);
            return null;
        }
        File f = new File(ctx.getFilesDir(), RUNNING_STATE_FILE);
        String savedPath = "";
        String savedName = "";
        if (f.isFile()) {
            try (BufferedReader br = new BufferedReader(new FileReader(f))) {
                String pidLine = br.readLine();
                String pathLine = br.readLine();
                String nameLine = br.readLine();
                if (pidLine != null && Integer.parseInt(pidLine.trim()) == enginePid) {
                    if (pathLine != null) savedPath = pathLine.trim();
                    if (nameLine != null) savedName = nameLine.trim();
                }
            } catch (Exception ignored) {}
        }
        return new RunningEngineInfo(enginePid, savedPath, savedName);
    }

    public static void stopRunningEngine(Context ctx) {
        if (ctx == null) return;
        int pid = findEngineProcessPid(ctx);
        clearRunningStateFile(ctx);
        if (pid > 0 && pid != Process.myPid()) {
            try {
                Process.killProcess(pid);
            } catch (Exception ignored) {}
        }
    }

    private static int findEngineProcessPid(Context ctx) {
        ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return -1;
        String targetProc = ctx.getPackageName() + ":engine";
        List<ActivityManager.RunningAppProcessInfo> procs = am.getRunningAppProcesses();
        if (procs == null) return -1;
        for (ActivityManager.RunningAppProcessInfo p : procs) {
            if (targetProc.equals(p.processName)) {
                return p.pid;
            }
        }
        return -1;
    }

    private static void writeRunningStateFile(Context ctx, String gamePath, String gameName) {
        try (FileWriter fw = new FileWriter(new File(ctx.getFilesDir(), RUNNING_STATE_FILE))) {
            fw.write(Process.myPid() + "\n");
            fw.write((gamePath != null ? gamePath : "") + "\n");
            fw.write((gameName != null ? gameName : "") + "\n");
        } catch (Exception ignored) {}
    }

    private static void clearRunningStateFile(Context ctx) {
        try {
            File f = new File(ctx.getFilesDir(), RUNNING_STATE_FILE);
            if (f.exists()) f.delete();
        } catch (Exception ignored) {}
    }

    private TouchOverlayView mTouchOverlay;
    private String mTouchMode = "rml";
    private File mGameDir;
    private AudioManager mAudioManager;
    private AudioFocusRequest mAudioFocusRequest;
    private boolean mNoisyReceiverRegistered = false;

    private final AudioManager.OnAudioFocusChangeListener mAudioFocusListener = focusChange -> {
        if (focusChange == AudioManager.AUDIOFOCUS_LOSS || focusChange == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) {
            safeSetAudioPaused(true);
        } else if (focusChange == AudioManager.AUDIOFOCUS_GAIN) {
            safeSetAudioPaused(false);
        }
    };

    private final BroadcastReceiver mNoisyReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (AudioManager.ACTION_AUDIO_BECOMING_NOISY.equals(intent.getAction())) {
                AppLog.i("OgsrActivity", "Audio becoming noisy (headphones unplugged) — pausing audio stream");
                safeSetAudioPaused(true);
            }
        }
    };

    private void requestGameAudioFocus() {
        try {
            if (mAudioManager == null) {
                mAudioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
            }
            if (mAudioManager == null) return;
            if (Build.VERSION.SDK_INT >= 26) {
                if (mAudioFocusRequest == null) {
                    AudioAttributes attrs = new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_GAME)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                            .build();
                    mAudioFocusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                            .setAudioAttributes(attrs)
                            .setAcceptsDelayedFocusGain(true)
                            .setOnAudioFocusChangeListener(mAudioFocusListener)
                            .build();
                }
                mAudioManager.requestAudioFocus(mAudioFocusRequest);
            } else {
                mAudioManager.requestAudioFocus(mAudioFocusListener, AudioManager.STREAM_MUSIC, AudioManager.AUDIOFOCUS_GAIN);
            }
        } catch (Exception ignored) {}
    }

    private void abandonGameAudioFocus() {
        try {
            if (mAudioManager == null) return;
            if (Build.VERSION.SDK_INT >= 26 && mAudioFocusRequest != null) {
                mAudioManager.abandonAudioFocusRequest(mAudioFocusRequest);
            } else {
                mAudioManager.abandonAudioFocus(mAudioFocusListener);
            }
        } catch (Exception ignored) {}
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL2", "main" };
    }

    @Override
    protected String[] getArguments() {
        Intent intent = getIntent();
        String argsStr = intent != null ? intent.getStringExtra(EXTRA_ARGS) : null;
        if (argsStr == null || argsStr.trim().isEmpty()) {
            return new String[] { "-nointro" };
        }
        List<String> list = new ArrayList<>();
        Matcher m = Pattern.compile("([^\"\\s]+|\"[^\"]*\")").matcher(argsStr.trim());
        while (m.find()) {
            String tok = m.group(1);
            if (tok.startsWith("\"") && tok.endsWith("\"") && tok.length() >= 2) {
                tok = tok.substring(1, tok.length() - 1);
            }
            list.add(tok);
        }
        return list.isEmpty() ? new String[] { "-nointro" } : list.toArray(new String[0]);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        Intent intent = getIntent();
        String path = intent != null ? intent.getStringExtra(EXTRA_GAME_PATH) : null;
        if (path != null && !path.trim().isEmpty()) {
            mGameDir = new File(path.trim());
        } else {
            File rootDir = new File(Environment.getExternalStorageDirectory(), "OGSR");
            boolean canUseRoot = Build.VERSION.SDK_INT < Build.VERSION_CODES.R || Environment.isExternalStorageManager();
            if (canUseRoot) {
                mGameDir = rootDir;
            } else {
                mGameDir = getExternalFilesDir(null);
                if (mGameDir == null) mGameDir = getFilesDir();
            }
        }
        mTouchMode = (intent != null && intent.hasExtra(EXTRA_TOUCH_MODE))
                ? intent.getStringExtra(EXTRA_TOUCH_MODE) : "rml";

        AppLog.init(mGameDir);
        AppLog.i("OgsrActivity", "Starting OGSR engine in: " + mGameDir.getAbsolutePath() + ", touch=" + mTouchMode);

        // Extract bundled SPIR-V shaders, RmlUi screens, rml_roboto font, and presets synchronously
        // before SDL_main starts so the engine never hits missing shaders or blank menus.
        try {
            boolean force = intent != null && intent.getBooleanExtra(EXTRA_FORCE_OVERLAY, false);
            OverlayExtractor.ensureExtracted(this, mGameDir, force, null);
        } catch (Exception e) {
            AppLog.e("OgsrActivity", "Overlay extraction failed", e);
            Toast.makeText(this, "Ошибка распаковки оверлея: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }

        // Sync launcher graphics & touch preferences into _appdata_/user.ltx
        syncUserLtx(intent);

        // Pass game directory to native x_ray.cpp via OGSR_GAME_PATH env var
        try {
            Os.setenv("OGSR_GAME_PATH", mGameDir.getAbsolutePath(), true);
        } catch (Exception e) {
            AppLog.e("OgsrActivity", "Failed to set OGSR_GAME_PATH", e);
        }

        super.onCreate(savedInstanceState);
        sInstance = new WeakReference<>(this);
        sNativeReady = true;
        sEngineRunning = true;
        requestGameAudioFocus();
        try {
            IntentFilter noisyFilter = new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY);
            if (Build.VERSION.SDK_INT >= 33) {
                registerReceiver(mNoisyReceiver, noisyFilter, Context.RECEIVER_NOT_EXPORTED);
            } else {
                registerReceiver(mNoisyReceiver, noisyFilter);
            }
            mNoisyReceiverRegistered = true;
        } catch (Exception ignored) {}
        String gameName = intent != null ? intent.getStringExtra(EXTRA_GAME_NAME) : "";
        writeRunningStateFile(this, mGameDir.getAbsolutePath(), gameName);
        hideSystemUI();

        if ("classic".equals(mTouchMode)) {
            attachClassicTouchOverlay();
        }
    }

    private void attachClassicTouchOverlay() {
        mTouchOverlay = new TouchOverlayView(this);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT);
        if (mLayout != null) {
            mLayout.addView(mTouchOverlay, lp);
        } else {
            addContentView(mTouchOverlay, lp);
        }
    }

    private void syncUserLtx(Intent intent) {
        if (intent == null || mGameDir == null) return;
        File appdata = new File(mGameDir, "_appdata_");
        if (!appdata.exists()) appdata.mkdirs();
        File userLtx = new File(appdata, "user.ltx");

        boolean overrideGfx = intent.getBooleanExtra(EXTRA_OVERRIDE_GFX, false);
        Map<String, String> overrides = new LinkedHashMap<>();
        String scale = intent.getStringExtra(EXTRA_RENDER_SCALE);
        String fps = intent.getStringExtra(EXTRA_FPS_LIMIT);
        String upscaler = intent.getStringExtra(EXTRA_UPSCALER);
        String upscalerQual = intent.getStringExtra(EXTRA_UPSCALER_QUAL);
        String framegen = intent.getStringExtra(EXTRA_FRAMEGEN);

        if (!userLtx.exists() || overrideGfx) {
            if (scale != null && !scale.isEmpty()) overrides.put("r_render_scale", scale);
            if (fps != null && !fps.isEmpty()) overrides.put("r_fps_lock", fps);
            if (upscaler != null && !upscaler.isEmpty()) overrides.put("r_upscaler", upscaler);
            if (upscalerQual != null && !upscalerQual.isEmpty()) overrides.put("r_upscaler_quality", upscalerQual);
            if (framegen != null && !framegen.isEmpty()) overrides.put("r_frame_gen", framegen);
        }
        // Only write touch_controls on first creation or when user explicitly enabled launcher override;
        // otherwise respect whatever the player configured in-game (including Auto-Tune 60 FPS!).
        if (!userLtx.exists() || overrideGfx) {
            overrides.put("touch_controls", "rml".equals(mTouchMode) ? "1" : "0");
        }

        if (!userLtx.exists()) {
            // Seed user.ltx from the chosen Vulkan preset on first launch
            String preset = intent.getStringExtra(EXTRA_PRESET);
            if (preset == null || preset.isEmpty()) preset = "rspec_vk_switch.ltx";
            File presetFile = new File(mGameDir, "gamedata/config/" + preset);
            StringBuilder sb = new StringBuilder();
            if (presetFile.exists()) {
                try (BufferedReader br = new BufferedReader(new FileReader(presetFile))) {
                    String line;
                    while ((line = br.readLine()) != null) {
                        String trimmed = line.trim();
                        if (trimmed.isEmpty() || trimmed.startsWith(";")) continue;
                        sb.append(trimmed).append("\n");
                    }
                } catch (Exception e) {
                    AppLog.w("UserLtx", "Failed to read preset " + preset + ": " + e.getMessage());
                }
            }
            for (Map.Entry<String, String> kv : overrides.entrySet()) {
                sb.append(kv.getKey()).append(" ").append(kv.getValue()).append("\n");
            }
            try (FileWriter fw = new FileWriter(userLtx)) {
                fw.write(sb.toString());
            } catch (Exception e) {
                AppLog.w("UserLtx", "Failed to write initial user.ltx: " + e.getMessage());
            }
            return;
        }

        if (overrides.isEmpty()) {
            AppLog.i("UserLtx", "Preserving existing in-game user.ltx (Auto-Tune / in-game settings kept)");
            return;
        }

        // Update existing user.ltx keys cleanly in-place
        List<String> lines = new ArrayList<>();
        try (BufferedReader br = new BufferedReader(new FileReader(userLtx))) {
            String line;
            while ((line = br.readLine()) != null) {
                lines.add(line);
            }
        } catch (Exception e) {
            return;
        }

        Map<String, Boolean> seen = new LinkedHashMap<>();
        for (int i = 0; i < lines.size(); i++) {
            String t = lines.get(i).trim();
            for (Map.Entry<String, String> kv : overrides.entrySet()) {
                String k = kv.getKey();
                if (t.startsWith(k + " ") || t.startsWith(k + "\t")) {
                    lines.set(i, k + " " + kv.getValue());
                    seen.put(k, true);
                    break;
                }
            }
        }
        for (Map.Entry<String, String> kv : overrides.entrySet()) {
            if (!seen.containsKey(kv.getKey())) {
                lines.add(kv.getKey() + " " + kv.getValue());
            }
        }
        try (FileWriter fw = new FileWriter(userLtx)) {
            for (String l : lines) fw.write(l + "\n");
        } catch (Exception e) {
            AppLog.w("UserLtx", "Failed to update user.ltx: " + e.getMessage());
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        hideSystemUI();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemUI();
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemUI();
        requestGameAudioFocus();
        safeSetAudioPaused(false);
        if (mTouchOverlay != null) mTouchOverlay.reloadConfig();
    }

    @Override
    protected void onPause() {
        safeSetAudioPaused(true);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        sNativeReady = false;
        abandonGameAudioFocus();
        if (mNoisyReceiverRegistered) {
            try { unregisterReceiver(mNoisyReceiver); } catch (Exception ignored) {}
            mNoisyReceiverRegistered = false;
        }
        sInstance.clear();
        sEngineRunning = false;
        clearRunningStateFile(this);
        super.onDestroy();
        // Ensure a completely clean native static state when switching builds later.
        Process.killProcess(Process.myPid());
    }

    @SuppressWarnings("deprecation")
    private void hideSystemUI() {
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_FULLSCREEN);
    }
}
