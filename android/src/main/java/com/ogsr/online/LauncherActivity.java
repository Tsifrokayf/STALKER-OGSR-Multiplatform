package com.ogsr.online;

import android.Manifest;
import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.ProgressDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.text.InputType;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import com.ogsr.online.GameProfileManager.GameProfile;
import com.ogsr.online.ModMetadataDetector.ModMeta;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import org.json.JSONArray;
import org.json.JSONObject;

/**
 * S.T.A.L.K.E.R. OGSR Native Android Launcher.
 * Multi-build / mod folder manager with automatic title & version detection,
 * ZIP/mod import, Vulkan presets, touch controls, and engine diagnostics.
 */
public class LauncherActivity extends Activity {

    private static final String PREFS = "ogsr_launcher_prefs";
    private static final int REQ_IMPORT_ZIP = 2001;
    private static final int REQ_MANAGE_STORAGE = 2002;
    private static final int REQ_LEGACY_STORAGE = 2003;
    private static final int REQ_PICK_FOLDER = 2004;

    private static final String[] PRESET_LABELS = {
        "Switch / Mobile (60–120 FPS, рекомендуется)",
        "Minimum (минимальная нагрузка)",
        "Low (низкие)",
        "Default (средние)",
        "High (высокие, флагманы)"
    };
    private static final String[] PRESET_FILES = {
        "rspec_vk_switch.ltx",
        "rspec_vk_minimum.ltx",
        "rspec_vk_low.ltx",
        "rspec_vk_default.ltx",
        "rspec_vk_high.ltx"
    };

    private static final String[] SCALE_VALUES = { "0.5", "0.58", "0.67", "0.75", "0.85", "1.0" };
    private static final String[] SCALE_TIERS  = { "Ультра произв.", "Производ.", "Баланс", "Качество", "Ультра качество", "Натив" };

    private static final String[] FPS_LABELS = { "60 FPS", "120 FPS", "144 FPS", "240 FPS", "Без лимита" };
    private static final String[] FPS_VALUES = { "fpslock60", "fpslock120", "fpslock144", "fpslock240", "nofpslock" };

    private static final String[] UPSCALER_LABELS = {
        "Выкл (Bilinear)",
        "Qualcomm SGSR v2 (Temporal)",
        "AMD FSR 2.2/3 (Temporal)",
        "NVIDIA NIS (Image Scaling)",
        "Magpie FSRCNNX (6-pass CNN)",
        "Magpie CuNNy2 VeryFast (CNN)",
        "Magpie Jinc2 (EWA AR)",
        "OptiScaler Output Scaling",
        "AI Tensor SR (CoopMat/CNN)",
        "Qualcomm HW SR (Adreno)",
        "Qualcomm SGSR v1",
        "AMD FSR 1.0",
        "AMD CAS"
    };
    private static final String[] UPSCALER_VALUES = {
        "0", "6", "7", "8", "9", "10", "11", "12", "1", "2", "3", "4", "5"
    };

    private static final String[] UPSCALER_QUAL_LABELS = {
        "Быстрый (Fast)", "Баланс (Balanced)", "Высокий (High)", "Ультра (Ultra)"
    };
    private static final String[] UPSCALER_QUAL_VALUES = { "0", "1", "2", "3" };

    private static final String[] FRAMEGEN_LABELS = {
        "Выкл",
        "2x AMD FSR 3 MV (Игровые вектора)",
        "2x Qualcomm HW OF (Adreno HW)",
        "2x Fast Gradient (GPU)",
        "2x Optical Flow (GPU)"
    };
    private static final String[] FRAMEGEN_VALUES = { "0", "4", "3", "1", "2" };

    private static final String GITHUB_RELEASES_API =
        "https://api.github.com/repos/Tsifrokayf/STALKER-OGSR-Multiplatform/releases/latest";

    private static final String[] TOUCH_LABELS = {
        "RmlUi встроенный (плавающий стик + колесо оружия)",
        "Классический оверлей (настраиваемые кнопки)",
        "Выкл (только геймпад / клавиатура)"
    };
    private static final String[] TOUCH_VALUES = { "rml", "classic", "off" };

    private SharedPreferences mPrefs;
    private GameProfileManager mProfiles;
    private final Map<String, ModMeta> mMetaCache = new HashMap<>();

    private TextView mTvStatus;
    private TextView mTvHardware;
    private TextView mTvActiveHeader;
    private TextView mTvPath;
    private TextView mTvProfilesTitle;
    private LinearLayout mProfilesContainer;
    private Button mBtnPlay;
    private Button mBtnPerm;
    private Spinner mSpPreset;
    private Spinner mSpScale;
    private Spinner mSpFps;
    private Spinner mSpUpscaler;
    private Spinner mSpUpscalerQual;
    private Spinner mSpFrameGen;
    private Spinner mSpTouch;
    private CheckBox mCbOverrideGfx;
    private CheckBox mCbAudio;
    private CheckBox mCbNoIntro;
    private CheckBox mCbVkValidation;
    private EditText mEtExtraArgs;

    // Pending context for folder picker / zip import dialogs
    private File mPendingImportTargetDir;
    private String mPendingEditProfileId; // null = adding new profile
    private EditText mDialogPathInput;
    private TextView mDialogDetectPreview;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        mPrefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        mProfiles = new GameProfileManager(this, mPrefs);
        buildUi();
        refreshAll(true);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshAll(true);
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable cardBg(int fillColor, int strokeColor, int radiusDp) {
        return cardBg(fillColor, strokeColor, radiusDp, 1);
    }

