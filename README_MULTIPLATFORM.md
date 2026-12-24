# S.T.A.L.K.E.R. OGSR Engine — Multiplatform Vulkan Port

**Автор порта:** `Tsifrokayf`  
**Благодарности и соавторы:** `babasha` (OGSR-2 Vulkan / Linux / Switch / Android база), `lesad710` (Android исследования и адаптация), `OGSR Engine Team` (исходный движок OGSR).

---

## Поддерживаемые платформы

| Платформа | Архитектура | Рендер | Управление | Артефакт |
|---|---|---|---|---|
| **Android 10+** | `arm64-v8a` | Vulkan 1.3 (нативный) | Тач + геймпад + клава/мышь | `STALKER-OGSR-Android-arm64-*.apk` |
| **macOS 13.3+ (Apple Silicon)** | `arm64` | Vulkan 1.3 -> Metal (**MoltenVK**) | Клава/мышь + геймпад | `STALKER-OGSR-macOS-arm64-*.tar.gz` |
| **iOS / iPadOS 16.4+** | `arm64` | Vulkan 1.3 -> Metal (**MoltenVK**) | Тач (RmlUi) + MFi/Xbox/DualSense | `STALKER-OGSR-iOS-arm64-unsigned-*.ipa` |
| **Linux x86_64** (ПК, **Steam Deck**, **PS4 Linux**) | `x86_64` | Vulkan 1.3 (Mesa RADV / NVIDIA) | Клава/мышь + Steam Deck / DualShock 4 | `STALKER-OGSR-Linux-x86_64-*.tar.gz` |
| **Linux ARM64** (RPi 5, Orange Pi, Switch Linux) | `aarch64` | Vulkan 1.3 (Mesa V3DV / PanVK / NVK) | Клава/мышь + геймпад | `STALKER-OGSR-Linux-aarch64-*.tar.gz` |
| **Nintendo Switch** (Horizon OS / Atmosphere) | `aarch64` | Vulkan 1.3 (Mesa NVK) | Joy-Con / Pro Controller / Тач | `STALKER-OGSR-Switch-*.zip` |

> **Порты для PlayStation 3 и PlayStation Vita:**  
> Так как PS3 (Cell PPU Big-Endian + NVIDIA RSX, 209 МБ XDR + 234 МБ GDDR3) и PS Vita (ARMv7 + `vitaGL`, 512 МБ RAM) не поддерживают Vulkan 1.3, для них созданы отдельные нативные порты с собственными рендерерами:
> - **PlayStation 3 (`xrRenderRSX` 720p, `.pkg`):** https://github.com/Tsifrokayf/STALKER-OGSR-PS3
> - **PlayStation Vita (`xrRenderVitaGL`, `.vpk`):** https://github.com/Tsifrokayf/STALKER-OGSR-Vita
> - На PS4 движок запускается через **PS4 Linux (Linux x86_64 + Mesa RADV Vulkan)**.

---

## Куда класть файлы игры (`gamedata.db*`, `gamedata/`, `fsgame.ltx`)

- **Android:** любая папка в корне хранилища (например `/sdcard/STALKER_OGSR` или `/sdcard/OGSR`), переключайте моды и сборки прямо в лаунчере приложения.
- **macOS (Apple Silicon):** распакуйте `STALKER-OGSR.app` и положите файлы игры либо в `~/STALKER-OGSR`, либо рядом с `.app`, либо передайте `OGSR_GAME_PATH=/путь/к/игре`.
- **iOS / iPadOS:** установите `.ipa` через **AltStore / SideStore / TrollStore / Sideloadly**. Приложение включает `UIFileSharingEnabled`: откройте приложение **«Файлы» (Files) → На iPhone/iPad → S.T.A.L.K.E.R. OGSR** и скопируйте туда `gamedata.db*` и папку `gamedata/` (шейдеры и тач-интерфейс распакуются туда автоматически при первом запуске).
- **Linux (ПК / Steam Deck / PS4 Linux):** распакуйте архив и запустите `./run_ogsr.sh` из папки с игрой (или с `OGSR_GAME_PATH=/путь/к/игре ./run_ogsr.sh`).
- **Nintendo Switch:** распакуйте на SD-карту в `sdmc:/switch/ogsr/`, скопируйте туда файлы игры и запускайте через **Title Override** (удерживая `R` при запуске любой игры, чтобы выделилась полная память).

---

## Сборка из исходников

```bash
# 1. macOS Apple Silicon (нужен Xcode + brew install ninja cmake molten-vk vulkan-headers vulkan-loader sdl2 openal-soft)
bash scripts/build_macos.sh

# 2. iOS / iPadOS arm64 (нужен Xcode + iPhoneOS SDK)
bash scripts/fetch_all_deps.sh ios
bash scripts/build_ios.sh

# 3. Linux x86_64 / ARM64 (Ubuntu/Debian/SteamOS)
bash scripts/build_linux.sh

# 4. Nintendo Switch (.nro, внутри devkitPro / devkitA64)
bash scripts/build_switch.sh
```

---

## Облачная сборка всех платформ в GitHub Actions (не занимает диск Mac!)

Готовый CI-пайплайн лежит в [`ci/build-all-platforms.yml`](ci/build-all-platforms.yml). Чтобы включить автоматическую облачную сборку сразу для всех 6 платформ прямо на серверах GitHub:

```bash
gh auth refresh -s workflow
mkdir -p .github/workflows
cp ci/build-all-platforms.yml .github/workflows/build-all-platforms.yml
git add .github/workflows/build-all-platforms.yml
git commit -m "Enable multiplatform GitHub Actions CI"
git push
```

После этого зайдите в **Actions → Build All Platforms → Run workflow** (или запушьте тег `v2.1`) — GitHub сам соберёт Linux x86_64, Linux ARM64, macOS, iOS, Android и Nintendo Switch и прикрепит всё к GitHub Releases.
