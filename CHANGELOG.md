# Changelog

All notable changes to **Virtual Display Ultra** are documented in this file.

## [v0.5.3] - 2026-12-27

### Added
- **Phase 3 On-Demand Multi-Touch & Stylus Input** (`input_injector.{h,cpp}`, `Protocol.kt`, `StreamClient.kt`, `MainActivity.kt`):
  - Strictly non-resident Win32 synthetic pointer injection (`CreateSyntheticPointerDevice` for up to 10-finger `PT_TOUCH` and pressure/tilt/hover `PT_PEN`): handles are only created when enabled and immediately destroyed when turned off, paused by Game Guard, or disconnected.
  - Inverse aspect-ratio coordinate mapping aligned with `hdr_converter.cpp`, strictly clamped to the secondary display rectangle so touch/pen input never leaks onto the primary monitor.
  - Android multi-touch (`TouchFrame` `0x31`) and stylus (`StylusBatch` `0x30`, including `historySize` 240Hz sampling, pressure, tilt X/Y, hover, barrel buttons, eraser) over a dedicated bounded control send queue (`PadDisplay-CtrlSend`) with automatic palm rejection in `笔+触控` mode.
  - Anti-cheat Game Guard automatically destroys all synthetic pointer handles while a fullscreen app/game is focused on the primary monitor.
  - PC → Android initial `SessionConfig` sync so existing PC `[Input] Mode` settings take effect immediately on connect; 3-finger quick tap toggles the floating HUD pill when touch/stylus is active.
- **CLI self-test** (`vdu_host.exe --test-input`): verifies `PT_TOUCH` and `PT_PEN` handle creation and clean teardown.

### Fixed
- **Unexpected ADB disconnect self-healing & socket timeout hardening** (`transport.cpp`, `session.cpp`, `gui_main.cpp`):
  - Added 3-second `SO_SNDTIMEO` and `SO_KEEPALIVE` on accepted TCP sockets so `sender_thread` cannot hang indefinitely if `adb.exe` stalls mid-stream.
  - Added automatic retry (with `500 ms` delay) in `SetupAdbReverse()` when re-establishing `27190/27191` right after an ADB daemon restart.
  - Added automatic disconnect recovery in `gui_main.cpp` (up to 5 attempts with `1.2s`/`2.5s` backoff) when an active session drops unexpectedly while USB stays connected.
- **USB auto-launch now verifies installed client app** (`session.{h,cpp}`, `device_profile.{h,cpp}`, `gui_main.cpp`):
  - Only Android devices with `com.paddisplay.client` installed (`pm path com.paddisplay.client`, cached per serial) trigger auto-profiling, virtual display enable, and auto-connect; phones/watches without the client are safely ignored.
  - All ADB commands now target the verified device explicitly via `-s <serial>` for multi-device safety.

## [v0.5.2] - 2026-12-26

### Fixed
- **PC host crash (`ucrtbase.dll 0xc0000409` / `std::terminate`)** (`session.h`, `session.cpp`, `device_profile.cpp`):
  - Fixed `HostSession::Start()` overwriting a joinable `std::thread` (`worker_`) after a previous session exited on its own.
  - Fixed `HostSession::WorkerMain()` calling `Stop()` (which tried to `worker_.join()` on itself!).
  - Stopped detached ADB auto-launch thread from capturing raw `this` pointer; added `CloseAllSockets()`, `try/catch` guards in `WorkerMain()`, and `std::stoul` exception guard in `device_profile.cpp`.
- **Android disconnect crash (`InterruptedException`)** (`StreamClient.kt`): handled `InterruptedException` in `PadDisplay-DecodeDrain` thread when shutting down a session.

## [v0.5.1] - 2026-12-26

### Added
- **「连接副屏自动打开虚拟屏」option** (`gui_main.cpp`): explicit checkbox in both the main GUI and system tray right-click menu (persisted as `[Display] AutoManageVdd=1`, enabled by default).
- **Unified Android Release signing & automated tag releases** (`android/app/build.gradle.kts`, `.github/workflows/ci.yml`, `.github/workflows/release.yml`): CI and local maintainer builds now share the same Release signing certificate (SHA-256 `A9:E9:81:70:2A:66:3E:E8:17:14:C4:73:E0:9B:11:3A:C5:D7:1B:FB:9D:15:32:45:9C:4B:A1:71:8D:EE:5B:4E`), verified via `apksigner`. Pushing a `v*` tag automatically builds, packages, and publishes the GitHub Release ZIP.

