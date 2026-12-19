package com.ogsr.online;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Environment;
import android.provider.DocumentsContract;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.UUID;

/**
 * Manages multiple S.T.A.L.K.E.R. OGSR game / mod / build folders ("profiles"),
 * persisting them in SharedPreferences with automatic metadata detection and
 * seamless migration from older single-folder launcher preferences.
 */
public final class GameProfileManager {

    private static final String PREF_PROFILES_JSON = "profiles_json_v1";
    private static final String PREF_ACTIVE_ID     = "active_profile_id_v1";
    private static final String PREF_CLEANUP_COP   = "profiles_cleanup_cop_v1";

    // Legacy preference keys (migrated automatically on first run)
    private static final String LEGACY_STORAGE_MODE = "storage_mode_v2";
    private static final String LEGACY_CUSTOM_PATH  = "custom_game_path";
    private static final String LEGACY_EXTRA_ARGS   = "extra_args";

    public static final class GameProfile {
        public String id = "";
        public String path = "";
        public String customName = "";
        public String customVersion = "";
        public String detectedName = "";
        public String detectedVersion = "";
        public String detectedSource = "";
        public String extraArgs = "";
        public long lastPlayedMs = 0L;

        public String getDisplayName() {
            if (customName != null && !customName.trim().isEmpty()) return customName.trim();
            if (detectedName != null && !detectedName.trim().isEmpty()) return detectedName.trim();
            File f = new File(path);
            String n = f.getName();
            return (n != null && !n.trim().isEmpty()) ? n : "OGSR";
        }

        public String getDisplayVersion() {
            if (customVersion != null && !customVersion.trim().isEmpty()) return customVersion.trim();
            return detectedVersion != null ? detectedVersion.trim() : "";
        }

        public boolean isUsingCustomMeta() {
            return (customName != null && !customName.trim().isEmpty())
                    || (customVersion != null && !customVersion.trim().isEmpty());
        }

        public JSONObject toJson() {
            JSONObject jo = new JSONObject();
            try {
                jo.put("id", id);
                jo.put("path", path);
                jo.put("customName", customName != null ? customName : "");
                jo.put("customVersion", customVersion != null ? customVersion : "");
                jo.put("detectedName", detectedName != null ? detectedName : "");
                jo.put("detectedVersion", detectedVersion != null ? detectedVersion : "");
                jo.put("detectedSource", detectedSource != null ? detectedSource : "");
                jo.put("extraArgs", extraArgs != null ? extraArgs : "");
                jo.put("lastPlayedMs", lastPlayedMs);
            } catch (Exception ignored) {}
            return jo;
        }

        public static GameProfile fromJson(JSONObject jo) {
            GameProfile p = new GameProfile();
            p.id = jo.optString("id", UUID.randomUUID().toString());
            p.path = jo.optString("path", "");
            p.customName = jo.optString("customName", "");
            p.customVersion = jo.optString("customVersion", "");
            p.detectedName = jo.optString("detectedName", "");
            p.detectedVersion = jo.optString("detectedVersion", "");
            p.detectedSource = jo.optString("detectedSource", "");
            p.extraArgs = jo.optString("extraArgs", "");
            p.lastPlayedMs = jo.optLong("lastPlayedMs", 0L);
            return p;
        }
    }

    private final Context mContext;
    private final SharedPreferences mPrefs;
    private final List<GameProfile> mProfiles = new ArrayList<>();
    private String mActiveId = "";

    public GameProfileManager(Context ctx, SharedPreferences prefs) {
        mContext = ctx.getApplicationContext();
        mPrefs = prefs;
        load();
    }

    public List<GameProfile> getProfiles() {
        return new ArrayList<>(mProfiles);
    }

    public GameProfile getActiveProfile() {
        for (GameProfile p : mProfiles) {
            if (p.id.equals(mActiveId)) return p;
        }
        if (!mProfiles.isEmpty()) {
            mActiveId = mProfiles.get(0).id;
            save();
            return mProfiles.get(0);
        }
        GameProfile def = createDefaultProfile();
        mProfiles.add(def);
        mActiveId = def.id;
        save();
        return def;
    }

