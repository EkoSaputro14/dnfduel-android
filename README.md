# DNF Duel — Native Android Port (`arm64-v8a`)

> [!NOTE]
> **Active Development (`v0.2.0`)**: Runs Nintendo Switch **DNF Duel** natively on ARM64 Android using Native Code Execution (NCE), Switch OS HLE, and runtime NVN → Vulkan + Maxwell → SPIR-V translation. Diagnostic logging (`nx.log`) remains enabled to assist compatibility testing across devices.
>
> **Legal Notice**: This repository and its release APKs contain **no game assets, copyrighted Switch binaries, or decryption keys**. You must supply your own legal Nintendo Switch dump and console keys.

---

## Supported Game Versions & DLC

| Version | Update Title / Tag | `main` Build ID | Status | Notes |
|---|---|---|---|---|
| **Base + Update 1.0.1** | `v131072` | `7E3B875A3F823346` | Supported | 16 base roster characters |
| **Base + Update 1.8.1** | `v655360` | `96C3649FD053BFC7` | **Supported (Recommended)** | Full balance patches + all **5 Season Pass DLC characters** |

All 5 Season Pass DLC unlockers (`0100380017D3F001`–`005`: **Spectre**, **Brawler**, **Battle Mage**, **Monk**, **Nen Master**) are supported via the built-in **DLC (`.nsp`)** importer when running Update **1.8.1**.

---

## Key Features

- **Native Code Execution (NCE — `runtime/src/nce/`)**: Executes ARM64 game code natively on Android CPU, patching incompatible system instructions (`svc`, `TPIDR_EL0`/`TPIDRRO_EL0`, `CNTPCT_EL0`) to runtime HLE stubs.
- **Switch OS HLE (`runtime/src/`)**: High-level emulation of Switch kernel, VAMM virtual memory, filesystem (`nn::fs`), `aoc:u` add-on content mounts, HID input, fiber scheduling, and `libopus` audio.
- **NVN → Vulkan & Runtime Maxwell Shader Translation (`runtime/src/nvn/`, `tools/maxwell/spirv_harness/`)**: Translates NVN graphics calls to Vulkan 1.1+ and compiles Maxwell shaders to SPIR-V on the fly via `libspirvharness.so` (Ryujinx/Ryubing shader translator on .NET 10 NativeAOT), caching compiled shaders in `spirv/` and pipelines in `pipelines_*.bin`. Supports custom Adreno/Turnip GPU drivers through `libadrenotools`.
- **Direct In-Place Base + Update NSP (BKTR) Mounting**: Stream decrypted RomFS and ExeFS directly from Base + Update `.nsp` files stored on internal storage or microSD without extracting ~8.5 GB of unpacked files.
- **Native DLC (`.nsp`) Importer**: Dedicated **DLC (`.nsp`)** section in the Android Launcher (`Import` folder or `.nsp` files + `Manage`), automatically discovering `prod.keys`/`title.keys` in the selected folder.
- **Granular UE4 & Vulkan Graphics Controls**: Independent **Character Quality (3D)** and **Environment / Stage Quality** toggles, Render Scale (`50%–150%`), ArcSys `UREDScreenPercentageManager` clamp override (prevents forced 480×270 battle downscaling), FSR 1.0 sharpening, 30/60 FPS cap, and per-feature toggles (Shadows, AA, Textures, Effects, Post-Processing, Bloom, Motion Blur).
- **Controls, Saves & Mods**: Interactive on-screen touch layout editor (`ControlsEditor`), Nintendo / Xbox gamepad mapping, ZIP/folder save import & export, and non-destructive `mods/` RomFS/ExeFS overrides.

---

## System Requirements

| Requirement | Minimum / Recommended |
|---|---|
| **Architecture** | ARM64 (`arm64-v8a`) |
| **Android Version** | Android 10 (API 29) or newer (tested on Android 12 / API 31) |
| **Graphics API** | Vulkan 1.1+ (Adreno 6xx/7xx or compatible Vulkan 1.1+ GPU) |
| **Memory (RAM)** | 6 GB minimum, **8 GB+ RAM** recommended |
| **Storage (Option A — Direct NSP)** | Keep Base `.nsp` (~6.1 GB) + Update `.nsp` (~1.8 GB) in place (internal or microSD); ~100 MB free in `/sdcard/DNF Duel/` for shader/pipeline cache & DLC metadata |
| **Storage (Option B — Extracted)** | ~9 GB free internal storage if extracting Base + Update RomFS |
| **Required User Files** | Your own Switch **Base** dump (`.nsp`/`.xci`), **Update 1.8.1** or **1.0.1** (`.nsp`), optional **DLC** (`.nsp`), `prod.keys` (and `title.keys` if required) |

