# Virtual Display Ultra

低延迟、支持 **自动设备扫描匹配（按设备锁定配置）**、**原生 10-bit HDR (P010)**、**最高 144Hz / 250~300 Mbps** 的通用 **Windows 11 → Android USB 有线副屏系统**。

> 已实测跑通硬件矩阵：
> - **Windows 11 + AMD Radeon RX 9070 XT → 小米平板 7 Ultra (`25032RP42C`)**：`3200×2136 @ 120Hz`、`HDR10 P010 10-bit`、`USB 3.2 Gen 2 (10+ Gbps)`、`250 Mbps CBR`、稳态单帧编码 **`5.75 ms`**。
> - **Windows 11 Build 26300 + NVIDIA RTX 5060 Laptop（双显卡 + 双实体屏 + `MttVDD 26.12.3`）→ 小米 Pad 8 Pro (`25091RP04C`, Android 17 / HyperOS 4.0)**：`120.0 fps` 稳锁、`enc = 0.26~0.36 ms`、自动启用 `c2.qti.hevc.decoder.low_latency`（平均解码 **`8 ms`**）、`P010 10-bit` 自检 `2.60 ms (1080×1920)` / `4.19 ms (2560×1440)`、3 屏自动优先锁定 `[VIRTUAL]`、累计 `554,000 ms` 零卡顿。

## 核心特性

1. **通用设备自动扫描与配置锁定（Universal Auto-Profiling）**
   - 接入任意主流 Android 平板/手机（小米、华为/荣耀、OPPO/一加、vivo/iQOO、三星、联想、Pixel 等）并开启 USB 调试（ADB）后，PC 端自动读取：
     - 品牌/型号（多品牌 `getprop` 兼容）、物理分辨率、刘海/挖孔安全边距、真实最高刷新率（`60 / 90 / 120 / 144 Hz`）、HDR 能力（`HDR10 / HLG`）、硬件解码能力（`HEVC / AV1`，含 `dumpsys media.player` 兜底）。
     - 通过 Win32 USB 控制器底层 `IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2` 实时检测物理 USB 协商速率：
       - `USB 3.2 Gen 2 (10+ Gbps)` → 推荐 **`250 Mbps`**（高分高刷） / `200 Mbps`
       - `USB 3.2 Gen 1 (5 Gbps)` → 推荐 **`180 Mbps`** / `140 Mbps`
       - `USB 2.0 (480 Mbps)` → 推荐 **`60 Mbps`**
     - 扫描结果按设备序列号写入本地 `profiles.ini`（`Locked=1`），再次插入同一台设备时秒速套用固定配置。

2. **真实 10-bit HDR、旋转/等比与低延迟管线**
   - **DXGI FP16 scRGB** 桌面采集 + **HLSL 5.0 Compute Shader** 零拷贝转换（`NV12 BT.709` 或 `P010 BT.2020 PQ / HLG`），内置 **DXGI 旋转校正（0/90/180/270°）与等比留黑边**（防止竖屏倒置与 16:9→3:2 拉伸）。
   - **DXGI 硬件光标捕获 + HLSL 着色器直合**：同时兼容 SDR 与 HDR，按逻辑坐标精准对齐。
   - **Media Foundation 硬件编码**：支持 **AMD (`AMDh265Encoder`)** 与 **NVIDIA (`NVIDIA HEVC Encoder MFT`)** 原生 `P010-10bit` / `AV1 10-bit` 与 `NV12` 安全回退；采用 **10 秒长 GOP** + 自动 IDR 500ms 节流，消除周期性 2 秒码率毛刺。
   - **全 SoC 三级硬解兜底**：Android 端按「显式 `.low_latency` 硬解 → 系统默认低延迟 → 基础安全格式」三级回退，覆盖高通、天玑、Exynos、麒麟与 Tensor；支持 `sensorLandscape` 左右倒置自适应。
   - **多屏智能选屏与热切换**：通过适配器名与 `MONITOR\MTT1337` 自动识别并优先锁定虚拟屏，下拉框标注 `[VIRTUAL]` / `[虚拟副屏]`，支持启动前选屏与运行中热切换重连。
   - **双端 HDR 亮度联动**：手动设定峰值亮度（`300~1600 nit`）、全屏持续亮度（`200~900 nit`）、SDR 白点（`80~400 nit`），防止 SDR 流被误套用 HDR 导致过曝。

3. **克制与无感使用体验**
   - **开机自启动（默认关闭、勾选开启）+ 系统托盘驻留 + 单实例防多开**。
   - **彻底退出自动清理虚拟屏**：开启「自动管理虚拟副屏」时，退出软件自动禁用活跃的 `MttVDD`。
   - **插上 USB 自动开启副屏**：监听 `WM_DEVICECHANGE` 插拔事件，自动 `adb reverse`、唤醒平板并拉起直连。
   - **Android 端内一键更新**：支持 HyperOS 绕过 `INSTALL_FAILED_USER_RESTRICTED`，推送 APK 后在 App 内一键更新。

4. **安全与内核反作弊兼容**
   - 不开启 `testsigning`、不关闭 Secure Boot / HVCI、不加载未签名内核驱动、不 Hook 任何游戏进程。
   - 仅使用官方 SignPath 签名用户态 UMDF 虚拟显示器驱动（`MttVDD`）。
   - **声音**与**手写笔/触控**均提供独立开关，默认彻底关闭（零线程、零句柄、零带宽开销）。