    public void setActiveProfile(String id) {
        if (id == null || id.isEmpty()) return;
        for (GameProfile p : mProfiles) {
            if (p.id.equals(id)) {
                mActiveId = id;
                save();
                return;
            }
        }
    }

    public GameProfile findByPath(String rawPath) {
        String norm = normalizePath(rawPath);
        for (GameProfile p : mProfiles) {
            if (normalizePath(p.path).equals(norm)) return p;
        }
        return null;
    }

    public GameProfile addProfile(String rawPath, String customName, String customVersion, boolean setActive) {
        String norm = normalizePath(rawPath);
        if (norm.isEmpty()) return null;

        GameProfile existing = findByPath(norm);
        if (existing != null) {
            if (customName != null && !customName.trim().isEmpty()) existing.customName = customName.trim();
            if (customVersion != null && !customVersion.trim().isEmpty()) existing.customVersion = customVersion.trim();
            refreshMetadata(existing);
            if (setActive) mActiveId = existing.id;
            save();
            return existing;
        }

        GameProfile p = new GameProfile();
        p.id = UUID.randomUUID().toString();
        p.path = norm;
        p.customName = customName != null ? customName.trim() : "";
        p.customVersion = customVersion != null ? customVersion.trim() : "";
        refreshMetadata(p);
        mProfiles.add(p);
        if (setActive || mActiveId.isEmpty()) {
            mActiveId = p.id;
        }
        save();
        return p;
    }

    public void updateProfile(GameProfile p) {
        if (p == null) return;
        p.path = normalizePath(p.path);
        refreshMetadata(p);
        save();
    }

    public boolean removeProfile(String id) {
        if (mProfiles.size() <= 1) return false;
        for (int i = 0; i < mProfiles.size(); i++) {
            if (mProfiles.get(i).id.equals(id)) {
                mProfiles.remove(i);
                if (id.equals(mActiveId)) {
                    mActiveId = mProfiles.get(Math.max(0, i - 1)).id;
                }
                save();
                return true;
            }
        }
        return false;
    }

    public ModMetadataDetector.ModMeta refreshMetadata(GameProfile p) {
        if (p == null) return new ModMetadataDetector.ModMeta();
        ModMetadataDetector.ModMeta meta = ModMetadataDetector.detect(new File(p.path));
        p.detectedName = meta.name;
        p.detectedVersion = meta.version;
        p.detectedSource = meta.source;
        return meta;
    }

    public void refreshAllMetadata() {
        for (GameProfile p : mProfiles) {
            refreshMetadata(p);
        }
        save();
    }

    public void markPlayed(GameProfile p) {
        if (p == null) return;
        p.lastPlayedMs = System.currentTimeMillis();
        save();
    }

    public boolean needsExternalStoragePermission(GameProfile p) {
        if (p == null || p.path == null) return true;
        File appExt = mContext.getExternalFilesDir(null);
        File appInt = mContext.getFilesDir();
        String norm = normalizePath(p.path);
        if (appExt != null && norm.startsWith(normalizePath(appExt.getAbsolutePath()))) return false;
        if (appInt != null && norm.startsWith(normalizePath(appInt.getAbsolutePath()))) return false;
        return true;
    }

    public void save() {
        JSONArray arr = new JSONArray();
        for (GameProfile p : mProfiles) {
            arr.put(p.toJson());
        }
        mPrefs.edit()
                .putString(PREF_PROFILES_JSON, arr.toString())
                .putString(PREF_ACTIVE_ID, mActiveId)
                .apply();
    }

    private void load() {
        mProfiles.clear();
        String json = mPrefs.getString(PREF_PROFILES_JSON, "");
        mActiveId = mPrefs.getString(PREF_ACTIVE_ID, "");

        if (json != null && !json.trim().isEmpty()) {
            try {
                JSONArray arr = new JSONArray(json);
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject jo = arr.optJSONObject(i);
                    if (jo != null) {
                        GameProfile p = GameProfile.fromJson(jo);
                        if (!p.path.isEmpty()) {
                            mProfiles.add(p);
                        }
                    }
                }
            } catch (Exception ignored) {}
        }