---

## Setup Guide for Android Devices

### Step 1 — Install the APK & Grant Permissions

1. Download **`dnfduel-v0.2.0-arm64.apk`** from [GitHub Releases](https://github.com/EkoSaputro14/dnfduel-android/releases) and install it on your Android device.
2. Open **DNF Duel** once and grant **All files access** (`MANAGE_EXTERNAL_STORAGE`) when prompted. This allows the app to read/write `/sdcard/DNF Duel/` (settings, saves, shader caches, DLC mounts) and access `.nsp`/`.xci` dumps on internal storage or microSD.

### Step 2 — Provide Game Data (Choose One Method)

#### Option A — Direct In-Place Base + Update NSP (Recommended, Zero Extraction)

Ideal for devices with limited free internal storage or dumps stored on a microSD card (saves ~8.5 GB vs full extraction):

1. Place your **Base `.nsp`**, **Update `1.8.1` `.nsp`**, **`prod.keys`**, and **`title.keys`** (if needed) in one folder (for example `/storage/<SD-CARD-ID>/dnfdueldlc/` or `/sdcard/Switch/DNFDuel/`).
2. Open **DNF Duel** once so `/sdcard/DNF Duel/config.txt` is initialized, then append these four lines to `/sdcard/DNF Duel/config.txt` matching your exact file paths (note: some Update 1.8.1 filenames contain Unicode `꞉` U+A789 instead of ASCII `:` — check the exact filename):
   ```ini
   NX_GAME_NSP=/storage/<SD-CARD-ID>/dnfdueldlc/DNF Duel [0100380017D3E000][USA][v0].nsp
   NX_UPDATE_NSP=/storage/<SD-CARD-ID>/dnfdueldlc/DNF Duel꞉ Who's Next [0100380017D3E800][v655360][1.8.1][UPD].nsp
   NX_KEYS=/storage/<SD-CARD-ID>/dnfdueldlc/prod.keys
   NX_TITLE_KEYS=/storage/<SD-CARD-ID>/dnfdueldlc/title.keys
   ```
   *(Optional via ADB from PC to avoid typos: verify each path with `ls -l` before saving `config.txt`.)*
3. Reopen the **DNF Duel** Launcher. The top status line will show **`Data ready (direct NSP): ...`** and the **Play** button becomes active immediately.

#### Option B — On-Device Full Import (Requires ~9 GB Free Internal Storage)

1. Tap **Base game (.xci / .nsp)** → select your Base dump.
2. Tap **Update (.nsp, optional)** → select Update `1.8.1` (or `1.0.1`).
3. Tap **Keys (prod.keys)** → select `prod.keys` (and `title.keys` if your dump uses title-key crypto).
4. Tap **Prepare the game** to decrypt and extract merged `exefs/` and `extract/romfs/` into `/sdcard/DNF Duel/`.

#### Option C — Pre-Extracted Folder (Zero-Copy)

1. Copy a pre-extracted folder containing `exefs/` (`main`, `sdk`) and `romfs/` (`RED/Content/Paks/pakchunk0-Switch.pak`) to your device.
2. In the Launcher, tap **Extracted files** and pick that folder (saved into `/sdcard/DNF Duel/paths.txt`).

### Step 3 — Import Season Pass DLCs (Requires Update 1.8.1)

1. Scroll to **DLC (.nsp)** in the Launcher and tap **Import**.
2. Choose **Pick folder** (e.g., the folder containing your DLC `.nsp` files + `prod.keys`) or **Pick .nsp files** (after selecting `prod.keys`).
3. Wait a few seconds; the row will display **`DLC (.nsp): 5 active (1, 2, 3, 4, 5)`**. Unlocker data is written to `/sdcard/DNF Duel/aoc/1` through `/sdcard/DNF Duel/aoc/5` (~1.5 KB total).

### Step 4 — Recommended Graphics Settings

First boot and first entry into a new stage compile and cache Vulkan pipelines (`spirv/` and `pipelines_*.bin`), so brief loading pauses are normal on the first run and disappear once cached.

| Setting | Mid-Range SoC (e.g. Snapdragon 7xx / Adreno 618) | Flagship SoC (Snapdragon 8xx+) | Notes |
|---|---|---|---|
| **Resolution** | `720p` | `720p` or `1080p` | `720p` (`NX_HANDHELD=1`) cuts fill-rate & VRAM pressure significantly |
| **Render Scale** | `85%` | `100%` | Kept crisp by `UREDScreenPercentageManager` clamp override |
| **Dynamic Resolution** | `Off` (`0`) | `Off` (`0`) | Prevents automatic 480×270 downscaling in combat |
| **Character Quality (3D)** | `High` (`2`) | `High` (`2`) | Keeps 3D fighters sharp (`SkeletalMeshLODBias=0`, high material quality) |
| **Environment Quality** | `Very Low` (`0`) or `Low` (`1`) | `Medium` (`2`) or `High` (`3`) | Reduces heavy background stage geometry independently of characters |
| **Textures** | `High` (`2`) | `High` / `Very High` (`2`–`3`) | Minimal FPS cost if 8 GB RAM is available |
| **Shadows / AA / Effects / PP / Bloom / Blur** | `Off` (`0`) | `Low`–`Medium` as desired | Keeping these `0` maximizes stable 60 FPS on mid-range GPUs |
| **FSR 1.0 Upscaling** | `On` (`Sharpness 0.2`) | Optional | Restores edge sharpness cleanly at `85%` Render Scale |
| **GPU Driver** | **System driver** (or tested Turnip) | System or compatible Turnip | Use **Remove driver** in Launcher if a custom Turnip ZIP causes black screen or crash |

---

## Tested Devices

| Device | Model / Codename | SoC & GPU | RAM & OS | GPU Driver | Game Version & Mode | Result & Measured Performance |
|---|---|---|---|---|---|---|
| **POCO X3 NFC** *(Primary Reference)* | `M2007J20CG` (`surya`) | Qualcomm Snapdragon 732G (`SM7150`) / Adreno 618 (Vulkan 1.1) | 8 GB (`7.8 GB`) / Android 12 (API 31) | System Adreno (`0x801f6000`) | **v1.0.1** (`7E3B875A3F823346`) & **v1.8.1** (`96C3649FD053BFC7`) + **5 DLCs** via **Direct Base + Update NSP** on microSD | **Playable** — Direct BKTR mount works smoothly off microSD; **58.6–60 FPS** in menus & UI (`replay ~2.3–2.6 ms`), playable 3D battle with `720p`, `85%` Render Scale, Character `High`, Environment `Very Low`, FSR `0.2`; all 5 DLC characters verified in-game. |

> Tested on your own Android device? Open an issue or pull request adding your device model, SoC/GPU, driver version, Android OS, tested build (`1.0.1` / `1.8.1`), and `Export logs` summary.

---

## Troubleshooting

- **Missing files / Play button asks to pick Base game even after editing `config.txt`**: Check `/sdcard/DNF Duel/config.txt` for exact spelling on `NX_GAME_NSP`, `NX_UPDATE_NSP`, `NX_KEYS`, and `NX_TITLE_KEYS`, and make sure **All files access** permission is granted. Watch out for special Unicode characters such as `꞉` (`U+A789`) in release filenames.
- **DLC characters do not appear on Character Select**: DNF Duel **requires Update 1.8.1 (`v655360`)** for Season Pass DLCs (`aoc/1..5`). Update `1.0.1` only includes the 16 base characters even when `aoc` folders are mounted.
- **Crash or visual corruption with custom Turnip driver**: Tap **Remove driver** in the Launcher to revert cleanly to the device's system Vulkan driver.
- **Collecting Logs for Bug Reports**: Tap **Export logs** in the Launcher to generate `/sdcard/Download/dnfduel-log.txt` (includes `nx.log` and `logcat`). Attach that file when reporting issues.

---

## Building from Source

Automated builds run on pushes to `main` via [`.github/workflows/build-dnfduel.yml`](.github/workflows/build-dnfduel.yml) (JDK 17, .NET 10 SDK NativeAOT for `libspirvharness.so`, Android NDK 28.2, Build Tools 35, CMake + Ninja).

- Optional repository secret `DEBUG_KEYSTORE_B64` (base64-encoded `debug.keystore`) keeps a consistent signing key across CI builds so APKs can upgrade in place without uninstalling. If omitted, CI generates a temporary debug keystore.

---

## License & Credits

- Licensed under the **MIT License** — see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Built on [SwitchGamesRecomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp) (BelmanteGu), Ryujinx / Ryubing shader translator, and `libadrenotools`.
- *DNF Duel* is © NEXON KOREA CORP & NEOPLE CORP / Arc System Works / Eighting. This is an unofficial fan compatibility project and is not affiliated with any rights holder.
