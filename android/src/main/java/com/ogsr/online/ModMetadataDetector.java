package com.ogsr.online;

import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.Date;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Inspects a S.T.A.L.K.E.R. SoC / OGSR build or mod folder and automatically
 * extracts its display title, version, archive breakdown, and save count.
 *
 * Detection order (highest accuracy first):
 *  1. .ogsr_mod_meta.json written by the native engine from mounted virtual FS (sees packed .db/.sq)
 *  2. Unpacked gamedata/config/ LTX files ([mod_ver], system.ltx, defines.ltx, external.ltx, etc.)
 *  3. Unpacked XML string tables (ui_st_mm.xml, st_mm_version.xml) and menu Lua scripts
 *  4. Root manifest / version / readme / changelog files (ignoring our bundled CREDITS.txt)
 *  5. Recent engine logs in _appdata_/logs/*.log
 *  6. Archive signatures (.db0..dbd SoC patch detection, .sq_*, .db_base_configs, known mod packs)
 *  7. Smart folder-name parsing (separates clean title and version token)
 */
public final class ModMetadataDetector {

    public static final String NATIVE_META_FILE = ".ogsr_mod_meta.json";

    private static final Charset CP1251 = Charset.forName("windows-1251");

    // Matches common version tokens like v1.0006, 2.1.412, v1.18a, 3.589.1, build 1234, 19.03.2024
    private static final Pattern VERSION_TOKEN_PATTERN = Pattern.compile(
            "(?i)(?:\\b(?:v|ver\\.?|version|build|patch|rel|release|rev|r)[\\s._-]*(\\d+(?:[._-]\\d+){0,3}[a-z]?)"
            + "|\\b(\\d+\\.\\d+(?:\\.\\d+){0,2}[a-z]?)"
            + "|\\b(\\d{2}\\.\\d{2}\\.\\d{4})\\b)");

    private static final Pattern XML_STRING_PATTERN = Pattern.compile(
            "<string\\s+id\\s*=\\s*\"([^\"]+)\"[^>]*>\\s*<text>(.*?)</text>",
            Pattern.CASE_INSENSITIVE | Pattern.DOTALL);

    private static final Pattern LUA_SETTEXT_PATTERN = Pattern.compile(
            "(?i)(?:ver|mod_ver|version|lbl_ver|static_ver)[^\\n]{0,30}(?:SetText|SetTextST)\\s*\\(\\s*[\"']([^\"'\\n]{3,90})[\"']\\s*(?:\\)|\\.\\.)");

    private static final Pattern LUA_MODVER_ASSIGN = Pattern.compile(
            "(?i)\\b(?:mod_ver|mod_version|game_ver|game_version)\\s*=\\s*[\"']([^\"'\\n]{3,90})[\"']");

    private static final Set<String> SCAN_SKIP_DIRS = new HashSet<>(Arrays.asList(
            "android", "dcim", "pictures", "movies", "music", "ringtones",
            "notifications", "alarms", "podcasts", "audiobooks", "documents",
            "recordings", "miui", "samsung", "coloros", "coloros-globalizer",
            "oneplus", "lost.dir", "backup", "browser", "vk", "rar", "winlator",
            "gamedata", "_appdata_", "appdata", "_update", "mods", "bin", "bin_x64",
            "shaders", "textures", "meshes", "sounds", "scripts", "config", "configs",
            "levels", "localization", "mp", "patches", "resources", "database",
            "plugins", "logs", "savedgames", "screenshots", "openxray"
    ));

    private static final Set<String> XRAY_SUBFOLDER_NAMES = new HashSet<>(Arrays.asList(
            "levels", "localization", "mp", "patches", "resources", "database",
            "gamedata", "mods", "bin", "bin_x64", "_appdata_", "appdata", "plugins"
    ));

    private static final Set<String> IGNORED_META_STRINGS = new HashSet<>(Arrays.asList(
            "ver", "ver.", "v", "v.", "version", "version:", "ver:",
            "mod", "mod:", "mod version", "mod version:", "версия", "версия:",
            "engine", "engine version", "engine version:", "build", "build:",
            "filename", "fileage", "ogsr", "xray"
    ));

