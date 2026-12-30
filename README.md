<h1 align="center">S.T.A.L.K.E.R. OGSR — Multiplatform Edition (Android / macOS / iOS / Linux / Switch / Windows)</h1>

<p align="center">
  <b>Нативный кроссплатформенный порт движка OGSR («S.T.A.L.K.E.R.: Тень Чернобыля» и моды OGSR 2024–2026) на Vulkan 1.3</b><br>
  Android ARM64 · macOS Apple Silicon · iOS / iPadOS · Linux x86_64 / ARM64 (Steam Deck / PS4 Linux) · Nintendo Switch · Windows x64
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Android-ARM64%20Vulkan%201.3-3DDC84?style=flat-square&logo=android&logoColor=white" alt="Android ARM64">
  <img src="https://img.shields.io/badge/macOS%20%26%20iOS-MoltenVK%20Metal-000000?style=flat-square&logo=apple&logoColor=white" alt="Apple Silicon / iOS">
  <img src="https://img.shields.io/badge/Linux%20%2F%20Switch-Vulkan%201.3-FCC624?style=flat-square&logo=linux&logoColor=black" alt="Linux / Switch">
  <img src="https://img.shields.io/badge/Upscalers-FSR%20%7C%20XeSS%20%7C%20OptiScaler%20%7C%20Magpie%20%7C%20FG-1E88E5?style=flat-square" alt="Upscalers & FrameGen">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus&logoColor=white" alt="C++20">
</p>

<p align="center">
  <a href="https://github.com/Tsifrokayf"><img src="https://img.shields.io/badge/автор-Tsifrokayf-181717?style=flat-square&logo=github&logoColor=white" alt="Author: Tsifrokayf"></a>
  <a href="https://github.com/Tsifrokayf/STALKER-OGSR-Multiplatform/releases"><img src="https://img.shields.io/badge/Скачать-APK%20%7C%20IPA%20%7C%20macOS-F57C00?style=flat-square" alt="Releases"></a>
</p>

<p align="center">
  <a href="#русский"><b>Русский</b></a> · <a href="#android-порт-arm64--vulkan-13"><b>Android</b></a> · <a href="#все-поддерживаемые-платформы"><b>Все платформы</b></a> · <a href="#установка-и-запуск"><b>Установка</b></a> · <a href="#english"><b>English</b></a>
</p>

---

## Русский

**S.T.A.L.K.E.R. OGSR — Multiplatform Edition** — нативный порт движка **OGSR** с форвардным рендером **Vulkan 1.3**, полноценным **Android-портом** (с лаунчером, менеджером сборок/модов, апскейлерами, генерацией кадров и тач-интерфейсом) и единой кодовой базой для **Android, macOS Apple Silicon, iOS/iPadOS, Linux (ПК / Steam Deck / PS4 Linux), Nintendo Switch и Windows x64**.