### Fixed
- USB auto-connect now automatically enables the virtual display when none is active instead of skipping it (`gui_main.cpp`).
- After enabling the virtual display, `RefreshDisplays(true)` now explicitly switches the capture target to the newly created `[VIRTUAL]` display instead of staying on primary monitor `0` (`gui_main.cpp`).

## [v0.5.0] - 2026-12-26

### Added
- **GitHub Actions CI** (`.github/workflows/ci.yml`): automated builds for Windows PC (`MSVC C++20 Release`) and Android (`JDK 17 / Gradle 8.4 Debug APK`) with uploaded artifacts.
- **Universal Android SoC 3-tier decoder fallback** (`StreamClient.kt`): prefers explicit hardware `.low_latency` decoder, falls back to platform default low-latency, then safe baseline format (Qualcomm / MediaTek / Exynos / Kirin / Tensor).
- **DXGI rotation & aspect-ratio preservation** (`hdr_converter.{h,cpp}`, `capture.{h,cpp}`): handles `DXGI_MODE_ROTATION` (0/90/180/270°) and letterbox/pillarbox scaling with aligned logical cursor coordinates.
- **Multi-display virtual-screen detection** (`capture.cpp`, `session.cpp`, `main.cpp`): detects `MttVDD` via adapter `DeviceString` and monitor `DeviceID` (`MONITOR\MTT1337`), labels `[VIRTUAL]` / `[虚拟副屏]`, and prioritizes virtual displays over physical secondary monitors.
- **Multi-OEM tablet profiling** (`device_profile.cpp`): reads marketing names across Xiaomi, Huawei/Honor, OPPO/OnePlus, vivo/iQOO, Samsung, Lenovo, Pixel, plus `dumpsys media.player` decoder fallback.
- **Verified on NVIDIA RTX 5060 Laptop + Xiaomi Pad 8 Pro (`25091RP04C`, Android 17 / HyperOS 4.0)**: `120.0 fps` locked, `enc = 0.26~0.36 ms`, `c2.qti.hevc.decoder.low_latency` (`8 ms`), `554,000 ms` zero-stutter (`stuck=0`).

### Changed
- **Long GOP (10s) & IDR throttle** (`encoder.cpp`, `StreamClient.kt`): raised `CODECAPI_AVEncMPVGOPSize` from `fps * 2` to `fps * 10` and added `500 ms` cooldown on auto-IDR requests to remove periodic 2-second bitrate spikes.
- **Android UI (`0.5.0-ultra`, `versionCode=5`)**: dynamic refresh-rate chips (supports `144 Hz`), dynamic notch-safe label (removes hardcoded `3200×2092`), dark-mode HDR preset & switch contrast fixes, `sensorLandscape` rotation, app label renamed to `Virtual Display Ultra`, friendly Chinese disconnect messages.
- **Opt-in Windows Startup & clean exit** (`gui_main.cpp`): no longer silently writes `HKCU\...\Run` on first launch; disables active `MttVDD` on full exit when auto-manage is enabled; only resizes virtual displays; discovers Release-bundled `VirtualDisplayUltra*.apk` beside the exe.
- **VDD script compatibility** (`scripts/vdd_control.ps1`): preserves `VirtualDisplayDriver v26.x` nested `<colour>/<cursor>/<logging>` XML schema and avoids hardcoding `ROOT\DISPLAY\0002`.

### Fixed
- Removed hardcoded developer paths (`D:\tool\...`, `d:\1\antigravity\...`) across `session.cpp`, `vdd.cpp`, `scripts/env.ps1`, `scripts/run_mvp.ps1`, and `scripts/probe_env.ps1`.
- Fixed CLI Chinese log truncation/blanks by switching console output to UTF-8 (`main.cpp`).
- Fixed `--test-hdr` ignoring `--output <idx>` (`main.cpp`).
- Fixed GUI resetting user display selection before start and ignoring display dropdown changes while streaming (`gui_main.cpp`).
- Fixed `ROTATE90/ROTATE270` UV mapping inversion verified on a real portrait monitor (`hdr_converter.cpp`).
- Updated default `scripts/package_release.ps1` version to `v0.5.0` and cleaned remaining `PadDisplay` legacy strings.

### Migration Note
- Because `v0.4.0` and `v0.5.0` CI builds use different debug signing keys, uninstall the old `PadDisplay` app before installing `VirtualDisplayUltra-v0.5.0.apk`.

## [v0.4.0] - 2026-12-25
- Initial public release: ADB auto-profiling, 10-bit HDR P010 pipeline, DXGI hardware cursor compositing, USB auto-start, and in-app APK updater (verified on AMD RX 9070 XT + Xiaomi Pad 7 Ultra).