    private static final Map<String, String> KNOWN_MOD_SIGNATURES = new LinkedHashMap<>();
    static {
        KNOWN_MOD_SIGNATURES.put("ogsr_ga", "OGSR: Gunslinger Addon");
        KNOWN_MOD_SIGNATURES.put("gunslinger", "OGSR: Gunslinger Addon");
        KNOWN_MOD_SIGNATURES.put("ns_ogsr", "Народная Солянка OGSR");
        KNOWN_MOD_SIGNATURES.put("solyanka", "Народная Солянка OGSR");
        KNOWN_MOD_SIGNATURES.put("op_ogsr", "ОП OGSR");
        KNOWN_MOD_SIGNATURES.put("op-2", "ОП-2 OGSR");
        KNOWN_MOD_SIGNATURES.put("op2", "ОП-2 OGSR");
        KNOWN_MOD_SIGNATURES.put("radiophobia", "Radiophobia 3");
        KNOWN_MOD_SIGNATURES.put("nlc", "NLC 7 OGSR");
        KNOWN_MOD_SIGNATURES.put("olr", "Oblivion Lost Remake OGSR");
        KNOWN_MOD_SIGNATURES.put("secret_trails", "Тайные Тропы 2 OGSR");
        KNOWN_MOD_SIGNATURES.put("tt2", "Тайные Тропы 2 OGSR");
        KNOWN_MOD_SIGNATURES.put("wind_of_time", "Ветер Времени OGSR");
        KNOWN_MOD_SIGNATURES.put("spatial", "Пространственная Аномалия");
        KNOWN_MOD_SIGNATURES.put("dsh", "dsh-mod OGSR");
        KNOWN_MOD_SIGNATURES.put("new_arsenal", "Новый Арсенал OGSR");
        KNOWN_MOD_SIGNATURES.put("golden_sphere", "Золотой Шар OGSR");
        KNOWN_MOD_SIGNATURES.put("zolotoj", "Золотой Шар OGSR");
        KNOWN_MOD_SIGNATURES.put("fotograf", "Фотограф OGSR");
        KNOWN_MOD_SIGNATURES.put("silence", "SILENCE Mod OGSR");
        KNOWN_MOD_SIGNATURES.put("survivor", "Survivor OGSR");
        KNOWN_MOD_SIGNATURES.put("entombed", "Entombed One OGSR");
        KNOWN_MOD_SIGNATURES.put("reaper", "Reaper Engine OGSR");
        KNOWN_MOD_SIGNATURES.put("ogse", "OGSE / OGSR");
        KNOWN_MOD_SIGNATURES.put("autumn_aurora", "Autumn Aurora");
        KNOWN_MOD_SIGNATURES.put("zrp", "SoC + ZRP");
        KNOWN_MOD_SIGNATURES.put("amk", "AMK Mod");
        KNOWN_MOD_SIGNATURES.put("shadows_addon", "Shadows Addon");
        KNOWN_MOD_SIGNATURES.put("narsol", "Народная Солянка OGSR");
    }

    public static final class ModMeta {
        public String name = "";
        public String version = "";
        public String source = "";
        public String buildDate = "";
        public int dbCount = 0;
        public int sqCount = 0;
        public int xdbCount = 0;
        public int saveCount = 0;
        public boolean exists = false;
        public boolean hasGamedataConfig = false;
        public boolean hasFsgame = false;
        public boolean hasNativeMeta = false;
        public boolean copWeather = false;

        public boolean isPlayable() {
            return dbCount > 0 || sqCount > 0 || xdbCount > 0 || hasGamedataConfig;
        }

        public boolean isGamedataOnly() {
            return dbCount == 0 && sqCount == 0 && xdbCount == 0 && hasGamedataConfig;
        }

        public String summaryLine() {
            if (!exists) return "Папка не найдена на диске";
            List<String> parts = new ArrayList<>();
            if (dbCount > 0) parts.add(dbCount + " .db");
            if (sqCount > 0) parts.add(sqCount + " .sq");
            if (xdbCount > 0) parts.add(xdbCount + " .xdb");
            if (hasGamedataConfig) parts.add("gamedata");
            if (saveCount > 0) parts.add(saveCount + " " + pluralSaves(saveCount));
            if (parts.isEmpty()) return "Пустая папка — скопируйте файлы или нажмите «Импорт ZIP»";
            String base = joinDots(parts);
            if (isGamedataOnly()) {
                base += " (без базовых .db)";
            }
            return base;
        }

        private static String pluralSaves(int n) {
            int m100 = n % 100;
            int m10 = n % 10;
            if (m100 >= 11 && m100 <= 14) return "сейвов";
            if (m10 == 1) return "сейв";
            if (m10 >= 2 && m10 <= 4) return "сейва";
            return "сейвов";
        }