        if (mProfiles.isEmpty()) {
            GameProfile initial = createDefaultProfile();
            mProfiles.add(initial);
            mActiveId = initial.id;
            save();
        } else if (!mPrefs.getBoolean(PREF_CLEANUP_COP, false)) {
            // One-time cleanup for alpha29 auto-scan bug that could pick up CoP/OpenXRay
            // internal subfolders (levels, localization, mp, patches, resources).
            boolean changed = false;
            List<GameProfile> cleaned = new ArrayList<>();
            for (GameProfile p : mProfiles) {
                File f = new File(p.path);
                if (ModMetadataDetector.isXrayServiceSubfolder(f) && !ModMetadataDetector.looksLikeGameFolder(f)) {
                    changed = true;
                    continue;
                }
                cleaned.add(p);
            }
            if (changed && !cleaned.isEmpty()) {
                mProfiles.clear();
                mProfiles.addAll(cleaned);
                boolean activeStillPresent = false;
                for (GameProfile p : mProfiles) {
                    if (p.id.equals(mActiveId)) {
                        activeStillPresent = true;
                        break;
                    }
                }
                if (!activeStillPresent) {
                    mActiveId = mProfiles.get(0).id;
                }
                save();
            }
            mPrefs.edit().putBoolean(PREF_CLEANUP_COP, true).apply();
        }
    }

    private GameProfile createDefaultProfile() {
        int legacyMode = mPrefs.getInt(LEGACY_STORAGE_MODE, 0);
        String defaultRoot = new File(Environment.getExternalStorageDirectory(), "OGSR").getAbsolutePath();
        String path;
        if (legacyMode == 1) {
            String custom = mPrefs.getString(LEGACY_CUSTOM_PATH, defaultRoot).trim();
            path = custom.isEmpty() ? defaultRoot : custom;
        } else if (legacyMode == 2) {
            File ext = mContext.getExternalFilesDir(null);
            path = (ext != null ? ext : mContext.getFilesDir()).getAbsolutePath();
        } else {
            path = defaultRoot;
        }

        GameProfile p = new GameProfile();
        p.id = UUID.randomUUID().toString();
        p.path = normalizePath(path);
        p.extraArgs = mPrefs.getString(LEGACY_EXTRA_ARGS, "").trim();
        refreshMetadata(p);
        return p;
    }

    public static String normalizePath(String raw) {
        if (raw == null) return "";
        String s = raw.trim();
        while (s.length() > 1 && (s.endsWith("/") || s.endsWith("\\"))) {
            s = s.substring(0, s.length() - 1);
        }
        return s;
    }

    /**
     * Resolves an Android SAF ACTION_OPEN_DOCUMENT_TREE Uri into a filesystem path
     * usable by native C++ chdir()/fopen() under MANAGE_EXTERNAL_STORAGE.
     */
    public static String resolveTreeUriToPath(Uri treeUri) {
        if (treeUri == null) return null;
        try {
            if ("file".equalsIgnoreCase(treeUri.getScheme())) {
                return normalizePath(treeUri.getPath());
            }
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            if (docId == null || docId.isEmpty()) return null;

            int colon = docId.indexOf(':');
            if (colon < 0) return null;

            String volume = docId.substring(0, colon);
            String relPath = docId.substring(colon + 1);
            while (relPath.startsWith("/")) relPath = relPath.substring(1);

            if ("primary".equalsIgnoreCase(volume)) {
                File base = Environment.getExternalStorageDirectory();
                return normalizePath(relPath.isEmpty() ? base.getAbsolutePath() : new File(base, relPath).getAbsolutePath());
            }
            if ("home".equalsIgnoreCase(volume)) {
                File base = new File(Environment.getExternalStorageDirectory(), "Documents");
                return normalizePath(relPath.isEmpty() ? base.getAbsolutePath() : new File(base, relPath).getAbsolutePath());
            }
            // External SD card or USB OTG volume (e.g. "XXXX-XXXX:Mods/OGSR")
            File volRoot = new File("/storage", volume);
            if (volRoot.exists() || volume.toLowerCase(Locale.US).matches("[0-9a-f]{4}-[0-9a-f]{4}")) {
                return normalizePath(relPath.isEmpty() ? volRoot.getAbsolutePath() : new File(volRoot, relPath).getAbsolutePath());
            }
        } catch (Exception ignored) {}
        return null;
    }
}
