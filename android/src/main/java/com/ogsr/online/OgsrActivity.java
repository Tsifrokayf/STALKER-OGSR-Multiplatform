package com.ogsr.online;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Process;
import android.system.Os;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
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
    public static boolean isEngineRunning() { return sEngineRunning; }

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
        sEngineRunning = true;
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

        Map<String, String> overrides = new LinkedHashMap<>();
        String scale = intent.getStringExtra(EXTRA_RENDER_SCALE);
        String fps = intent.getStringExtra(EXTRA_FPS_LIMIT);
        if (scale != null && !scale.isEmpty()) overrides.put("r_render_scale", scale);
        if (fps != null && !fps.isEmpty()) overrides.put("r_fps_lock", fps);
        overrides.put("touch_controls", "rml".equals(mTouchMode) ? "1" : "0");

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
        if (mTouchOverlay != null) mTouchOverlay.reloadConfig();
    }

    @Override
    protected void onDestroy() {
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