        private static String joinDots(List<String> items) {
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < items.size(); i++) {
                if (i > 0) sb.append(" · ");
                sb.append(items.get(i));
            }
            return sb.toString();
        }
    }

    private ModMetadataDetector() {}

    public static ModMeta detect(File dir) {
        ModMeta meta = new ModMeta();
        if (dir == null) {
            meta.name = "OGSR";
            return meta;
        }
        meta.exists = dir.isDirectory();

        String folderName = dir.getName();
        if (folderName == null || folderName.trim().isEmpty()) {
            folderName = "OGSR";
        }

        if (!meta.exists) {
            String[] fromFolder = splitNameAndVersion(cleanFolderTitle(folderName));
            meta.name = !fromFolder[0].isEmpty() ? fromFolder[0] : folderName;
            meta.version = fromFolder[1];
            meta.source = "имя папки";
            return meta;
        }

        // 0. Scan directory files (archives, saves, config presence)
        boolean hasDb0 = false, hasDba = false, hasDbb = false, hasDbc = false, hasDbd = false;
        boolean hasBaseConfigsDb = false;
        long newestArchiveMtime = 0L;
        StringBuilder archiveNamesLower = new StringBuilder();

        File[] rootFiles = dir.listFiles();
        if (rootFiles != null) {
            for (File f : rootFiles) {
                if (!f.isFile()) continue;
                String lower = f.getName().toLowerCase(Locale.US);
                if (lower.equals("fsgame.ltx")) {
                    meta.hasFsgame = true;
                } else if (isSoCDbArchiveName(lower)) {
                    meta.dbCount++;
                    archiveNamesLower.append(' ').append(lower);
                    if (f.lastModified() > newestArchiveMtime) newestArchiveMtime = f.lastModified();
                    if (lower.endsWith(".db0")) hasDb0 = true;
                    if (lower.endsWith(".dba")) hasDba = true;
                    if (lower.endsWith(".dbb")) hasDbb = true;
                    if (lower.endsWith(".dbc")) hasDbc = true;
                    if (lower.endsWith(".dbd")) hasDbd = true;
                    if (lower.contains("db_base_configs") || lower.contains("db_configs")) {
                        hasBaseConfigsDb = true;
                        meta.buildDate = formatDate(f.lastModified());
                    }
                } else if (isSoCSqArchiveName(lower)) {
                    meta.sqCount++;
                    archiveNamesLower.append(' ').append(lower);
                    if (f.lastModified() > newestArchiveMtime) newestArchiveMtime = f.lastModified();
                    if (lower.contains("config")) {
                        hasBaseConfigsDb = true;
                        meta.buildDate = formatDate(f.lastModified());
                    }
                } else if (lower.endsWith(".xdb") || lower.contains(".xdb")) {
                    meta.xdbCount++;
                    archiveNamesLower.append(' ').append(lower);
                }
            }
        }

        File modsDir = new File(dir, "mods");
        if (modsDir.isDirectory()) {
            File[] modFiles = modsDir.listFiles();
            if (modFiles != null) {
                for (File f : modFiles) {
                    if (!f.isFile()) continue;
                    String lower = f.getName().toLowerCase(Locale.US);
                    if (lower.contains(".xdb") || lower.contains(".db") || lower.contains(".sq")) {
                        meta.xdbCount++;
                        archiveNamesLower.append(' ').append(lower);
                    }
                }
            }
        }

        meta.hasGamedataConfig = new File(dir, "gamedata/config/system.ltx").isFile();

        File savesDir = new File(dir, "_appdata_/savedgames");
        if (savesDir.isDirectory()) {
            File[] savs = savesDir.listFiles((d, n) -> n.toLowerCase(Locale.US).endsWith(".sav"));
            if (savs != null) meta.saveCount = savs.length;
        }
        if (meta.buildDate.isEmpty() && newestArchiveMtime > 0L) {
            meta.buildDate = formatDate(newestArchiveMtime);
        }

        String foundName = "";
        String foundVer = "";
        String foundSource = "";

        // 1. Native engine cached metadata (.ogsr_mod_meta.json)
        File nativeMetaFile = new File(dir, NATIVE_META_FILE);
        if (nativeMetaFile.isFile() && nativeMetaFile.length() > 2 && nativeMetaFile.length() < 16384) {
            try {
                JSONObject jo = new JSONObject(readTextAuto(nativeMetaFile, 16384));
                meta.hasNativeMeta = true;
                meta.copWeather = jo.optBoolean("cop_weather", false);
                String nm = cleanDisplay(jo.optString("mod_name", ""));
                String mv = cleanDisplay(jo.optString("mod_ver", ""));
                String ds = cleanDisplay(jo.optString("db_stamp", ""));
                if (!ds.isEmpty()) meta.buildDate = ds;

                if (!nm.isEmpty() && !mv.isEmpty()) {
                    foundName = nm;
                    foundVer = mv;
                    foundSource = "движок [mod_ver]";
                } else if (!mv.isEmpty()) {
                    String[] sp = splitNameAndVersion(mv);
                    foundName = sp[0];
                    foundVer = sp[1];
                    if (foundName.isEmpty()) {
                        foundVer = mv;
                    }
                    foundSource = "движок [mod_ver]";
                } else if (!nm.isEmpty()) {
                    String[] sp = splitNameAndVersion(nm);
                    foundName = !sp[0].isEmpty() ? sp[0] : nm;
                    foundVer = sp[1];
                    foundSource = "движок [mod_name]";
                }
            } catch (Exception ignored) {}
        }

        // 2. Unpacked gamedata/config LTX files ([mod_ver], [version], etc.)
        if (foundName.isEmpty() || foundVer.isEmpty()) {
            String[] ltxCandidates = {
                "gamedata/config/mod_ver.ltx",
                "gamedata/config/system.ltx",
                "gamedata/config/defines.ltx",
                "gamedata/config/external.ltx",
                "gamedata/config/ogsr_version.ltx",
                "gamedata/config/version.ltx",
                "gamedata/config/mod_info.ltx",
                "gamedata/configs/system.ltx"
            };
            for (String rel : ltxCandidates) {
                File f = new File(dir, rel);
                if (!f.isFile()) continue;
                String[] res = parseLtxModMeta(f);
                if (res != null) {
                    if (foundName.isEmpty() && !res[0].isEmpty()) foundName = res[0];
                    if (foundVer.isEmpty() && !res[1].isEmpty()) foundVer = res[1];
                    if (foundSource.isEmpty() && (!res[0].isEmpty() || !res[1].isEmpty())) {
                        foundSource = f.getName();
                    }
                    if (!foundName.isEmpty() && !foundVer.isEmpty()) break;
                }
            }
        }

        // 3. XML string tables & Lua main-menu scripts
        if (foundName.isEmpty() || foundVer.isEmpty()) {
            String[] xmlCandidates = {
                "gamedata/config/text/rus/ui_st_mm.xml",
                "gamedata/config/text/rus/st_mm_version.xml",
                "gamedata/config/text/rus/ui_st_other.xml",
                "gamedata/config/text/eng/ui_st_mm.xml"
            };
            for (String rel : xmlCandidates) {
                File f = new File(dir, rel);
                if (!f.isFile()) continue;
                String[] res = parseXmlModMeta(f);
                if (res != null) {
                    if (foundName.isEmpty() && !res[0].isEmpty()) foundName = res[0];
                    if (foundVer.isEmpty() && !res[1].isEmpty()) foundVer = res[1];
                    if (foundSource.isEmpty() && (!res[0].isEmpty() || !res[1].isEmpty())) {
                        foundSource = f.getName();
                    }
                    if (!foundName.isEmpty() && !foundVer.isEmpty()) break;
                }
            }
        }

        if (foundName.isEmpty() || foundVer.isEmpty()) {
            String[] scriptCandidates = {
                "gamedata/scripts/ui_main_menu.script",
                "gamedata/scripts/ogsr_version.script",
                "gamedata/scripts/mod_ver.script",
                "gamedata/scripts/ver.script"
            };
            for (String rel : scriptCandidates) {
                File f = new File(dir, rel);
                if (!f.isFile()) continue;
                String[] res = parseLuaModMeta(f);
                if (res != null) {
                    if (foundName.isEmpty() && !res[0].isEmpty()) foundName = res[0];
                    if (foundVer.isEmpty() && !res[1].isEmpty()) foundVer = res[1];
                    if (foundSource.isEmpty() && (!res[0].isEmpty() || !res[1].isEmpty())) {
                        foundSource = f.getName();
                    }
                    if (!foundName.isEmpty() && !foundVer.isEmpty()) break;
                }
            }
        }

        // 4. Root JSON / TXT manifests, version.txt, readme / changelog
        if (foundName.isEmpty() || foundVer.isEmpty()) {
            String[] jsonCandidates = {
                "mod_info.json", "manifest.json", "ogsr_manifest.json", "update.json", "version.json"
            };
            for (String rel : jsonCandidates) {
                File f = new File(dir, rel);
                if (!f.isFile() || f.length() > 65536) continue;
                String[] res = parseJsonManifest(f);
                if (res != null) {
                    if (foundName.isEmpty() && !res[0].isEmpty()) foundName = res[0];
                    if (foundVer.isEmpty() && !res[1].isEmpty()) foundVer = res[1];
                    if (foundSource.isEmpty() && (!res[0].isEmpty() || !res[1].isEmpty())) {
                        foundSource = f.getName();
                    }
                    if (!foundName.isEmpty() && !foundVer.isEmpty()) break;
                }
            }
        }

        if (foundName.isEmpty() || foundVer.isEmpty()) {
            String[] txtCandidates = {
                "version.txt", "mod_version.txt", "ver.txt", "build.txt",
                "changelog.txt", "readme.txt", "README.md", "ReadMe.txt", "read_me.txt"
            };
            for (String rel : txtCandidates) {
                File f = new File(dir, rel);
                if (!f.isFile() || f.length() == 0) continue;
                String[] res = parseTextModInfo(f, rel.toLowerCase(Locale.US).contains("ver") || rel.toLowerCase(Locale.US).contains("build"));
                if (res != null) {
                    if (foundName.isEmpty() && !res[0].isEmpty()) foundName = res[0];
                    if (foundVer.isEmpty() && !res[1].isEmpty()) foundVer = res[1];
                    if (foundSource.isEmpty() && (!res[0].isEmpty() || !res[1].isEmpty())) {
                        foundSource = f.getName();
                    }
                    if (!foundName.isEmpty() && !foundVer.isEmpty()) break;
                }
            }
        }

        // 5. Known mod signature from folder name + archive names + fsgame.ltx
        String combinedHints = (folderName + " " + archiveNamesLower.toString()).toLowerCase(Locale.US);
        String knownTitle = matchKnownModSignature(combinedHints);
        if (foundName.isEmpty() && !knownTitle.isEmpty()) {
            foundName = knownTitle;
            if (foundSource.isEmpty()) foundSource = "сигнатура архивов";
        }

        // 6. Archive structure hints (OGSR-GA / SoC patch 1.0000..1.0006)
        String socPatch = "";
        if (hasDbd) socPatch = "1.0006";
        else if (hasDbc) socPatch = "1.0005";
        else if (hasDbb) socPatch = "1.0004";
        else if (hasDba) socPatch = "1.0003";
        else if (hasDb0 && meta.dbCount >= 6) socPatch = "1.0000";

        if (foundName.isEmpty() && hasBaseConfigsDb) {
            foundName = "OGSR Mod / OGSR-GA";
            if (foundSource.isEmpty()) foundSource = "архивы OGSR";
        }
        if (foundVer.isEmpty() && !socPatch.isEmpty()) {
            foundVer = socPatch;
            if (foundSource.isEmpty()) foundSource = "архивы .db";
        }

        // 7. Folder-name parsing fallback
        String cleanFolder = cleanFolderTitle(folderName);
        String[] folderSplit = splitNameAndVersion(cleanFolder);
        boolean genericFolder = isGenericFolderName(folderName);

        if (foundName.isEmpty()) {
            if (!genericFolder && !folderSplit[0].isEmpty()) {
                foundName = folderSplit[0];
                if (foundSource.isEmpty()) foundSource = "имя папки";
            } else if (!socPatch.isEmpty()) {
                foundName = meta.hasGamedataConfig
                        ? "S.T.A.L.K.E.R.: Тень Чернобыля (мод)"
                        : "S.T.A.L.K.E.R.: Тень Чернобыля";
                if (foundSource.isEmpty()) foundSource = "архивы SoC";
            } else if (meta.sqCount > 0) {
                foundName = "S.T.A.L.K.E.R. OGSR";
                if (foundSource.isEmpty()) foundSource = "архивы .sq";
            } else {
                foundName = !folderSplit[0].isEmpty() ? folderSplit[0] : folderName;
                if (foundSource.isEmpty()) foundSource = "имя папки";
            }
        }

        if (foundVer.isEmpty() && !folderSplit[1].isEmpty()) {
            foundVer = folderSplit[1];
            if (foundSource.isEmpty()) foundSource = "имя папки";
        }
        if (foundVer.isEmpty() && !meta.buildDate.isEmpty() && meta.isPlayable()) {
            foundVer = meta.buildDate;
            if (foundSource.isEmpty()) foundSource = "дата архива";
        }

        meta.name = foundName.trim();
        meta.version = foundVer.trim();
        meta.source = foundSource;
        return meta;
    }

    /**
     * Scans phone storage (up to 2 levels deep) for folders containing S.T.A.L.K.E.R. / OGSR files.
     */
    public static List<File> scanForGameFolders(File storageRoot) {
        List<File> results = new ArrayList<>();
        if (storageRoot == null || !storageRoot.isDirectory()) return results;
        Set<String> seen = new HashSet<>();
        scanRecursive(storageRoot, 0, 2, results, seen);
        Collections.sort(results, Comparator.comparing(File::getAbsolutePath, String.CASE_INSENSITIVE_ORDER));
        return results;
    }

    private static void scanRecursive(File dir, int depth, int maxDepth, List<File> out, Set<String> seen) {
        if (dir == null || !dir.isDirectory()) return;
        File[] children = dir.listFiles();
        if (children == null) return;

        for (File child : children) {
            if (!child.isDirectory()) continue;
            String name = child.getName();
            if (name.startsWith(".")) continue;
            if (SCAN_SKIP_DIRS.contains(name.toLowerCase(Locale.US))) continue;
            if (isCopOrCsGameRoot(child)) continue;

            if (looksLikeGameFolder(child)) {
                String key = canonicalOrAbs(child);
                if (seen.add(key)) {
                    out.add(child);
                }
                // Check one level inside container dirs like /sdcard/OGSR_Mods/ModA
                if (depth < maxDepth) {
                    scanRecursive(child, depth + 1, maxDepth, out, seen);
                }
            } else if (depth < maxDepth) {
                scanRecursive(child, depth + 1, maxDepth, out, seen);
            }
        }
    }

    /**
     * Returns true if a directory looks like a Call of Pripyat / Clear Sky / CoC
     * installation (subdirectories resources/ + levels/ + mp/ without SoC gamedata.db*).
     */
    public static boolean isCopOrCsGameRoot(File dir) {
        if (dir == null || !dir.isDirectory()) return false;
        boolean hasRes = new File(dir, "resources").isDirectory();
        boolean hasLev = new File(dir, "levels").isDirectory();
        boolean hasMp = new File(dir, "mp").isDirectory();
        boolean hasPatches = new File(dir, "patches").isDirectory();
        if ((hasRes && hasLev) || (hasRes && hasMp) || (hasLev && hasPatches)) {
            // Only treat as CoP/CS if it doesn't contain SoC gamedata.db*/sq* archives in root
            File[] files = dir.listFiles();
            if (files != null) {
                for (File f : files) {
                    if (!f.isFile()) continue;
                    String n = f.getName().toLowerCase(Locale.US);
                    if (isSoCDbArchiveName(n) || isSoCSqArchiveName(n)) return false;
                }
            }
            return true;
        }
        return false;
    }

    public static boolean isSoCDbArchiveName(String lowerName) {
        if (lowerName == null || lowerName.endsWith(".tmp")) return false;
        // Standard SoC / OGSR archives: gamedata.db0..db9, gamedata.dba..dbd, gamedata.db_base_configs, etc.
        return lowerName.startsWith("gamedata.db");
    }

    public static boolean isSoCSqArchiveName(String lowerName) {
        if (lowerName == null || lowerName.endsWith(".tmp")) return false;
        return lowerName.startsWith("gamedata.sq") || lowerName.endsWith(".sqfs")
                || lowerName.contains(".sq_");
    }

    public static boolean isXrayServiceSubfolder(File dir) {
        if (dir == null) return false;
        String lower = dir.getName().toLowerCase(Locale.US);
        if (!XRAY_SUBFOLDER_NAMES.contains(lower)) return false;
        File parent = dir.getParentFile();
        return parent != null && (isCopOrCsGameRoot(parent) || new File(parent, "fsgame.ltx").isFile());
    }

    public static boolean looksLikeGameFolder(File dir) {
        if (dir == null || !dir.isDirectory()) return false;
        String lowerDirName = dir.getName().toLowerCase(Locale.US);
        if (XRAY_SUBFOLDER_NAMES.contains(lowerDirName)) return false;
        if (isCopOrCsGameRoot(dir)) return false;
        if (new File(dir, "gamedata/config/system.ltx").isFile()) return true;
        File[] files = dir.listFiles();
        if (files == null) return false;
        for (File f : files) {
            if (!f.isFile()) continue;
            String n = f.getName().toLowerCase(Locale.US);
            if (isSoCDbArchiveName(n) || isSoCSqArchiveName(n)) return true;
        }
        return false;
    }

    private static String canonicalOrAbs(File f) {
        try {
            return f.getCanonicalPath();
        } catch (Exception e) {
            return f.getAbsolutePath();
        }
    }

    private static String[] parseLtxModMeta(File f) {
        String text = readTextAuto(f, 128 * 1024);
        if (text.isEmpty()) return null;

        String section = "";
        String modName = "";
        String modVer = "";
        String[] lines = text.split("\\r?\\n");
        for (String rawLine : lines) {
            String line = stripLtxComment(rawLine).trim();
            if (line.isEmpty()) continue;
            if (line.startsWith("[")) {
                int close = line.indexOf(']');
                if (close > 1) {
                    section = line.substring(1, close).trim().toLowerCase(Locale.US);
                }
                continue;
            }
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String key = line.substring(0, eq).trim().toLowerCase(Locale.US);
            String val = cleanDisplay(line.substring(eq + 1));
            if (val.isEmpty()) continue;

            if (section.equals("mod_ver") || section.equals("version") || section.equals("mod_info")) {
                if (key.equals("mod_ver") || key.equals("version") || key.equals("ver") || key.equals("game_ver")) {
                    if (modVer.isEmpty()) modVer = val;
                } else if (key.equals("mod_name") || key.equals("name") || key.equals("title") || key.equals("game_name")) {
                    if (modName.isEmpty()) modName = val;
                }
            } else if (key.equals("mod_ver") || key.equals("mod_version")) {
                if (modVer.isEmpty()) modVer = val;
            } else if (key.equals("mod_name") || key.equals("mod_title")) {
                if (modName.isEmpty()) modName = val;
            }
        }

        if (modName.isEmpty() && modVer.isEmpty()) return null;
        if (modName.isEmpty()) {
            String[] sp = splitNameAndVersion(modVer);
            if (!sp[0].isEmpty() && !sp[1].isEmpty()) {
                return sp;
            }
            return new String[] { "", modVer };
        }
        return new String[] { modName, modVer };
    }

    private static String[] parseXmlModMeta(File f) {
        String text = readTextAuto(f, 128 * 1024);
        if (text.isEmpty()) return null;

        String foundName = "";
        String foundVer = "";
        Matcher m = XML_STRING_PATTERN.matcher(text);
        while (m.find()) {
            String id = m.group(1).trim().toLowerCase(Locale.US);
            String val = cleanDisplay(m.group(2).replaceAll("\\s+", " "));
            if (val.isEmpty() || val.length() > 90) continue;
            if (id.equals("ui_mm_mod_ver") || id.equals("st_mod_ver") || id.equals("ui_st_mod_ver")
                    || id.equals("st_game_ver") || id.equals("ui_mm_version") || id.equals("ver_mod")) {
                if (foundVer.isEmpty()) foundVer = val;
            } else if (id.equals("ui_mm_mod_name") || id.equals("st_mod_name") || id.equals("ui_st_mod_name")) {
                if (foundName.isEmpty()) foundName = val;
            }
        }
        if (foundName.isEmpty() && foundVer.isEmpty()) return null;
        if (foundName.isEmpty()) {
            String[] sp = splitNameAndVersion(foundVer);
            if (!sp[0].isEmpty() && !sp[1].isEmpty()) return sp;
            return new String[] { "", foundVer };
        }
        return new String[] { foundName, foundVer };
    }

    private static String[] parseLuaModMeta(File f) {
        String text = readTextAuto(f, 96 * 1024);
        if (text.isEmpty()) return null;

        Matcher m1 = LUA_MODVER_ASSIGN.matcher(text);
        if (m1.find()) {
            String raw = cleanDisplay(m1.group(1));
            if (isUsefulMetaValue(raw)) {
                String[] sp = splitNameAndVersion(raw);
                return !sp[0].isEmpty() ? sp : new String[] { "", raw };
            }
        }
        Matcher m2 = LUA_SETTEXT_PATTERN.matcher(text);
        if (m2.find()) {
            String raw = cleanDisplay(m2.group(1));
            if (isUsefulMetaValue(raw)) {
                String[] sp = splitNameAndVersion(raw);
                return !sp[0].isEmpty() ? sp : new String[] { "", raw };
            }
        }
        return null;
    }

    private static String[] parseJsonManifest(File f) {
        try {
            JSONObject jo = new JSONObject(readTextAuto(f, 65536));
            String name = firstNonEmpty(jo, "mod_name", "name", "title", "game", "project");
            String ver = firstNonEmpty(jo, "mod_ver", "version", "ver", "build", "tag", "release");
            if (name.isEmpty() && ver.isEmpty()) return null;
            return new String[] { cleanDisplay(name), cleanDisplay(ver) };
        } catch (Exception e) {
            return null;
        }
    }

    private static String[] parseTextModInfo(File f, boolean isVersionFile) {
        String text = readTextAuto(f, 8192);
        if (text.isEmpty()) return null;
        String[] lines = text.split("\\r?\\n");
        int checked = 0;
        for (String raw : lines) {
            String line = cleanDisplay(raw.replaceAll("^[#*=>\\-\\s]+", ""));
            if (line.isEmpty() || line.length() > 90) continue;
            checked++;
            if (isVersionFile) {
                String[] sp = splitNameAndVersion(line);
                if (!sp[0].isEmpty() || !sp[1].isEmpty()) {
                    return !sp[0].isEmpty() ? sp : new String[] { "", line };
                }
                return new String[] { "", line };
            }
            // Readme / changelog header: look for line containing version token or known mod keyword
            String lower = line.toLowerCase(Locale.US);
            boolean hasModHint = lower.contains("stalker") || lower.contains("s.t.a.l.k.e.r")
                    || lower.contains("сталкер") || lower.contains("ogsr") || lower.contains("mod")
                    || lower.contains("мод") || !matchKnownModSignature(lower).isEmpty();
            Matcher vm = VERSION_TOKEN_PATTERN.matcher(line);
            if (hasModHint && vm.find()) {
                return splitNameAndVersion(line);
            }
            if (checked >= 10) break;
        }
        return null;
    }

    private static String firstNonEmpty(JSONObject jo, String... keys) {
        for (String k : keys) {
            String v = jo.optString(k, "").trim();
            if (!v.isEmpty()) return v;
        }
        return "";
    }

    private static String matchKnownModSignature(String lowerText) {
        if (lowerText == null || lowerText.isEmpty()) return "";
        for (Map.Entry<String, String> e : KNOWN_MOD_SIGNATURES.entrySet()) {
            if (lowerText.contains(e.getKey())) {
                return e.getValue();
            }
        }
        return "";
    }

    private static boolean isGenericFolderName(String folderName) {
        String l = folderName.trim().toLowerCase(Locale.US);
        return l.equals("ogsr") || l.equals("files") || l.equals("stalker")
                || l.equals("s.t.a.l.k.e.r.") || l.equals("game") || l.equals("games")
                || l.equals("soc") || l.equals("shoc");
    }

    private static String cleanFolderTitle(String raw) {
        if (raw == null) return "";
        return raw.replace('_', ' ').replaceAll("\\s+", " ").trim();
    }

    /**
     * Splits a combined title+version string such as "OGSR: Gunslinger Addon v2.1.412"
     * into [name, version].
     */
    public static String[] splitNameAndVersion(String raw) {
        if (raw == null) return new String[] { "", "" };
        String s = cleanDisplay(raw);
        if (s.isEmpty()) return new String[] { "", "" };

        Matcher m = VERSION_TOKEN_PATTERN.matcher(s);
        if (m.find()) {
            String token = m.group(0).trim();
            String before = s.substring(0, m.start()).replaceAll("[\\s\\-–—:(,|\\[]+$", "").trim();
            String after = s.substring(m.end()).replaceAll("^[\\s\\-–—:),|\\]]+", "").trim();
            String name = before;
            if (name.isEmpty() && !after.isEmpty() && after.length() <= 48) {
                name = after;
            }
            // Strip leading "ver." / "version" clutter but keep clean version like "v2.1.412" or "1.0006"
            String ver = token.replaceAll("(?i)^(?:version|ver\\.?|patch|release|rel)\\s*", "v");
            ver = ver.replaceAll("\\s+", " ").trim();
            return new String[] { name, ver };
        }
        return new String[] { s, "" };
    }

    private static boolean isUsefulMetaValue(String s) {
        if (s == null) return false;
        String trimmed = s.trim();
        if (trimmed.length() < 3) return false;
        String l = trimmed.toLowerCase(Locale.US);
        if (IGNORED_META_STRINGS.contains(l)) return false;
        // Reject label prefixes like "ver. " or "v." or "version:" with no actual title/number
        String stripped = l.replaceAll("[^a-zа-яё0-9]", "");
        if (stripped.length() < 3 || IGNORED_META_STRINGS.contains(stripped)) return false;
        if (l.startsWith("ui_") || l.startsWith("st_") || l.contains("%s") || l.contains("%d")) return false;
        return true;
    }

    private static String stripLtxComment(String line) {
        boolean inQuotes = false;
        for (int i = 0; i < line.length(); i++) {
            char c = line.charAt(i);
            if (c == '"') inQuotes = !inQuotes;
            else if (!inQuotes && (c == ';' || (c == '/' && i + 1 < line.length() && line.charAt(i + 1) == '/'))) {
                return line.substring(0, i);
            }
        }
        return line;
    }

    private static String cleanDisplay(String s) {
        if (s == null) return "";
        String t = s.trim();
        while (t.length() >= 2 && ((t.startsWith("\"") && t.endsWith("\"")) || (t.startsWith("'") && t.endsWith("'")))) {
            t = t.substring(1, t.length() - 1).trim();
        }
        // Strip X-Ray color tags like %c[255,200,200,200] or %c[default]
        t = t.replaceAll("%c\\[[^\\]]*\\]", "");
        t = t.replace("\\n", " ").replaceAll("\\s+", " ").trim();
        return t;
    }

    private static String formatDate(long epochMs) {
        if (epochMs <= 0L) return "";
        return new SimpleDateFormat("dd.MM.yyyy", Locale.US).format(new Date(epochMs));
    }

    /**
     * Reads up to maxBytes from a text file, automatically choosing UTF-8 vs Windows-1251
     * so Cyrillic strings in classic S.T.A.L.K.E.R. configs render properly.
     */
    private static String readTextAuto(File f, int maxBytes) {
        try (BufferedInputStream in = new BufferedInputStream(new FileInputStream(f))) {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            int total = 0;
            int n;
            while (total < maxBytes && (n = in.read(buf, 0, Math.min(buf.length, maxBytes - total))) > 0) {
                bos.write(buf, 0, n);
                total += n;
            }
            byte[] data = bos.toByteArray();
            if (data.length == 0) return "";
            // UTF-8 BOM
            if (data.length >= 3 && (data[0] & 0xFF) == 0xEF && (data[1] & 0xFF) == 0xBB && (data[2] & 0xFF) == 0xBF) {
                return new String(data, 3, data.length - 3, StandardCharsets.UTF_8);
            }
            if (isValidUtf8(data)) {
                return new String(data, StandardCharsets.UTF_8);
            }
            return new String(data, CP1251);
        } catch (Exception e) {
            return "";
        }
    }

    private static boolean isValidUtf8(byte[] bytes) {
        int i = 0;
        boolean hasNonAscii = false;
        while (i < bytes.length) {
            int b0 = bytes[i] & 0xFF;
            if (b0 < 0x80) {
                i++;
            } else if ((b0 & 0xE0) == 0xC0) {
                if (i + 1 >= bytes.length || (bytes[i + 1] & 0xC0) != 0x80) return false;
                if (b0 < 0xC2) return false; // overlong
                hasNonAscii = true;
                i += 2;
            } else if ((b0 & 0xF0) == 0xE0) {
                if (i + 2 >= bytes.length || (bytes[i + 1] & 0xC0) != 0x80 || (bytes[i + 2] & 0xC0) != 0x80) return false;
                hasNonAscii = true;
                i += 3;
            } else if ((b0 & 0xF8) == 0xF0) {
                if (i + 3 >= bytes.length || (bytes[i + 1] & 0xC0) != 0x80
                        || (bytes[i + 2] & 0xC0) != 0x80 || (bytes[i + 3] & 0xC0) != 0x80) return false;
                hasNonAscii = true;
                i += 4;
            } else {
                return false;
            }
        }
        return !hasNonAscii || true;
    }
}
