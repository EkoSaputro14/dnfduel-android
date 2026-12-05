# DNF Duel — Native Android Port (Experimental)

> [!NOTE]
> **Experimental / Active Development (`v0.1.0`)**: This port is in early development with debug mode (`android:debuggable="true"`) and diagnostic logging enabled to help track down UE4 boot, `.pak` loading, and rendering issues.

An Android app that runs **your own copy** of **DNF Duel** (Nintendo Switch, Title ID `0100380017D3E000`, target Build ID `7E3B875A3F823346`) natively on arm64 Android devices. The APK contains **no game files or keys**.

## How It Works
- **Native Code Execution (NCE — `runtime/src/nce/`)**: Loads `exefs/main` and `exefs/sdk` from your dump and executes ARM64 code directly on the device CPU, patching only incompatible instructions (`svc`, `TPIDR_EL0`/`TPIDRRO_EL0`, `CNTPCT_EL0`) into runtime stubs.
- **Switch OS HLE (`runtime/src/`)**: High-level emulation of Switch kernel, VAMM virtual memory, filesystem (`nn::fs`), audio (`libopus`), HID input, fiber, and IPC, based on [SwitchGamesRecomp](https://github.com/BelmanteGu/SuperMarioWonderRecomp) (MIT).
- **NVN → Vulkan & Runtime Shader Translation (`runtime/src/nvn/`, `tools/maxwell/spirv_harness/`)**: Translates Switch NVN calls to Vulkan 1.1+ (with custom Adreno/Turnip driver support via `libadrenotools`) and translates UE4 Maxwell shaders to SPIR-V on-the-fly via `libspirvharness.so` (Ryujinx/Ryubing shader translator compiled with .NET 10 NativeAOT), caching translated shaders in `spirv/`.
- **DNF Duel UE4 Glue (`games/dnfduel/`)**: POSIX stdio/fd bridge for Switch mounts (`rom:/`, `save:/`), VAMM hooks, signature-checked UE4 null-guard patches, `.pak` OOB read guards, and pre-rendered movie skip fallback.

## Requirements
- ARM64 Android phone or tablet (**Android 10 / API 29 or newer**, **Vulkan 1.1+**, 8 GB RAM recommended).
- Your own Switch dump of **DNF Duel** (`.xci` or `.nsp`, optional update `.nsp`) and `prod.keys` (plus `title.keys` if required), OR an already-extracted folder containing `exefs/` (`main`, `sdk`) and `romfs/` (`RED/Content/Paks/pakchunk0-Switch.pak`).

## Install & Setup
1. Install `dnfduel.apk` (from GitHub Actions artifacts or a local build) and grant **All files access**.
2. Choose your **Base game** (`.xci`/`.nsp`), optional **Update** (`.nsp`), and **Keys** (`prod.keys`), then press **Prepare the game** — or link an already-extracted game folder directly (zero-copy).
3. Press **Play**. Use **Export logs** on the launcher screen to collect `Download/dnfduel-log.txt` when reporting bugs.

## Building the APK
See `.github/workflows/build-dnfduel.yml` for the automated CI pipeline (JDK 17, .NET 10 SDK, Android NDK 28.2, Build Tools 35, CMake + Ninja).

To allow in-place APK upgrades across CI builds without uninstalling, optionally set the repository secret `DEBUG_KEYSTORE_B64` (base64-encoded `debug.keystore`). If omitted, CI generates a temporary debug keystore.

## License & Credits
- MIT License — see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Based on SwitchGamesRecomp (BelmanteGu), Ryujinx/Ryubing shader translator, and libadrenotools.
- DNF Duel is © NEXON / NEOPLE / Arc System Works / Eighting. Unofficial fan project, not affiliated with any rights holder.