> Отдельные консольные порты для консолей Sony без Vulkan:
> - **PlayStation 3 (Cell PPU + RSX 720p, `.pkg`):** [Tsifrokayf/STALKER-OGSR-PS3](https://github.com/Tsifrokayf/STALKER-OGSR-PS3)
> - **PlayStation Vita (ARMv7 + vitaGL, `.vpk`):** [Tsifrokayf/STALKER-OGSR-Vita](https://github.com/Tsifrokayf/STALKER-OGSR-Vita)

---

### Android-порт (ARM64 / Vulkan 1.3)

Подробная документация Android-порта — в [README_ANDROID.md](README_ANDROID.md).

- **Нативный движок (`libmain.so` + `libSDL2.so`, `arm64-v8a`, 16 КБ выравнивание под Android 15/16):**
  - Полный OGSR Engine (C++20): `xrCore`, `xrCDB`, `xrParticles`, `xrSound` (OpenAL Soft + **Google Oboe / AAudio** + OpenSL ES, AudioFocus и пауза потока при сворачивании), `LuaJIT 2.1` (ARM64), `Luabind`, `ODE`, `libsquashfs` (`.db*`, `.sq_*`, `.xdb*`, `.xsq*`), `zstd`, `lz4`, `lzo`, `mimalloc`, `RmlUi 6.2` + `FreeType`.
  - Форвардный **Vulkan 1.3** рендер (265 `.spv` шейдеров) + аппаратный **Pre-Rotation (`preTransform`)**, **Frame Pacing (`VK_GOOGLE_display_timing`)**, **Thermal API / Thermal Guard**, живые **GPU-бейджи апскейлеров**, примятие травы за игроком и автоматический **CPU-фоллбэк BC1–BC7 (`bcdec`)**.
  - Расширенная поддержка современных **OGSR-модов и сборок 2024–2026** (менеджер папок с автоопределением названия и версии, бережная синхронизация `user.ltx`, бэкап сейвов в ZIP, сброс кэша шейдеров, автообновление APK с GitHub).
- **Апскейлеры, генерация кадров и автонастройка под 60 FPS:**
  - Интегрированы апскейлеры и алгоритмы **OptiScaler**, **Magpie**, **FSR**, **XeSS**, **DLSS/NPU-ускорение** с отдельными настройками **качества апскейла** и **разрешения рендера** (отображение реального разрешения).
  - **Генерация кадров (Vulkan Optical Flow / Frame Generation)** + режимы сравнения с Qualcomm/NPU-путями.
  - **Автонастройка графики под 60 FPS:** измеряет реальную нагрузку эффектов на GPU/CPU и подбирает оптимальный профиль без снижения разрешения ниже FullHD.
  - Расширенное меню графики с описанием влияния каждого параметра и его нагрузки на производительность + подробный счётчик FPS/frametime.
- **Тач-управление, геймпад и исправления геймплея:**
  - Три режима управления: встроенный **RmlUi Touch**, классический оверлей с **интерактивным редактором кнопок**, и **геймпад / USB & Bluetooth клавиатура+мышь** с автоматическим **Pointer Capture** — экранные подсказки подстраиваются под активный источник ввода.
  - **Нативная IME-клавиатура** (имена сохранений, метки ПДА, скрипт-диалоги), **вибрация (Haptics)** при стрельбе и уроне, **гироскопическое прицеливание** (Android Gyro + Switch SixAxis & HD Rumble), перетаскивание предметов пальцем в инвентаре, исправленные карта/маркер ПДА, тени, дождь, молнии, тело от 1-го лица и выход из фона без чёрного экрана.

---

### Все поддерживаемые платформы

Подробности по сборке для всех ОС — в [README_MULTIPLATFORM.md](README_MULTIPLATFORM.md).

| Платформа | Архитектура | Рендер | Управление | Релиз / Артефакт |
|---|---|---|---|---|
| **Android 10–16** | `arm64-v8a` | Vulkan 1.3 (нативный + `bcdec`) | Тач + редактор HUD + геймпад + клава/мышь | `ogsr-android-arm64.apk` |
| **macOS 13.3+ (Apple Silicon)** | `arm64` | Vulkan 1.3 → Metal (**MoltenVK**) | Клава/мышь + геймпад | `STALKER-OGSR-macOS-arm64-Tsifrokayf.tar.gz` |
| **iOS / iPadOS 16.4+** | `arm64` | Vulkan 1.3 → Metal (**MoltenVK**) | Тач (RmlUi) + MFi / Xbox / DualSense | `STALKER-OGSR-iOS-arm64-unsigned-Tsifrokayf.ipa` |
| **Linux x86_64** (ПК, Steam Deck, PS4 Linux) | `x86_64` | Vulkan 1.3 (Mesa RADV / NVIDIA) | Клава/мышь + геймпад | `scripts/build_linux.sh` / CI |
| **Linux ARM64** (RPi 5, Orange Pi) | `aarch64` | Vulkan 1.3 (Mesa V3DV / PanVK / NVK) | Клава/мышь + геймпад | `scripts/build_linux.sh` / CI |
| **Nintendo Switch** (Horizon / Atmosphere) | `aarch64` | Vulkan 1.3 (Mesa NVK) | Joy-Con / Pro Controller / Тач | `scripts/build_switch.sh` / CI |
| **Windows x64** | `x86_64` | Vulkan 1.3 | Клава/мышь + геймпад | `Engine.sln` (VS 2022) |

---

### Установка и запуск

> Требуется ваша легальная копия **«S.T.A.L.K.E.R.: Тень Чернобыля» (1.0006)** и/или выбранный мод на базе OGSR. Игровые ресурсы в репозитории не распространяются.

- **Android:**
  1. Скачайте APK из [Releases](https://github.com/Tsifrokayf/STALKER-OGSR-Multiplatform/releases) и установите на телефон.
  2. Скопируйте архивы игры (`gamedata.db0..dbd`, `gamedata/`, `mods/`) в `/sdcard/OGSR/` (или добавьте любую папку со сборкой/модом в менеджере сборок внутри лаунчера).
  3. Выберите пресет или запустите **Автонастройку под 60 FPS** и нажмите **«ЗАПУСТИТЬ OGSR»**.
- **macOS (Apple Silicon):** распакуйте `STALKER-OGSR-macOS-arm64-Tsifrokayf.tar.gz`, положите ресурсы игры в `~/STALKER-OGSR` (или укажите `OGSR_GAME_PATH`) и запустите `STALKER-OGSR.app`.
- **iOS / iPadOS:** установите `.ipa` через **AltStore / SideStore / TrollStore / Sideloadly**, скопируйте ресурсы в приложение **«Файлы» → На iPhone/iPad → S.T.A.L.K.E.R. OGSR**.
- **Linux / Steam Deck / Switch:** см. [README_MULTIPLATFORM.md](README_MULTIPLATFORM.md).
- **Windows x64:** Visual Studio 2022 + Vulkan SDK 1.3+ → `Update_Components.cmd` → `Engine.sln` (`Release | x64`), см. [docs/BUILD_VULKAN.md](docs/BUILD_VULKAN.md).

---

### Сборка из исходников

```bash
# Android ARM64 (зависимости -> libmain.so + libSDL2.so -> подписанный APK)
bash scripts/build_all_android.sh

# macOS Apple Silicon
bash scripts/build_macos.sh

# iOS / iPadOS arm64
bash scripts/fetch_all_deps.sh ios && bash scripts/build_ios.sh

# Linux x86_64 / ARM64
bash scripts/build_linux.sh

# Nintendo Switch (.nro)
bash scripts/build_switch.sh
```

Также доступен готовый облачный CI-пайплайн для GitHub Actions: [ci/build-all-platforms.yml](ci/build-all-platforms.yml).

---

## English

**S.T.A.L.K.E.R. OGSR — Multiplatform Edition** is a native **Vulkan 1.3** cross-platform port of the **OGSR Engine** (*S.T.A.L.K.E.R.: Shadow of Chernobyl* and 2024–2026 OGSR mods) targeting **Android ARM64**, **macOS Apple Silicon**, **iOS/iPadOS**, **Linux x86_64/ARM64 (Steam Deck / PS4 Linux)**, **Nintendo Switch**, and **Windows x64**.

> Dedicated ports for legacy Sony consoles without Vulkan:
> - **PlayStation 3 (Cell PPU + RSX 720p, `.pkg`):** [Tsifrokayf/STALKER-OGSR-PS3](https://github.com/Tsifrokayf/STALKER-OGSR-PS3)
> - **PlayStation Vita (ARMv7 + vitaGL, `.vpk`):** [Tsifrokayf/STALKER-OGSR-Vita](https://github.com/Tsifrokayf/STALKER-OGSR-Vita)

### Highlights

- **Android ARM64 Native Port (`ogsr-android-arm64.apk`):** Vulkan 1.3 forward renderer (264 SPIR-V shaders), automatic `bcdec` BC1–BC7 CPU fallback for mobile GPUs, 16 KB ELF page alignment (Android 15/16), multi-mod/build folder switcher with auto-detected name & version, interactive HUD layout editor, drag-and-drop inventory, input-aware on-screen prompts (Touch / Gamepad / KB+M), and resume/shadow/rain/body fixes.
- **Upscaling, Frame Generation & 60 FPS Auto-Tune:** integrated **OptiScaler**, **Magpie**, **FSR**, **XeSS**, **DLSS/NPU** upscalers with decoupled quality & resolution settings, **Vulkan Optical Flow / NPU Frame Generation**, detailed performance overlay, and automatic 60 FPS hardware tuner (keeping ≥1080p resolution).
- **Apple Silicon, iOS, Linux, Switch & Windows:** shared C++20 codebase powered by **MoltenVK** (macOS/iOS), **Mesa/Vulkan** (Linux/Steam Deck/Switch), and **RmlUi 6.2** HTML/CSS UI.
- **Prebuilt Releases:** ready-to-install `.apk`, `.ipa`, and macOS `.tar.gz` available in [Releases](https://github.com/Tsifrokayf/STALKER-OGSR-Multiplatform/releases).

---

### Автор и благодарности / Author & Credits

- **Автор порта / Port Author:** **Tsifrokayf**
- **Благодарности / Credits:** [babasha](https://github.com/babasha), [lesad710](https://github.com/lesad710), [OGSR Engine Team](https://github.com/OGSR/OGSR-Engine), [OpenXRay](https://github.com/OpenXRay/xray-16), [Anomaly](https://bitbucket.org/anomalymod/xray-monolith), [CoC-Xray](https://github.com/revolucas/CoC-Xray), [RmlUi](https://github.com/mikke89/RmlUi), [OptiScaler](https://github.com/optiscaler/OptiScaler), [Magpie](https://github.com/Blinue/Magpie), [bcdec](https://github.com/iOrange/bcdec), [MoltenVK](https://github.com/KhronosGroup/MoltenVK), [devkitPro](https://devkitpro.org) и [Mesa](https://mesa3d.org).
- **Лицензия / License:** основано на исходниках X-Ray (GSC Game World), распространяется по [LICENSE.md](LICENSE.md) (**только некоммерческое использование / non-commercial use only**). Ресурсы игры в репозитории не распространяются.
