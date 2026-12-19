package com.ogsr.online;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.res.AssetManager;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Extracts bundled Vulkan SPIR-V shaders, RmlUi screens, rml_roboto font atlas,
 * Vulkan presets, and default fsgame.ltx from APK assets/ogsr_overlay/ into the game directory.
 */
public final class OverlayExtractor {
    private static final String ASSET_ROOT = "ogsr_overlay";
    private static final String STAMP_FILE = ".ogsr_overlay_stamp";

    public interface ProgressCallback {
        void onProgress(String message);
    }

    private OverlayExtractor() {}

    public static String currentStamp(Context ctx) {
        try {
            PackageInfo pi = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), 0);
            long vc = pi.getLongVersionCode();
            return vc + ":" + pi.lastUpdateTime;
        } catch (Exception e) {
            return "1:0";
        }
    }

    public static boolean needsExtraction(Context ctx, File gameDir) {
        File stamp = new File(gameDir, STAMP_FILE);
        File shadersDir = new File(gameDir, "gamedata/shaders");
        File menuRml = new File(gameDir, "gamedata/config/ui_rml/main_menu.rml");
        if (!stamp.exists() || !shadersDir.isDirectory() || !menuRml.exists()) {
            return true;
        }
        String[] spvs = shadersDir.list((d, name) -> name.endsWith(".spv"));
        if (spvs == null || spvs.length < 100) {
            return true;
        }
        try (BufferedReader br = new BufferedReader(new FileReader(stamp))) {
            String line = br.readLine();
            return !currentStamp(ctx).equals(line);
        } catch (IOException e) {
            return true;
        }
    }

    public static void forceResetStamp(File gameDir) {
        File stamp = new File(gameDir, STAMP_FILE);
        if (stamp.exists()) stamp.delete();
    }

    public static void ensureExtracted(Context ctx, File gameDir, boolean force, ProgressCallback cb) throws IOException {
        if (!gameDir.exists() && !gameDir.mkdirs()) {
            throw new IOException("Cannot create game directory: " + gameDir.getAbsolutePath());
        }
        ensureStandardDirs(gameDir);

        if (!force && !needsExtraction(ctx, gameDir)) {
            AppLog.i("Overlay", "Overlay up to date at " + gameDir.getAbsolutePath());
            return;
        }

        AppLog.i("Overlay", "Extracting bundled overlay into " + gameDir.getAbsolutePath());
        AssetManager am = ctx.getAssets();
        int[] count = {0};
        copyAssetTree(am, ASSET_ROOT, gameDir, count, cb);

        try (FileWriter fw = new FileWriter(new File(gameDir, STAMP_FILE))) {
            fw.write(currentStamp(ctx));
        }
        AppLog.i("Overlay", "Overlay extracted: " + count[0] + " files");
    }

    public static void ensureStandardDirs(File gameDir) {
        String[] subdirs = {
            "_appdata_",
            "_appdata_/logs",
            "_appdata_/savedgames",
            "_appdata_/screenshots",
            "gamedata",
            "gamedata/config",
            "gamedata/config/ui_rml",
            "gamedata/shaders",
            "gamedata/textures/ui/fonts",
            "mods"
        };
        for (String s : subdirs) {
            File d = new File(gameDir, s);
            if (!d.exists()) d.mkdirs();
        }
    }

    private static void copyAssetTree(AssetManager am, String assetPath, File outDir,
                                      int[] count, ProgressCallback cb) throws IOException {
        String[] list = am.list(assetPath);
        if (list == null || list.length == 0) {
            return;
        }
        for (String name : list) {
            String childAsset = assetPath + "/" + name;
            File outFile = new File(outDir, name);
            String[] sub = am.list(childAsset);
            if (sub != null && sub.length > 0) {
                if (!outFile.exists()) outFile.mkdirs();
                copyAssetTree(am, childAsset, outFile, count, cb);
            } else {
                // Never overwrite an existing user/mod fsgame.ltx, external.ltx, or custom scripts/*.script
                boolean preserveIfExists = "fsgame.ltx".equalsIgnoreCase(name)
                        || "external.ltx".equalsIgnoreCase(name)
                        || (childAsset.contains("/scripts/") && name.endsWith(".script"));
                if (preserveIfExists && outFile.exists() && outFile.length() > 0) {
                    continue;
                }
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                try (InputStream in = am.open(childAsset);
                     OutputStream out = new FileOutputStream(outFile)) {
                    byte[] buf = new byte[32768];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                }
                count[0]++;
                if (cb != null && (count[0] % 25 == 0 || count[0] == 1)) {
                    cb.onProgress("Распаковка ресурсов (" + count[0] + "): " + name);
                }
            }
        }
    }
}