    private GradientDrawable cardBg(int fillColor, int strokeColor, int radiusDp, int strokeDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fillColor);
        d.setCornerRadius(dp(radiusDp));
        d.setStroke(dp(strokeDp), strokeColor);
        return d;
    }

    private String[] buildScaleLabels() {
        int dispW = 0, dispH = 0;
        if (Build.VERSION.SDK_INT >= 30) {
            android.graphics.Rect b = getWindowManager().getMaximumWindowMetrics().getBounds();
            dispW = Math.max(b.width(), b.height());
            dispH = Math.min(b.width(), b.height());
        } else {
            android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
            getWindowManager().getDefaultDisplay().getRealMetrics(dm);
            dispW = Math.max(dm.widthPixels, dm.heightPixels);
            dispH = Math.min(dm.widthPixels, dm.heightPixels);
        }
        String[] labels = new String[SCALE_VALUES.length];
        for (int i = 0; i < SCALE_VALUES.length; ++i) {
            float s = Float.parseFloat(SCALE_VALUES[i]);
            int pct = Math.round(s * 100f);
            if (dispW > 0 && dispH > 0) {
                int rw = (s >= 0.999f) ? dispW : (Math.max(64, Math.round(dispW * s)) & ~1);
                int rh = (s >= 0.999f) ? dispH : (Math.max(64, Math.round(dispH * s)) & ~1);
                labels[i] = String.format(Locale.US, "%dx%d — %s (%d%%)", rw, rh, SCALE_TIERS[i], pct);
            } else {
                labels[i] = String.format(Locale.US, "%s (%d%%)", SCALE_TIERS[i], pct);
            }
        }
        return labels;
    }

    private void buildUi() {
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.rgb(14, 16, 13));
        scroll.setFillViewport(true);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(18), dp(24), dp(18), dp(28));
        scroll.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // Header with radiation logo
        LinearLayout headerRow = new LinearLayout(this);
        headerRow.setOrientation(LinearLayout.HORIZONTAL);
        headerRow.setGravity(Gravity.CENTER_VERTICAL);
        headerRow.setPadding(0, 0, 0, dp(12));

        ImageView logoView = new ImageView(this);
        logoView.setImageResource(R.drawable.ogsr_logo);
        logoView.setScaleType(ImageView.ScaleType.FIT_CENTER);
        LinearLayout.LayoutParams logoLp = new LinearLayout.LayoutParams(dp(44), dp(44));
        logoLp.setMargins(0, 0, dp(12), 0);
        headerRow.addView(logoView, logoLp);

        LinearLayout headerText = new LinearLayout(this);
        headerText.setOrientation(LinearLayout.VERTICAL);

        TextView title = new TextView(this);
        title.setText("S.T.A.L.K.E.R. OGSR");
        title.setTextSize(24f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setTextColor(Color.rgb(236, 198, 114));
        headerText.addView(title);

        TextView sub = new TextView(this);
        sub.setText("Нативный Android ARM64 порт · Vulkan 1.3 · by Tsifrokayf");
        sub.setTextSize(12.5f);
        sub.setTextColor(Color.rgb(166, 156, 130));
        sub.setPadding(0, dp(2), 0, 0);
        headerText.addView(sub);

        headerRow.addView(headerText);
        root.addView(headerRow);

        // Status Card (Active Build + Device Info)
        LinearLayout statusCard = makeCard(root);
        mTvHardware = makeLabel(statusCard, "", 12.5f, Color.rgb(172, 165, 142));
        mTvActiveHeader = makeLabel(statusCard, "", 15.5f, Color.rgb(242, 207, 124));
        mTvActiveHeader.setTypeface(Typeface.DEFAULT_BOLD);
        mTvPath = makeLabel(statusCard, "", 11.5f, Color.rgb(148, 142, 120));
        mTvPath.setPadding(0, dp(2), 0, dp(4));
        mTvStatus = makeLabel(statusCard, "", 13.5f, Color.rgb(232, 220, 190));
        mTvStatus.setTypeface(Typeface.DEFAULT_BOLD);
        mBtnPerm = makeButton(statusCard, "Выдать доступ ко всем файлам (/sdcard/...)", Color.rgb(152, 92, 34), Color.rgb(248, 240, 222));
        mBtnPerm.setOnClickListener(v -> requestExternalStoragePermissionIfNeeded());
        mBtnPerm.setVisibility(View.GONE);

        // Primary Launch button
        mBtnPlay = makeButton(root, "ЗАПУСТИТЬ OGSR", Color.rgb(198, 144, 44), Color.rgb(18, 16, 12));
        mBtnPlay.setTextSize(16.5f);
        mBtnPlay.setPadding(dp(16), dp(14), dp(16), dp(14));
        mBtnPlay.setOnClickListener(v -> launchGame(false));

        // Builds & Mods Manager Card
        LinearLayout profilesCard = makeCard(root);
        mTvProfilesTitle = makeSectionTitle(profilesCard, "Сборки и моды");

        // Top action bar: Add folder / Auto-scan / Refresh metadata
        LinearLayout topActions = new LinearLayout(this);
        topActions.setOrientation(LinearLayout.HORIZONTAL);
        profilesCard.addView(topActions);

        Button btnAdd = makeSmallButton(topActions, "+ Добавить папку", Color.rgb(58, 72, 46), Color.rgb(240, 232, 206), 1.25f, 0, dp(4));
        btnAdd.setOnClickListener(v -> openAddProfileDialog(null));

        Button btnScan = makeSmallButton(topActions, "Автопоиск", Color.rgb(42, 50, 40), Color.rgb(228, 218, 192), 1.0f, dp(4), dp(4));
        btnScan.setOnClickListener(v -> scanStorageForBuilds());

        Button btnRefresh = makeSmallButton(topActions, "Обновить", Color.rgb(42, 48, 38), Color.rgb(220, 212, 186), 0.85f, dp(4), 0);
        btnRefresh.setOnClickListener(v -> {
            refreshAll(true);
            Toast.makeText(this, "Названия и версии сборок обновлены", Toast.LENGTH_SHORT).show();
        });

        // Dynamic list of profile cards
        mProfilesContainer = new LinearLayout(this);
        mProfilesContainer.setOrientation(LinearLayout.VERTICAL);
        mProfilesContainer.setPadding(0, dp(8), 0, dp(2));
        profilesCard.addView(mProfilesContainer);

        // Quick actions for currently active folder
        LinearLayout dataBtns = new LinearLayout(this);
        dataBtns.setOrientation(LinearLayout.HORIZONTAL);
        dataBtns.setPadding(0, dp(8), 0, 0);
        profilesCard.addView(dataBtns);

        Button btnImport = makeSmallButton(dataBtns, "Импорт ZIP / Мод", Color.rgb(42, 48, 38), Color.rgb(228, 218, 192), 1f, 0, dp(5));
        btnImport.setOnClickListener(v -> pickZipToImport(getActiveGameDir()));

        Button btnExtractOverlay = makeSmallButton(dataBtns, "Обновить шейдеры/UI", Color.rgb(42, 48, 38), Color.rgb(228, 218, 192), 1f, dp(5), 0);
        btnExtractOverlay.setOnClickListener(v -> extractOverlayNow(getActiveGameDir()));

        // Graphics Card
        LinearLayout gfxCard = makeCard(root);
        makeSectionTitle(gfxCard, "Графика и производительность");

        makeLabel(gfxCard, "Пресет Vulkan (для новых папок):", 13f, Color.rgb(186, 178, 152));
        mSpPreset = makeSpinner(gfxCard, PRESET_LABELS, mPrefs.getInt("preset_idx", 0));

        makeLabel(gfxCard, "Разрешение рендера:", 13f, Color.rgb(186, 178, 152));
        int savedScaleIdx = Math.min(Math.max(mPrefs.getInt("scale_idx", 3), 0), SCALE_VALUES.length - 1);
        mSpScale = makeSpinner(gfxCard, buildScaleLabels(), savedScaleIdx);

        makeLabel(gfxCard, "Ограничение FPS:", 13f, Color.rgb(186, 178, 152));
        mSpFps = makeSpinner(gfxCard, FPS_LABELS, mPrefs.getInt("fps_idx", 1));

        makeLabel(gfxCard, "Апскейлер:", 13f, Color.rgb(186, 178, 152));
        int savedUpIdx = Math.min(Math.max(mPrefs.getInt("upscaler_idx", 1), 0), UPSCALER_VALUES.length - 1);
        mSpUpscaler = makeSpinner(gfxCard, UPSCALER_LABELS, savedUpIdx);

        makeLabel(gfxCard, "Качество апскейлера:", 13f, Color.rgb(186, 178, 152));
        int savedUpQIdx = Math.min(Math.max(mPrefs.getInt("upscaler_qual_idx", 2), 0), UPSCALER_QUAL_VALUES.length - 1);
        mSpUpscalerQual = makeSpinner(gfxCard, UPSCALER_QUAL_LABELS, savedUpQIdx);

        makeLabel(gfxCard, "Генерация кадров 2x:", 13f, Color.rgb(186, 178, 152));
        int savedFgIdx = Math.min(Math.max(mPrefs.getInt("framegen_idx", 0), 0), FRAMEGEN_VALUES.length - 1);
        mSpFrameGen = makeSpinner(gfxCard, FRAMEGEN_LABELS, savedFgIdx);

        mCbOverrideGfx = makeCheckBox(gfxCard,
                "Перезаписывать графику в user.ltx при запуске (выкл = хранить Авто-60 и настройки из игры)",
                mPrefs.getBoolean("override_gfx", false));

        // Controls & Audio Card
        LinearLayout ctlCard = makeCard(root);
        makeSectionTitle(ctlCard, "Управление и звук");

        makeLabel(ctlCard, "Режим сенсорного управления:", 13f, Color.rgb(186, 178, 152));
        mSpTouch = makeSpinner(ctlCard, TOUCH_LABELS, mPrefs.getInt("touch_idx", 0));

        Button btnEditor = makeButton(ctlCard, "Редактор классических кнопок", Color.rgb(42, 48, 38), Color.rgb(228, 218, 192));
        btnEditor.setOnClickListener(v -> startActivity(new Intent(this, ControlLayoutEditorActivity.class)));

        mCbAudio = makeCheckBox(ctlCard, "Включить звук (OpenAL Soft / Oboe AAudio + OpenSL)", mPrefs.getBoolean("audio_on", true));
        mCbNoIntro = makeCheckBox(ctlCard, "Пропускать вступительные ролики (-nointro)", mPrefs.getBoolean("nointro", true));
        mCbVkValidation = makeCheckBox(ctlCard, "Vulkan validation (-vk_validation, только для отладки)", mPrefs.getBoolean("vk_val", false));

        // Advanced & Logs Card
        LinearLayout advCard = makeCard(root);
        makeSectionTitle(advCard, "Аргументы и диагностика");

        makeLabel(advCard, "Дополнительные аргументы активной сборки:", 13f, Color.rgb(186, 178, 152));
        mEtExtraArgs = new EditText(this);
        mEtExtraArgs.setText(mProfiles.getActiveProfile().extraArgs);
        mEtExtraArgs.setHint("-nointro -dbg ...");
        mEtExtraArgs.setHintTextColor(Color.rgb(110, 106, 92));
        mEtExtraArgs.setTextColor(Color.rgb(234, 224, 198));
        mEtExtraArgs.setBackground(cardBg(Color.rgb(22, 24, 20), Color.rgb(110, 102, 78), 6));
        mEtExtraArgs.setPadding(dp(12), dp(10), dp(12), dp(10));
        mEtExtraArgs.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        advCard.addView(mEtExtraArgs);

        Button btnLog = makeButton(advCard, "Открыть лог активной сборки (stderr / xray.log)", Color.rgb(38, 42, 34), Color.rgb(224, 214, 188));
        btnLog.setOnClickListener(v -> showEngineLogDialog(getActiveGameDir(), mProfiles.getActiveProfile().getDisplayName()));

        LinearLayout utilRow = new LinearLayout(this);
        utilRow.setOrientation(LinearLayout.HORIZONTAL);
        utilRow.setPadding(0, dp(10), 0, 0);
        advCard.addView(utilRow);

        Button btnBackup = makeSmallButton(utilRow, "Бэкап сейвов", Color.rgb(44, 54, 40), Color.rgb(228, 222, 196), 1f, 0, dp(4));
        btnBackup.setOnClickListener(v -> backupSavesAndConfig(getActiveGameDir(), mProfiles.getActiveProfile().getDisplayName()));

        Button btnClearCache = makeSmallButton(utilRow, "Сброс кэша", Color.rgb(66, 44, 34), Color.rgb(240, 216, 196), 1f, dp(4), dp(4));
        btnClearCache.setOnClickListener(v -> clearShaderCache(getActiveGameDir()));

        Button btnCheckUpd = makeSmallButton(utilRow, "Обновления", Color.rgb(40, 56, 68), Color.rgb(214, 232, 246), 1f, dp(4), 0);
        btnCheckUpd.setOnClickListener(v -> checkGithubUpdates());

        // Author & Co-Authors Credits Card
        LinearLayout creditsCard = makeCard(root);
        makeSectionTitle(creditsCard, "Автор и благодарности");

        TextView tvAuthor = makeLabel(creditsCard, "Автор Android-порта: Tsifrokayf", 14.5f, Color.rgb(242, 207, 124));
        tvAuthor.setTypeface(Typeface.DEFAULT_BOLD);

        makeLabel(creditsCard,
                "Особая благодарность соавторам и базовым проектам:\n" +
                "• babasha — движок OGSR-2 и рендер Vulkan 1.3\n" +
                "• lesad710 — наработки Android-порта и управления (openxray-android, stalker-mobile-reverse)\n" +
                "• OGSR Engine Team — движок OGSR",
                13f, Color.rgb(218, 210, 186));

        makeLabel(creditsCard,
                "Использованные открытые технологии: OptiScaler, Magpie (Blinue / FSRCNNX / CuNNy2 / Jinc2 / AdaptiveSharpen), AMD FidelityFX, Qualcomm SGSR, NVIDIA NIS, SDL2, RmlUi, OpenAL Soft, Dear ImGui.",
                11.5f, Color.rgb(154, 146, 124));

        setContentView(scroll);
    }

    private LinearLayout makeCard(LinearLayout parent) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(cardBg(Color.rgb(22, 25, 20), Color.rgb(92, 84, 64), 8));
        card.setPadding(dp(14), dp(12), dp(14), dp(14));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, dp(10), 0, 0);
        parent.addView(card, lp);
        return card;
    }

    private TextView makeSectionTitle(LinearLayout parent, String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(16f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setTextColor(Color.rgb(232, 194, 106));
        tv.setPadding(0, 0, 0, dp(8));
        parent.addView(tv);
        return tv;
    }

    private TextView makeLabel(LinearLayout parent, String text, float sp, int color) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(sp);
        tv.setTextColor(color);
        tv.setPadding(0, dp(4), 0, dp(2));
        parent.addView(tv);
        return tv;
    }

    private Spinner makeSpinner(LinearLayout parent, String[] items, int selected) {
        Spinner sp = new Spinner(this);
        ArrayAdapter<String> ad = new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, items);
        sp.setAdapter(ad);
        if (selected >= 0 && selected < items.length) sp.setSelection(selected);
        sp.setBackground(cardBg(Color.rgb(30, 34, 27), Color.rgb(112, 102, 76), 6));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, dp(2), 0, dp(6));
        parent.addView(sp, lp);
        return sp;
    }

    private CheckBox makeCheckBox(LinearLayout parent, String text, boolean checked) {
        CheckBox cb = new CheckBox(this);
        cb.setText(text);
        cb.setChecked(checked);
        cb.setTextColor(Color.rgb(220, 210, 184));
        cb.setTextSize(14f);
        cb.setPadding(dp(4), dp(6), 0, dp(6));
        parent.addView(cb);
        return cb;
    }

    private Button makeButton(LinearLayout parent, String text, int bg, int fg) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextColor(fg);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setBackground(cardBg(bg, Color.rgb(156, 138, 96), 8));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, dp(10), 0, 0);
        parent.addView(b, lp);
        return b;
    }

    private Button makeSmallButton(LinearLayout parent, String text, int bg, int fg, float weight, int leftMargin, int rightMargin) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextSize(12.5f);
        b.setAllCaps(false);
        b.setTextColor(fg);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setBackground(cardBg(bg, Color.rgb(122, 110, 80), 6));
        b.setPadding(dp(8), dp(8), dp(8), dp(8));
        b.setMinHeight(0);
        b.setMinimumHeight(dp(38));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, weight);
        lp.setMargins(leftMargin, 0, rightMargin, 0);
        parent.addView(b, lp);
        return b;
    }

    private TextView makePill(String text, int bg, int fg, int stroke) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(11f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setTextColor(fg);
        tv.setBackground(cardBg(bg, stroke, 10));
        tv.setPadding(dp(7), dp(2), dp(7), dp(2));
        tv.setSingleLine(true);
        return tv;
    }

    private File getActiveGameDir() {
        return new File(mProfiles.getActiveProfile().path);
    }

    private boolean needsExternalStoragePermission(GameProfile p) {
        return mProfiles.needsExternalStoragePermission(p);
    }

    private boolean hasExternalStoragePermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
                && checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private void requestExternalStoragePermissionIfNeeded() {
        if (hasExternalStoragePermission()) return;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            new AlertDialog.Builder(this)
                    .setTitle("Доступ к памяти устройства")
                    .setMessage("Для работы с папками сборок и модов в " + getActiveGameDir().getAbsolutePath()
                            + " предоставьте разрешение «Доступ ко всем файлам».")
                    .setPositiveButton("Открыть настройки", (d, w) -> {
                        try {
                            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                                    Uri.parse("package:" + getPackageName()));
                            startActivityForResult(i, REQ_MANAGE_STORAGE);
                        } catch (Exception e) {
                            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                        }
                    })
                    .setNegativeButton("Позже", null)
                    .show();
        } else {
            requestPermissions(new String[] {
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, REQ_LEGACY_STORAGE);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        refreshAll(true);
    }

    private void refreshAll(boolean rescanMeta) {
        if (rescanMeta && hasExternalStoragePermission()) {
            mMetaCache.clear();
            for (GameProfile p : mProfiles.getProfiles()) {
                ModMeta meta = mProfiles.refreshMetadata(p);
                mMetaCache.put(p.id, meta);
            }
            mProfiles.save();
        } else {
            for (GameProfile p : mProfiles.getProfiles()) {
                if (!mMetaCache.containsKey(p.id)) {
                    mMetaCache.put(p.id, ModMetadataDetector.detect(new File(p.path)));
                }
            }
        }
        rebuildProfilesList();
        refreshStatus();
    }

    private void switchToProfile(GameProfile target) {
        if (target == null) return;
        // Persist extra args of previously active profile before switching
        GameProfile prev = mProfiles.getActiveProfile();
        if (prev != null && mEtExtraArgs != null) {
            prev.extraArgs = mEtExtraArgs.getText().toString().trim();
        }
        mProfiles.setActiveProfile(target.id);
        if (mEtExtraArgs != null) {
            mEtExtraArgs.setText(target.extraArgs != null ? target.extraArgs : "");
        }
        if (hasExternalStoragePermission()) {
            mMetaCache.put(target.id, mProfiles.refreshMetadata(target));
            mProfiles.save();
        }
        rebuildProfilesList();
        refreshStatus();
    }

    private void rebuildProfilesList() {
        if (mProfilesContainer == null) return;
        mProfilesContainer.removeAllViews();

        List<GameProfile> list = mProfiles.getProfiles();
        GameProfile active = mProfiles.getActiveProfile();
        OgsrActivity.RunningEngineInfo running = OgsrActivity.getRunningEngineInfo(this);
        String runningNorm = running != null ? GameProfileManager.normalizePath(running.gamePath) : "";

        if (mTvProfilesTitle != null) {
            mTvProfilesTitle.setText(String.format(Locale.US, "Сборки и моды (%d)", list.size()));
        }

        for (final GameProfile p : list) {
            final boolean isActive = p.id.equals(active.id);
            final boolean isRunningThis = !runningNorm.isEmpty()
                    && runningNorm.equals(GameProfileManager.normalizePath(p.path));
            ModMeta meta = mMetaCache.get(p.id);
            if (meta == null) {
                meta = ModMetadataDetector.detect(new File(p.path));
                mMetaCache.put(p.id, meta);
            }

            LinearLayout item = new LinearLayout(this);
            item.setOrientation(LinearLayout.HORIZONTAL);
            item.setGravity(Gravity.CENTER_VERTICAL);
            int fill = isRunningThis
                    ? Color.rgb(24, 38, 24)
                    : (isActive ? Color.rgb(34, 34, 24) : Color.rgb(18, 21, 17));
            int stroke = isRunningThis
                    ? Color.rgb(104, 198, 98)
                    : (isActive ? Color.rgb(226, 178, 74) : Color.rgb(66, 62, 48));
            item.setBackground(cardBg(fill, stroke, 8, isActive || isRunningThis ? 2 : 1));
            item.setPadding(dp(12), dp(10), dp(8), dp(10));
            LinearLayout.LayoutParams itemLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            itemLp.setMargins(0, dp(6), 0, 0);

            LinearLayout textCol = new LinearLayout(this);
            textCol.setOrientation(LinearLayout.VERTICAL);
            LinearLayout.LayoutParams textLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            item.addView(textCol, textLp);

            // Row 1: Display Name + Version pill + Active/Running pill
            LinearLayout titleRow = new LinearLayout(this);
            titleRow.setOrientation(LinearLayout.HORIZONTAL);
            titleRow.setGravity(Gravity.CENTER_VERTICAL);
            textCol.addView(titleRow);

            TextView tvName = new TextView(this);
            tvName.setText(p.getDisplayName());
            tvName.setTextSize(14.5f);
            tvName.setTypeface(Typeface.DEFAULT_BOLD);
            tvName.setTextColor(isActive ? Color.rgb(248, 218, 138) : Color.rgb(224, 216, 194));
            tvName.setSingleLine(true);
            tvName.setEllipsize(TextUtils.TruncateAt.END);
            LinearLayout.LayoutParams nameLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            titleRow.addView(tvName, nameLp);

            String ver = p.getDisplayVersion();
            if (!ver.isEmpty()) {
                TextView pillVer = makePill(ver, Color.rgb(44, 52, 38), Color.rgb(196, 224, 168), Color.rgb(102, 134, 84));
                LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                pLp.setMargins(dp(6), 0, 0, 0);
                titleRow.addView(pillVer, pLp);
            }

            if (isRunningThis) {
                TextView pillRun = makePill("В ИГРЕ", Color.rgb(46, 112, 46), Color.rgb(232, 255, 228), Color.rgb(120, 214, 114));
                LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                pLp.setMargins(dp(5), 0, 0, 0);
                titleRow.addView(pillRun, pLp);
            } else if (isActive) {
                TextView pillAct = makePill("АКТИВНА", Color.rgb(86, 66, 26), Color.rgb(252, 220, 128), Color.rgb(208, 162, 64));
                LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                pLp.setMargins(dp(5), 0, 0, 0);
                titleRow.addView(pillAct, pLp);
            }

            // Row 2: Archive/save breakdown + metadata source
            boolean noPerm = needsExternalStoragePermission(p) && !hasExternalStoragePermission();
            String summary = noPerm ? "Требуется доступ к памяти устройства" : meta.summaryLine();
            String srcHint = noPerm ? "" : (p.isUsingCustomMeta()
                    ? "задано вручную"
                    : (p.detectedSource != null && !p.detectedSource.isEmpty() ? p.detectedSource : ""));
            if (!srcHint.isEmpty()) {
                summary = summary + " · " + srcHint;
            }
            TextView tvMeta = new TextView(this);
            tvMeta.setText(summary);
            tvMeta.setTextSize(12f);
            tvMeta.setTextColor(meta.isPlayable()
                    ? (meta.isGamedataOnly() ? Color.rgb(232, 186, 94) : Color.rgb(154, 206, 142))
                    : Color.rgb(218, 158, 86));
            tvMeta.setPadding(0, dp(3), 0, 0);
            textCol.addView(tvMeta);

            // Row 3: Folder path
            TextView tvPath = new TextView(this);
            tvPath.setText(p.path);
            tvPath.setTextSize(11f);
            tvPath.setTextColor(Color.rgb(138, 134, 116));
            tvPath.setSingleLine(true);
            tvPath.setEllipsize(TextUtils.TruncateAt.MIDDLE);
            tvPath.setPadding(0, dp(2), 0, 0);
            textCol.addView(tvPath);

            // Action menu button "⋮"
            Button btnMenu = new Button(this);
            btnMenu.setText("⋮");
            btnMenu.setTextSize(18f);
            btnMenu.setTextColor(Color.rgb(206, 198, 174));
            btnMenu.setBackground(cardBg(Color.rgb(30, 34, 28), Color.rgb(78, 72, 56), 6));
            btnMenu.setPadding(0, 0, 0, 0);
            btnMenu.setMinWidth(0);
            btnMenu.setMinimumWidth(dp(34));
            btnMenu.setMinHeight(0);
            btnMenu.setMinimumHeight(dp(40));
            LinearLayout.LayoutParams mLp = new LinearLayout.LayoutParams(dp(36), dp(40));
            mLp.setMargins(dp(8), 0, 0, 0);
            btnMenu.setOnClickListener(v -> showProfileActionsDialog(p));
            item.addView(btnMenu, mLp);

            item.setOnClickListener(v -> switchToProfile(p));
            item.setOnLongClickListener(v -> {
                showProfileActionsDialog(p);
                return true;
            });

            mProfilesContainer.addView(item, itemLp);
        }
    }

    private void showProfileActionsDialog(final GameProfile p) {
        boolean canDelete = mProfiles.getProfiles().size() > 1;
        List<String> actions = new ArrayList<>();
        actions.add("Выбрать активной");
        actions.add("Изменить название / версию / путь");
        actions.add("Перечитать название и версию (авто)");
        actions.add("Импорт ZIP / Мод в эту папку");
        actions.add("Обновить шейдеры / UI в этой папке");
        actions.add("Открыть лог этой сборки");
        if (canDelete) actions.add("Удалить из списка (файлы останутся)");

        String title = p.getDisplayName();
        String ver = p.getDisplayVersion();
        if (!ver.isEmpty()) title += " · " + ver;

        new AlertDialog.Builder(this)
                .setTitle(title)
                .setItems(actions.toArray(new String[0]), (d, which) -> {
                    switch (which) {
                        case 0:
                            switchToProfile(p);
                            break;
                        case 1:
                            openAddProfileDialog(p);
                            break;
                        case 2:
                            p.customName = "";
                            p.customVersion = "";
                            ModMeta m = mProfiles.refreshMetadata(p);
                            mProfiles.save();
                            mMetaCache.put(p.id, m);
                            rebuildProfilesList();
                            refreshStatus();
                            Toast.makeText(this, "Определено: " + p.getDisplayName()
                                    + (p.getDisplayVersion().isEmpty() ? "" : " (" + p.getDisplayVersion() + ")"),
                                    Toast.LENGTH_SHORT).show();
                            break;
                        case 3:
                            pickZipToImport(new File(p.path));
                            break;
                        case 4:
                            extractOverlayNow(new File(p.path));
                            break;
                        case 5:
                            showEngineLogDialog(new File(p.path), p.getDisplayName());
                            break;
                        case 6:
                            confirmRemoveProfile(p);
                            break;
                    }
                })
                .setNegativeButton("Отмена", null)
                .show();
    }

    private void confirmRemoveProfile(final GameProfile p) {
        new AlertDialog.Builder(this)
                .setTitle("Убрать сборку из списка?")
                .setMessage("«" + p.getDisplayName() + "» будет удалена только из списка лаунчера.\n\nФайлы в папке "
                        + p.path + " останутся на диске нетронутыми.")
                .setPositiveButton("Убрать", (d, w) -> {
                    mProfiles.removeProfile(p.id);
                    mMetaCache.remove(p.id);
                    mEtExtraArgs.setText(mProfiles.getActiveProfile().extraArgs);
                    rebuildProfilesList();
                    refreshStatus();
                })
                .setNegativeButton("Отмена", null)
                .show();
    }

    /**
     * Dialog for adding a new mod/build folder OR editing an existing profile.
     * Supports Android SAF folder picker, quick subfolder creation, manual path,
     * and live automatic title/version detection.
     */
    private void openAddProfileDialog(final GameProfile editing) {
        if (!hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
        }
        mPendingEditProfileId = editing != null ? editing.id : null;

        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(dp(18), dp(12), dp(18), dp(6));

        TextView lblPath = new TextView(this);
        lblPath.setText("Папка сборки / мода:");
        lblPath.setTextSize(13f);
        layout.addView(lblPath);

        final EditText etPath = new EditText(this);
        etPath.setSingleLine(true);
        etPath.setHint("/storage/emulated/0/OGSR_Mods/MyMod");
        etPath.setText(editing != null ? editing.path
                : new File(Environment.getExternalStorageDirectory(), "OGSR_Mods/").getAbsolutePath());
        layout.addView(etPath);
        mDialogPathInput = etPath;

        // Folder picker & Quick-create row
        LinearLayout pickRow = new LinearLayout(this);
        pickRow.setOrientation(LinearLayout.HORIZONTAL);
        pickRow.setPadding(0, dp(4), 0, dp(8));
        layout.addView(pickRow);

        Button btnPick = new Button(this);
        btnPick.setText("Выбрать папку...");
        btnPick.setAllCaps(false);
        btnPick.setTextSize(12.5f);
        LinearLayout.LayoutParams lp1 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.1f);
        lp1.setMargins(0, 0, dp(4), 0);
        pickRow.addView(btnPick, lp1);

        Button btnDetect = new Button(this);
        btnDetect.setText("Определить");
        btnDetect.setAllCaps(false);
        btnDetect.setTextSize(12.5f);
        LinearLayout.LayoutParams lp2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.9f);
        lp2.setMargins(dp(4), 0, 0, 0);
        pickRow.addView(btnDetect, lp2);

        final TextView tvPreview = new TextView(this);
        tvPreview.setTextSize(12f);
        tvPreview.setTextColor(Color.rgb(138, 214, 126));
        tvPreview.setPadding(0, dp(2), 0, dp(8));
        layout.addView(tvPreview);
        mDialogDetectPreview = tvPreview;

        TextView lblName = new TextView(this);
        lblName.setText("Название (оставьте пустым для автоопределения):");
        lblName.setTextSize(12.5f);
        layout.addView(lblName);

        final EditText etName = new EditText(this);
        etName.setSingleLine(true);
        etName.setHint("Авто из конфигов / архивов / папки");
        if (editing != null) etName.setText(editing.customName);
        layout.addView(etName);

        TextView lblVer = new TextView(this);
        lblVer.setText("Версия (оставьте пустым для автоопределения):");
        lblVer.setTextSize(12.5f);
        lblVer.setPadding(0, dp(6), 0, 0);
        layout.addView(lblVer);

        final EditText etVer = new EditText(this);
        etVer.setSingleLine(true);
        etVer.setHint("Авто из [mod_ver] / .db / version.txt");
        if (editing != null) etVer.setText(editing.customVersion);
        layout.addView(etVer);

        Runnable updatePreview = () -> {
            String raw = etPath.getText().toString().trim();
            if (raw.isEmpty()) {
                tvPreview.setText("");
                return;
            }
            ModMeta m = ModMetadataDetector.detect(new File(raw));
            String verPart = m.version.isEmpty() ? "версия не определена" : ("версия: " + m.version);
            String srcPart = m.source.isEmpty() ? "" : (" [" + m.source + "]");
            tvPreview.setText("Авто: " + m.name + " · " + verPart + srcPart + "\n" + m.summaryLine());
            tvPreview.setTextColor(m.isPlayable() ? Color.rgb(138, 214, 126) : Color.rgb(236, 174, 82));
        };

        btnDetect.setOnClickListener(v -> updatePreview.run());
        btnPick.setOnClickListener(v -> launchFolderPicker());

        if (editing != null) {
            updatePreview.run();
        }

        ScrollView sv = new ScrollView(this);
        sv.addView(layout);

        AlertDialog dlg = new AlertDialog.Builder(this)
                .setTitle(editing != null ? "Редактировать сборку" : "Добавить папку сборки / мода")
                .setView(sv)
                .setPositiveButton(editing != null ? "Сохранить" : "Добавить", (d, w) -> {
                    String path = GameProfileManager.normalizePath(etPath.getText().toString());
                    if (path.isEmpty()) {
                        Toast.makeText(this, "Укажите путь к папке", Toast.LENGTH_SHORT).show();
                        return;
                    }
                    File f = new File(path);
                    // Helpful guard if user picked the inner "gamedata" directory directly
                    if ("gamedata".equalsIgnoreCase(f.getName()) && f.getParentFile() != null
                            && ModMetadataDetector.looksLikeGameFolder(f.getParentFile())) {
                        f = f.getParentFile();
                        path = f.getAbsolutePath();
                        Toast.makeText(this, "Выбрана родительская папка сборки: " + path, Toast.LENGTH_SHORT).show();
                    }
                    if (!f.exists() && hasExternalStoragePermission()) {
                        f.mkdirs();
                    }

                    String cName = etName.getText().toString().trim();
                    String cVer = etVer.getText().toString().trim();

                    if (editing != null) {
                        editing.path = path;
                        editing.customName = cName;
                        editing.customVersion = cVer;
                        mProfiles.updateProfile(editing);
                        mMetaCache.put(editing.id, ModMetadataDetector.detect(new File(editing.path)));
                    } else {
                        GameProfile added = mProfiles.addProfile(path, cName, cVer, true);
                        if (added != null) {
                            mMetaCache.put(added.id, ModMetadataDetector.detect(new File(added.path)));
                            if (mEtExtraArgs != null) mEtExtraArgs.setText(added.extraArgs);
                        }
                    }
                    rebuildProfilesList();
                    refreshStatus();
                })
                .setNegativeButton("Отмена", null)
                .create();

        dlg.setOnDismissListener(d -> {
            mDialogPathInput = null;
            mDialogDetectPreview = null;
            mPendingEditProfileId = null;
        });
        dlg.show();
    }

    private void launchFolderPicker() {
        try {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            startActivityForResult(intent, REQ_PICK_FOLDER);
        } catch (Exception e) {
            Toast.makeText(this, "Не удалось открыть системный проводник: введите путь вручную", Toast.LENGTH_LONG).show();
        }
    }

    private void scanStorageForBuilds() {
        if (!hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
            return;
        }
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Автопоиск сборок и модов");
        pd.setMessage("Сканирование /storage/emulated/0 ...");
        pd.setCancelable(false);
        pd.show();

        new Thread(() -> {
            File root = Environment.getExternalStorageDirectory();
            List<File> found = ModMetadataDetector.scanForGameFolders(root);
            final List<File> newFolders = new ArrayList<>();
            final List<ModMeta> newMetas = new ArrayList<>();
            for (File f : found) {
                if (mProfiles.findByPath(f.getAbsolutePath()) == null) {
                    newFolders.add(f);
                    newMetas.add(ModMetadataDetector.detect(f));
                }
            }
            runOnUiThread(() -> {
                pd.dismiss();
                if (newFolders.isEmpty()) {
                    Toast.makeText(this, "Новых папок с играми/модами не найдено (все уже в списке)", Toast.LENGTH_LONG).show();
                    return;
                }
                showFoundBuildsDialog(newFolders, newMetas);
            });
        }).start();
    }

    private void showFoundBuildsDialog(final List<File> folders, final List<ModMeta> metas) {
        final String[] labels = new String[folders.size()];
        final boolean[] checked = new boolean[folders.size()];
        for (int i = 0; i < folders.size(); i++) {
            ModMeta m = metas.get(i);
            String ver = m.version.isEmpty() ? "" : (" [" + m.version + "]");
            labels[i] = m.name + ver + "\n" + folders.get(i).getAbsolutePath() + " (" + m.summaryLine() + ")";
            checked[i] = true;
        }

        new AlertDialog.Builder(this)
                .setTitle("Найдены папки (" + folders.size() + ")")
                .setMultiChoiceItems(labels, checked, (d, which, isChecked) -> checked[which] = isChecked)
                .setPositiveButton("Добавить выбранные", (d, w) -> {
                    int added = 0;
                    for (int i = 0; i < folders.size(); i++) {
                        if (!checked[i]) continue;
                        // Keep current active build selected; user taps a card to switch
                        GameProfile p = mProfiles.addProfile(folders.get(i).getAbsolutePath(), "", "", false);
                        if (p != null) {
                            mMetaCache.put(p.id, metas.get(i));
                            added++;
                        }
                    }
                    if (added > 0) {
                        rebuildProfilesList();
                        refreshStatus();
                        Toast.makeText(this, "Добавлено сборок: " + added, Toast.LENGTH_SHORT).show();
                    }
                })
                .setNegativeButton("Отмена", null)
                .show();
    }

    private void refreshStatus() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
        long ramMb = 0;
        if (am != null) {
            am.getMemoryInfo(mi);
            ramMb = mi.totalMem / (1024L * 1024L);
        }

        String vkVer = detectVulkanVersion();
        mTvHardware.setText(String.format(Locale.US, "Устройство: %s · RAM: %d МБ · %s",
                Build.MODEL, ramMb, vkVer));

        GameProfile active = mProfiles.getActiveProfile();
        File dir = new File(active.path);
        String ver = active.getDisplayVersion();
        mTvActiveHeader.setText(ver.isEmpty()
                ? ("Сборка: " + active.getDisplayName())
                : ("Сборка: " + active.getDisplayName() + "  [" + ver + "]"));
        mTvPath.setText("Папка: " + dir.getAbsolutePath());

        OgsrActivity.RunningEngineInfo running = OgsrActivity.getRunningEngineInfo(this);
        String activeNorm = GameProfileManager.normalizePath(active.path);
        boolean sameRunning = running != null
                && activeNorm.equals(GameProfileManager.normalizePath(running.gamePath));
        boolean otherRunning = running != null && !sameRunning;

        if (mBtnPlay != null) {
            if (sameRunning) {
                mBtnPlay.setText("ВЕРНУТЬСЯ В ИГРУ: " + active.getDisplayName());
                mBtnPlay.setBackground(cardBg(Color.rgb(74, 152, 74), Color.rgb(176, 224, 166), 8));
                mBtnPlay.setTextColor(Color.rgb(16, 22, 14));
            } else if (otherRunning) {
                mBtnPlay.setText("ПЕРЕКЛЮЧИТЬ И ЗАПУСТИТЬ: " + active.getDisplayName());
                mBtnPlay.setBackground(cardBg(Color.rgb(206, 122, 38), Color.rgb(242, 198, 114), 8));
                mBtnPlay.setTextColor(Color.rgb(18, 14, 10));
            } else {
                String label = "ЗАПУСТИТЬ: " + active.getDisplayName();
                if (!ver.isEmpty()) label += " (" + ver + ")";
                mBtnPlay.setText(label);
                mBtnPlay.setBackground(cardBg(Color.rgb(198, 144, 44), Color.rgb(156, 138, 96), 8));
                mBtnPlay.setTextColor(Color.rgb(18, 16, 12));
            }
        }

        if (needsExternalStoragePermission(active) && !hasExternalStoragePermission()) {
            if (mBtnPerm != null) mBtnPerm.setVisibility(View.VISIBLE);
            mTvStatus.setTextColor(Color.rgb(242, 168, 72));
            mTvStatus.setText("Нет доступа к памяти: нажмите кнопку ниже, чтобы выдать доступ и читать папки сборок.");
            return;
        }
        if (mBtnPerm != null) mBtnPerm.setVisibility(View.GONE);
        if (!dir.exists()) {
            dir.mkdirs();
        }

        ModMeta meta = mMetaCache.get(active.id);
        if (meta == null) {
            meta = ModMetadataDetector.detect(dir);
            mMetaCache.put(active.id, meta);
        }

        if (meta.isPlayable()) {
            if (meta.isGamedataOnly()) {
                mTvStatus.setTextColor(Color.rgb(236, 186, 86));
                mTvStatus.setText("Найдена только gamedata/ (без базовых .db): убедитесь, что в папке есть базовые ресурсы ТЧ.");
            } else {
                mTvStatus.setTextColor(Color.rgb(138, 214, 126));
                mTvStatus.setText("Готово к запуску: " + meta.summaryLine());
            }
        } else {
            mTvStatus.setTextColor(Color.rgb(236, 174, 82));
            mTvStatus.setText("Игровые архивы не найдены: скопируйте gamedata.db* / .sq_* в " + dir.getAbsolutePath() + " или нажмите «Импорт ZIP / Мод».");
        }
    }

    private String detectVulkanVersion() {
        PackageManager pm = getPackageManager();
        FeatureInfo[] feats = pm.getSystemAvailableFeatures();
        int best = 0;
        if (feats != null) {
            for (FeatureInfo fi : feats) {
                if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(fi.name)) {
                    best = Math.max(best, fi.version);
                }
            }
        }
        if (best == 0) return "Vulkan: неизвестно";
        int major = (best >> 22) & 0x7f;
        int minor = (best >> 12) & 0x3ff;
        int patch = best & 0xfff;
        return String.format(Locale.US, "Vulkan %d.%d.%d", major, minor, patch);
    }

    private void savePrefs() {
        GameProfile active = mProfiles.getActiveProfile();
        if (active != null && mEtExtraArgs != null) {
            active.extraArgs = mEtExtraArgs.getText().toString().trim();
            mProfiles.save();
        }
        mPrefs.edit()
                .putInt("preset_idx", mSpPreset.getSelectedItemPosition())
                .putInt("scale_idx", mSpScale.getSelectedItemPosition())
                .putInt("fps_idx", mSpFps.getSelectedItemPosition())
                .putInt("upscaler_idx", mSpUpscaler.getSelectedItemPosition())
                .putInt("upscaler_qual_idx", mSpUpscalerQual.getSelectedItemPosition())
                .putInt("framegen_idx", mSpFrameGen.getSelectedItemPosition())
                .putBoolean("override_gfx", mCbOverrideGfx.isChecked())
                .putInt("touch_idx", mSpTouch.getSelectedItemPosition())
                .putBoolean("audio_on", mCbAudio.isChecked())
                .putBoolean("nointro", mCbNoIntro.isChecked())
                .putBoolean("vk_val", mCbVkValidation.isChecked())
                .apply();
    }

    private void launchGame(final boolean forceOverlay) {
        savePrefs();
        final GameProfile active = mProfiles.getActiveProfile();
        if (needsExternalStoragePermission(active) && !hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
            return;
        }

        final OgsrActivity.RunningEngineInfo running = OgsrActivity.getRunningEngineInfo(this);
        final String activeNorm = GameProfileManager.normalizePath(active.path);
        if (running != null && !forceOverlay) {
            if (activeNorm.equals(GameProfileManager.normalizePath(running.gamePath))) {
                Intent resume = new Intent(this, OgsrActivity.class);
                resume.addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
                startActivity(resume);
                return;
            }
            // Different build is running in :engine -> confirm clean restart
            String runningLabel = !running.gameName.isEmpty() ? running.gameName : running.gamePath;
            new AlertDialog.Builder(this)
                    .setTitle("Переключить сборку?")
                    .setMessage("Сейчас запущена сборка «" + runningLabel + "».\n\n"
                            + "Закрыть текущую сессию и запустить «" + active.getDisplayName() + "»?")
                    .setPositiveButton("Переключить", (d, w) -> {
                        OgsrActivity.stopRunningEngine(this);
                        new Handler(Looper.getMainLooper()).postDelayed(() -> startEngineActivity(active, forceOverlay), 220);
                    })
                    .setNegativeButton("Отмена", null)
                    .show();
            return;
        }

        startEngineActivity(active, forceOverlay);
    }

    private void startEngineActivity(GameProfile active, boolean forceOverlay) {
        File dir = new File(active.path);
        if (!dir.exists()) dir.mkdirs();
        mProfiles.markPlayed(active);

        StringBuilder args = new StringBuilder();
        if (mCbNoIntro.isChecked()) args.append("-nointro ");
        if (!mCbAudio.isChecked()) args.append("-nosound ");
        if (mCbVkValidation.isChecked()) args.append("-vk_validation ");
        String extra = active.extraArgs != null ? active.extraArgs.trim() : "";
        if (!extra.isEmpty()) args.append(extra);

        Intent i = new Intent(this, OgsrActivity.class);
        i.putExtra(OgsrActivity.EXTRA_GAME_PATH, dir.getAbsolutePath());
        i.putExtra(OgsrActivity.EXTRA_GAME_NAME, active.getDisplayName());
        i.putExtra(OgsrActivity.EXTRA_ARGS, args.toString().trim());
        i.putExtra(OgsrActivity.EXTRA_PRESET, PRESET_FILES[mSpPreset.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_RENDER_SCALE, SCALE_VALUES[mSpScale.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_FPS_LIMIT, FPS_VALUES[mSpFps.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_UPSCALER, UPSCALER_VALUES[mSpUpscaler.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_UPSCALER_QUAL, UPSCALER_QUAL_VALUES[mSpUpscalerQual.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_FRAMEGEN, FRAMEGEN_VALUES[mSpFrameGen.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_OVERRIDE_GFX, mCbOverrideGfx.isChecked());
        i.putExtra(OgsrActivity.EXTRA_TOUCH_MODE, TOUCH_VALUES[mSpTouch.getSelectedItemPosition()]);
        i.putExtra(OgsrActivity.EXTRA_FORCE_OVERLAY, forceOverlay);
        startActivity(i);
    }

    private void extractOverlayNow(final File dir) {
        if (!hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
            return;
        }
        AppLog.init(dir);
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Обновление оверлея OGSR");
        pd.setMessage("Распаковка шейдеров и RmlUi в " + dir.getName() + "...");
        pd.setCancelable(false);
        pd.show();

        new Thread(() -> {
            try {
                OverlayExtractor.ensureExtracted(this, dir, true,
                        msg -> runOnUiThread(() -> pd.setMessage(msg)));
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Шейдеры, шрифты и RmlUi обновлены", Toast.LENGTH_SHORT).show();
                    refreshAll(true);
                });
            } catch (Exception e) {
                AppLog.e("Overlay", "Manual extraction failed", e);
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Ошибка: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        }).start();
    }

    private void pickZipToImport(File targetDir) {
        if (!hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
            return;
        }
        mPendingImportTargetDir = targetDir != null ? targetDir : getActiveGameDir();
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "application/zip", "application/octet-stream" });
        startActivityForResult(intent, REQ_IMPORT_ZIP);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_IMPORT_ZIP && resultCode == RESULT_OK && data != null && data.getData() != null) {
            File target = mPendingImportTargetDir != null ? mPendingImportTargetDir : getActiveGameDir();
            importZipUri(data.getData(), target);
        } else if (requestCode == REQ_PICK_FOLDER && resultCode == RESULT_OK && data != null && data.getData() != null) {
            String resolved = GameProfileManager.resolveTreeUriToPath(data.getData());
            if (resolved == null || resolved.isEmpty()) {
                Toast.makeText(this, "Не удалось определить путь выбранной папки — укажите вручную", Toast.LENGTH_LONG).show();
                return;
            }
            File picked = new File(resolved);
            if ("gamedata".equalsIgnoreCase(picked.getName()) && picked.getParentFile() != null
                    && ModMetadataDetector.looksLikeGameFolder(picked.getParentFile())) {
                resolved = picked.getParentFile().getAbsolutePath();
            }
            if (mDialogPathInput != null) {
                mDialogPathInput.setText(resolved);
                if (mDialogDetectPreview != null) {
                    ModMeta m = ModMetadataDetector.detect(new File(resolved));
                    String verPart = m.version.isEmpty() ? "версия не определена" : ("версия: " + m.version);
                    String srcPart = m.source.isEmpty() ? "" : (" [" + m.source + "]");
                    mDialogDetectPreview.setText("Авто: " + m.name + " · " + verPart + srcPart + "\n" + m.summaryLine());
                    mDialogDetectPreview.setTextColor(m.isPlayable() ? Color.rgb(138, 214, 126) : Color.rgb(236, 174, 82));
                }
            } else {
                // Fallback if dialog was recreated
                mProfiles.addProfile(resolved, "", "", true);
                refreshAll(true);
            }
        } else {
            refreshAll(true);
        }
    }

    private void importZipUri(Uri uri, final File dir) {
        AtomicBoolean cancelled = new AtomicBoolean(false);
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Импорт архива в " + dir.getName());
        pd.setMessage("Подготовка...");
        pd.setCancelable(true);
        pd.setOnCancelListener(d -> cancelled.set(true));
        pd.show();

        new Thread(() -> {
            try {
                int count = ZipImporter.importZip(this, uri, dir, new ZipImporter.Listener() {
                    @Override public void onProgress(int files, long bytes, String name) {
                        if (files % 10 == 0 || files == 1) {
                            long mb = bytes / (1024L * 1024L);
                            runOnUiThread(() -> pd.setMessage("Файлов: " + files + " (" + mb + " МБ)\n" + name));
                        }
                    }
                    @Override public boolean isCancelled() { return cancelled.get(); }
                });
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Импортировано файлов: " + count, Toast.LENGTH_LONG).show();
                    refreshAll(true);
                });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Ошибка импорта: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        }).start();
    }

    private void showEngineLogDialog(File dir, String buildName) {
        StringBuilder sb = new StringBuilder();
        appendTail(sb, new File(dir, "stderr.log"), "=== stderr.log ===\n");

        File logsDir = new File(dir, "_appdata_/logs");
        if (logsDir.isDirectory()) {
            File[] logs = logsDir.listFiles((d, name) -> name.endsWith(".log"));
            if (logs != null && logs.length > 0) {
                Arrays.sort(logs, Comparator.comparingLong(File::lastModified).reversed());
                appendTail(sb, logs[0], "\n=== " + logs[0].getName() + " ===\n");
            }
        }
        if (sb.length() == 0) {
            sb.append("Логи ещё не созданы.\nПапка сборки: ").append(dir.getAbsolutePath());
        }

        ScrollView sv = new ScrollView(this);
        TextView tv = new TextView(this);
        tv.setText(sb.toString());
        tv.setTextSize(11f);
        tv.setTypeface(Typeface.MONOSPACE);
        tv.setTextColor(Color.rgb(220, 214, 196));
        tv.setPadding(dp(12), dp(12), dp(12), dp(12));
        tv.setTextIsSelectable(true);
        sv.addView(tv);

        new AlertDialog.Builder(this)
                .setTitle("Лог: " + (buildName != null ? buildName : "OGSR"))
                .setView(sv)
                .setPositiveButton("Закрыть", null)
                .show();
    }

    private void appendTail(StringBuilder out, File f, String header) {
        if (!f.isFile()) return;
        out.append(header);
        try (BufferedReader br = new BufferedReader(new FileReader(f))) {
            String[] ring = new String[160];
            int idx = 0, total = 0;
            String line;
            while ((line = br.readLine()) != null) {
                ring[idx] = line;
                idx = (idx + 1) % ring.length;
                total++;
            }
            int count = Math.min(total, ring.length);
            int start = (idx - count + ring.length) % ring.length;
            for (int i = 0; i < count; i++) {
                out.append(ring[(start + i) % ring.length]).append('\n');
            }
        } catch (Exception e) {
            out.append("(ошибка чтения: ").append(e.getMessage()).append(")\n");
        }
    }

    private void clearShaderCache(final File dir) {
        if (dir == null) return;
        File[] candidates = new File[] {
            new File(dir, "_appdata_/vk_pipeline_cache.bin"),
            new File(dir, "vk_pipeline_cache.bin"),
            new File(dir, "_appdata_/shader_cache"),
        };
        long freedBytes = 0;
        int removed = 0;
        for (File f : candidates) {
            if (f.isFile()) {
                freedBytes += f.length();
                if (f.delete()) removed++;
            } else if (f.isDirectory()) {
                File[] inner = f.listFiles();
                if (inner != null) {
                    for (File sub : inner) {
                        if (sub.isFile()) {
                            freedBytes += sub.length();
                            if (sub.delete()) removed++;
                        }
                    }
                }
            }
        }
        if (removed > 0) {
            double mb = freedBytes / (1024.0 * 1024.0);
            Toast.makeText(this, String.format(Locale.US,
                    "Кэш шейдеров очищен (%d файл., %.2f МБ)", removed, mb), Toast.LENGTH_LONG).show();
        } else {
            Toast.makeText(this, "Кэш шейдеров уже пуст", Toast.LENGTH_SHORT).show();
        }
    }

    private void backupSavesAndConfig(final File dir, final String buildName) {
        if (!hasExternalStoragePermission()) {
            requestExternalStoragePermissionIfNeeded();
            return;
        }
        final File appdata = new File(dir, "_appdata_");
        if (!appdata.isDirectory()) {
            Toast.makeText(this, "Папка _appdata_ ещё не создана (нет сейвов и user.ltx)", Toast.LENGTH_LONG).show();
            return;
        }
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Бэкап сохранений и настроек");
        pd.setMessage("Упаковка savedgames и user.ltx...");
        pd.setCancelable(false);
        pd.show();

        new Thread(() -> {
            try {
                File dlDir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
                if (dlDir == null || (!dlDir.exists() && !dlDir.mkdirs())) {
                    dlDir = new File(dir, "_backups");
                    dlDir.mkdirs();
                }
                String safeName = (buildName != null ? buildName : dir.getName()).replaceAll("[^a-zA-Z0-9а-яА-Я._-]+", "_");
                if (safeName.length() > 32) safeName = safeName.substring(0, 32);
                String stamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
                final File outZip = new File(dlDir, "OGSR_Backup_" + safeName + "_" + stamp + ".zip");

                final int[] fileCount = { 0 };
                try (ZipOutputStream zos = new ZipOutputStream(new FileOutputStream(outZip))) {
                    addFileToZip(zos, new File(appdata, "user.ltx"), "_appdata_/user.ltx", fileCount);
                    addFileToZip(zos, new File(appdata, "touch_layout.json"), "_appdata_/touch_layout.json", fileCount);
                    addDirToZip(zos, new File(appdata, "savedgames"), "_appdata_/savedgames", fileCount);
                }
                final double mb = outZip.length() / (1024.0 * 1024.0);
                runOnUiThread(() -> {
                    pd.dismiss();
                    if (fileCount[0] == 0) {
                        outZip.delete();
                        Toast.makeText(this, "Нет файлов для бэкапа", Toast.LENGTH_LONG).show();
                        return;
                    }
                    new AlertDialog.Builder(this)
                            .setTitle("Бэкап готов")
                            .setMessage(String.format(Locale.US,
                                    "Сохранено файлов: %d (%.2f МБ)\n\nАрхив:\n%s",
                                    fileCount[0], mb, outZip.getAbsolutePath()))
                            .setPositiveButton("OK", null)
                            .show();
                });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Ошибка бэкапа: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        }).start();
    }

    private void addDirToZip(ZipOutputStream zos, File folder, String prefix, int[] count) throws Exception {
        if (!folder.isDirectory()) return;
        File[] files = folder.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.isDirectory()) {
                addDirToZip(zos, f, prefix + "/" + f.getName(), count);
            } else if (f.isFile()) {
                addFileToZip(zos, f, prefix + "/" + f.getName(), count);
            }
        }
    }

    private void addFileToZip(ZipOutputStream zos, File f, String entryName, int[] count) throws Exception {
        if (!f.isFile()) return;
        zos.putNextEntry(new ZipEntry(entryName));
        byte[] buf = new byte[64 * 1024];
        try (FileInputStream fis = new FileInputStream(f)) {
            int n;
            while ((n = fis.read(buf)) > 0) zos.write(buf, 0, n);
        }
        zos.closeEntry();
        count[0]++;
    }

    private void checkGithubUpdates() {
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Проверка обновлений");
        pd.setMessage("Запрос к GitHub (Tsifrokayf/STALKER-OGSR-Multiplatform)...");
        pd.setCancelable(true);
        pd.show();

        new Thread(() -> {
            HttpURLConnection c = null;
            try {
                PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
                final String curVer = pi.versionName != null ? pi.versionName : "";
                final long curCode = Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;

                c = (HttpURLConnection) new URL(GITHUB_RELEASES_API).openConnection();
                c.setConnectTimeout(10000);
                c.setReadTimeout(15000);
                c.setRequestProperty("User-Agent", "ogsr-launcher/1 (android)");
                c.setRequestProperty("Accept", "application/vnd.github+json");
                int code = c.getResponseCode();
                if (code != 200) {
                    throw new Exception("GitHub HTTP " + code);
                }
                StringBuilder jsonText = new StringBuilder();
                try (BufferedReader br = new BufferedReader(new InputStreamReader(c.getInputStream(), "UTF-8"))) {
                    String line;
                    while ((line = br.readLine()) != null) jsonText.append(line);
                }
                JSONObject rel = new JSONObject(jsonText.toString());
                final String tag = rel.optString("tag_name", "");
                final String name = rel.optString("name", tag);
                final String notes = rel.optString("body", "");
                String apkUrl = null;
                String apkName = null;
                long apkSize = 0;
                JSONArray assets = rel.optJSONArray("assets");
                if (assets != null) {
                    for (int i = 0; i < assets.length(); i++) {
                        JSONObject a = assets.getJSONObject(i);
                        String an = a.optString("name", "");
                        if (an.endsWith(".apk")) {
                            apkUrl = a.optString("browser_download_url", "");
                            apkName = an;
                            apkSize = a.optLong("size", 0);
                            break;
                        }
                    }
                }
                final String finalApkUrl = apkUrl;
                final String finalApkName = apkName != null ? apkName : "ogsr-android-arm64.apk";
                final double apkMb = apkSize / (1024.0 * 1024.0);
                final String shortNotes = notes.length() > 600 ? notes.substring(0, 600) + "..." : notes;

                runOnUiThread(() -> {
                    pd.dismiss();
                    AlertDialog.Builder dlg = new AlertDialog.Builder(this)
                            .setTitle("Обновление: " + name)
                            .setMessage("Установлено: " + curVer + " (код " + curCode + ")\n"
                                    + "На GitHub: " + tag + "\n"
                                    + (finalApkUrl != null ? String.format(Locale.US, "APK: %s (%.1f МБ)\n\n", finalApkName, apkMb) : "\n")
                                    + shortNotes)
                            .setNegativeButton("Закрыть", null);
                    if (finalApkUrl != null && !finalApkUrl.isEmpty()) {
                        dlg.setPositiveButton("Скачать и установить APK", (d, w) -> downloadAndInstallApk(finalApkUrl, finalApkName));
                    }
                    dlg.show();
                });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    pd.dismiss();
                    Toast.makeText(this, "Не удалось проверить обновления: " + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            } finally {
                if (c != null) c.disconnect();
            }
        }).start();
    }

    private void downloadAndInstallApk(final String url, final String fileName) {
        final long[] prog = new long[] { 0, -1, 0 };
        ProgressDialog pd = new ProgressDialog(this);
        pd.setTitle("Загрузка обновления");
        pd.setMessage(fileName);
        pd.setCancelable(true);
        pd.setOnCancelListener(d -> prog[2] = 1);
        pd.show();

        final Handler h = new Handler(Looper.getMainLooper());
        final Runnable ticker = new Runnable() {
            @Override public void run() {
                if (!pd.isShowing()) return;
                double mb = prog[0] / (1024.0 * 1024.0);
                if (prog[1] > 0) {
                    double tot = prog[1] / (1024.0 * 1024.0);
                    int pct = (int) Math.min(100, (prog[0] * 100L) / prog[1]);
                    pd.setMessage(String.format(Locale.US, "%s\n%.1f / %.1f МБ (%d%%)", fileName, mb, tot, pct));
                } else {
                    pd.setMessage(String.format(Locale.US, "%s\n%.1f МБ", fileName, mb));
                }
                h.postDelayed(this, 250);
            }
        };
        h.postDelayed(ticker, 250);

        new Thread(() -> {
            File outFile = new File(getCacheDir(), fileName);
            int rc = OgsrUpdate.download(url, outFile.getAbsolutePath(), prog);
            runOnUiThread(() -> {
                pd.dismiss();
                if (rc != 200) {
                    Toast.makeText(this, "Ошибка загрузки: " + OgsrUpdate.lastError(), Toast.LENGTH_LONG).show();
                    return;
                }
                int irc = OgsrUpdate.installApk(this, outFile.getAbsolutePath());
                if (irc == 1) {
                    Toast.makeText(this, "Разрешите установку APK для OGSR и нажмите снова", Toast.LENGTH_LONG).show();
                } else if (irc < 0) {
                    Toast.makeText(this, "Ошибка установки: " + OgsrUpdate.lastError(), Toast.LENGTH_LONG).show();
                }
            });
        }).start();
    }
}