## 快速开始

### 1. 准备 ADB（首次使用）
Release 包未内嵌第三方 `adb.exe`。请下载 Google 官方 [Platform-Tools](https://developer.android.com/tools/releases/platform-tools)，将 `adb.exe`、`AdbWinApi.dll`、`AdbWinUsbApi.dll` 放到与 `VirtualDisplayUltra.exe` 同目录（或加入系统 `PATH`）。

### 2. 安装虚拟副屏驱动（首次使用）
从 [VirtualDrivers/Virtual-Display-Driver Releases](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases) 获取官方 SignPath 签名版驱动并创建 `Root\MttVDD` 设备节点（支持 `v25.x` 及 `v26.x` `<colour>/<cursor>/<logging>` XML 结构；注意 `SDR10bit` 与 `HDRPlus` 不可同时为 `true`）。也可参考 [scripts/install_vdd.ps1](scripts/install_vdd.ps1) 进行配置。

### 3. 安装 Android 客户端
1. 平板开启 **开发者选项 → USB 调试**，用支持数据传输的 USB 3.x 线连接电脑。
2. 安装 Release 包内的 `VirtualDisplayUltra-v0.5.0.apk`（若澎湃 OS 拦截 `adb install`，可在 `VirtualDisplayUltra.exe` 中点击 **「安装/推送 APK」** 推送到 `Download` 目录并配合 App 内更新使用）。
3. **从 `v0.4.0` 升级提醒**：因跨环境调试签名不同，请先卸载旧版 `PadDisplay` 后再安装 `VirtualDisplayUltra-v0.5.0.apk`。

### 4. 启动 PC 端
运行 `VirtualDisplayUltra.exe`：
- 首次插入设备会自动扫描并锁定该设备的分辨率、刷新率与 USB 最佳码率（也可随时手动点 **「扫描并固定设备配置」** 重新扫描）。
- 如需开启 HDR：
  1. 在 Windows **设置 → 系统 → 显示** 中选中 **虚拟副屏**，打开 **使用 HDR**。
  2. 在 `VirtualDisplayUltra.exe` 中把「HDR 标准」切换为 **`HDR10 (ST.2084 PQ)`** 并点击 **「应用 HDR / 亮度」**。

### 常用窗口快捷键
- `Win + Shift + ← / →`：把当前活动窗口在主屏和副屏之间移动。
- `Alt + Tab` 后接 `Win + Shift + ← / →`：把副屏指定窗口拉回主屏。
- `Win + P` → 选「仅电脑屏幕」：一键把副屏所有窗口收回主屏。

## 目录结构

| 路径 | 说明 |
| :--- | :--- |
| [pc/](pc/) | Windows C++20 主控、DXGI 采集、HLSL HDR/旋转/等比/光标合成、MF 硬件编码与设备自动扫描 |
| [android/](android/) | Android Kotlin 低延迟 `MediaCodec` 客户端（三级硬解兜底）与 App 内更新器 |
| [shared/protocol/](shared/protocol/) | PC 与 Android 共享的二进制协议规范 `wire_protocol.h` |
| [scripts/](scripts/) | 环境探测、VDD 控制（兼容 v25/v26 XML）、安装与 Release 打包脚本 |
| [docs/](docs/) | 架构设计与二进制通信协议文档 |
| [.github/workflows/ci.yml](.github/workflows/ci.yml) | GitHub Actions CI：自动编译 Windows Release 与 Android Debug APK |

## 从源码构建

### PC 端（Windows + Visual Studio / CMake）
```powershell
cmake -S pc -B pc/build -A x64
cmake --build pc/build --config Release --parallel
```
生成：`pc/build/Release/VirtualDisplayUltra.exe`（GUI）与 `pc/build/Release/vdu_host.exe`（CLI，支持 `--list`、`--scan-profile`、`--test-hdr`、`--output <idx>`）。

### Android 端（JDK 17 + Android SDK 34 + Gradle 8.4）
```powershell
cd android
gradle assembleDebug
```

> 推送到 GitHub 分支或 `main` 后，GitHub Actions CI 会自动完成上述双端构建并上传 Artifacts，无需本地重装编译环境。

### 统一 Release 签名（解决多人/CI 更新签名冲突）
- 项目 CI（[ci.yml](.github/workflows/ci.yml) 与 [release.yml](.github/workflows/release.yml)）已接入统一的正式签名密钥（通过仓库 Secrets `ANDROID_KEYSTORE_BASE64` 等注入，密钥绝不入库）。
- 推送 `v*` tag（如 `v0.5.1`）即可自动编译双端、签名并发布包含 ZIP 包的 GitHub Release。
- 从旧版随机 `debug.keystore` 升级到统一签名正式包时，**只需卸载旧 App 一次**；此后所有官方 CI 与 Release 版本均可在 App 内直接覆盖更新。
- 本地维护者可将密钥信息写入 `android/keystore.properties`（已被 `.gitignore` 忽略）以便本地 `gradle assembleRelease` 与 CI 保持同一签名；外部 Fork PR 无 Secrets 时会自动回退到 Debug 签名以保证编译通过。

## License

[MIT](LICENSE)
