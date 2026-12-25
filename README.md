# Virtual Display Ultra

低延迟、支持 **自动设备扫描匹配（按设备锁定配置）**、**原生 10-bit HDR (P010)**、**最高 144Hz / 250~300 Mbps** 的通用 **Windows 11 → Android USB 有线副屏系统**。

> 已在 **Windows 11 + AMD Radeon RX 9070 XT → 小米平板 7 Ultra (`25032RP42C`)** 上实测跑通：`3200×2136 @ 120Hz`、`HDR10 P010 10-bit`、`USB 3.2 Gen 2 (10+ Gbps)`、`250 Mbps CBR`、稳态单帧编码 **`5.75 ms`**。

## 核心特性

1. **通用设备自动扫描与配置锁定（Universal Auto-Profiling）**
   - 接入任意 Android 平板/手机并开启 USB 调试（ADB）后，PC 端通过 **「扫描屏幕性能并自动匹配（按设备固定）」** 开关或 **「扫描并固定设备配置」** 按钮：
     - 读取设备品牌/型号、物理分辨率、刘海/挖孔安全边距、最高刷新率（`60 / 90 / 120 / 144 Hz`）、HDR 能力（`HDR10 / HLG`）、硬件解码能力（`HEVC / AV1`）。
     - 通过 Win32 USB 控制器底层 `IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2` 实时检测物理 USB 接口协商速率：
       - `USB 3.2 Gen 2 (10+ Gbps)` → 推荐 **`250 Mbps`**（高分高刷） / `200 Mbps`
       - `USB 3.2 Gen 1 (5 Gbps)` → 推荐 **`180 Mbps`** / `140 Mbps`
       - `USB 2.0 (480 Mbps)` → 推荐 **`60 Mbps`**
     - 扫描结果按设备序列号写入本地 `profiles.ini`（`Locked=1`），以后再次插入同一台设备时直接秒速套用固定配置，不重复扫描。

2. **真实 10-bit HDR 与高码率低延迟管线**
   - **DXGI FP16 scRGB** 桌面采集 + **HLSL 5.0 Compute Shader** 零拷贝转换（`NV12 BT.709` 或 `P010 BT.2020 PQ / HLG`）。
   - **DXGI 硬件光标捕获 + HLSL 着色器直合**：同时兼容 SDR 与 HDR，支持彩色透明、反色与单色光标（如文字 I 型光标）。
   - **Media Foundation 硬件编码**：自动启用 `AMDh265Encoder P010-10bit`（HEVC Main10），并支持 `AV1 10-bit` 备选与 `NV12` 安全回退。
   - **恒定帧率（Forced CFR）**：QPC + 高精度 Waitable Timer + 独立高优先级发送线程。
   - **双端 HDR 亮度联动**：支持手动设定峰值亮度（`300~1600 nit`）、全屏持续亮度（`200~900 nit`）、SDR 白点（`80~400 nit`），并严格防止 SDR 流被误套用 HDR 导致过曝。

3. **极致无感使用体验**
   - **开机自启动 + 系统托盘驻留 + 单实例防多开**。
   - **插上 USB 自动开启副屏**：监听 `WM_DEVICECHANGE` USB 插拔事件，自动建立 `adb reverse` 端口转发、唤醒平板并拉起直连。
   - **Android 端内一键更新**：支持 HyperOS 澎湃 OS 绕过 `INSTALL_FAILED_USER_RESTRICTED`，推送 APK 后在 App 内一键更新。

4. **克制与内核反作弊兼容**
   - 不开启 `testsigning`、不关闭 Secure Boot / HVCI、不加载未签名内核驱动、不 Hook 任何游戏进程。
   - 仅使用官方签名用户态 UMDF 虚拟显示器驱动（`MttVDD`）。
   - **声音**与**手写笔/触控**均提供独立开关，默认彻底关闭（零线程、零句柄、零带宽开销）。

## 快速开始

### 1. 安装虚拟副屏驱动（首次使用）
以管理员身份运行 [scripts/install_vdd.ps1](scripts/install_vdd.ps1)（或使用官方 SignPath 签名的 Virtual Display Driver v25.7.23+，注意 `SDR10bit` 与 `HDRPlus` 不可同时为 `true`）。

### 2. 安装 Android 客户端
1. 平板开启 **开发者选项 → USB 调试**，用支持数据传输的 USB 3.x 线连接电脑主板。
2. 安装 Release 包内的 `VirtualDisplayUltra-v0.4.0.apk`（若澎湃 OS 拦截 `adb install`，可在 `VirtualDisplayUltra.exe` 中点击 **「安装/推送 APK」** 推送到 `Download` 目录并配合 App 内更新使用）。

### 3. 启动 PC 端
运行 `VirtualDisplayUltra.exe`：
- 首次插入设备会自动扫描并锁定该设备的分辨率、刷新率与 USB 最佳码率（也可随时手动点 **「扫描并固定设备配置」** 重新扫描）。
- 如需开启 HDR：
  1. 在 Windows **设置 → 系统 → 显示** 中选中 **2 号虚拟屏**，打开 **使用 HDR**。
  2. 在 `VirtualDisplayUltra.exe` 中把「HDR 标准」切换为 **`HDR10 (ST.2084 PQ)`** 并点击 **「应用 HDR / 亮度」**。

### 常用窗口快捷键
- `Win + Shift + ← / →`：把当前活动窗口在主屏和副屏之间移动。
- `Alt + Tab` 后接 `Win + Shift + ← / →`：把副屏指定窗口拉回主屏。
- `Win + P` → 选「仅电脑屏幕」：一键把副屏所有窗口收回主屏。

## 目录结构

| 路径 | 说明 |
| :--- | :--- |
| [pc/](pc/) | Windows C++20 主控、DXGI 采集、HLSL HDR/光标合成、MF 硬件编码与设备自动扫描 |
| [android/](android/) | Android Kotlin 低延迟 `MediaCodec` 客户端与 App 内更新器 |
| [shared/protocol/](shared/protocol/) | PC 与 Android 共享的二进制协议规范 `wire_protocol.h` |
| [scripts/](scripts/) | 环境探测、VDD 控制、安装与 Release 打包脚本 |
| [docs/](docs/) | 架构设计与二进制通信协议文档 |

## 从源码构建

### PC 端（Windows 11 + VS Build Tools 2022 + CMake + Ninja）
```powershell
cmd /c '"D:\tool\vs-buildtools\VC\Auxiliary\Build\vcvars64.bat" && cmake -S pc -B pc/build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build pc/build --config Release'
```
生成：`pc/build/VirtualDisplayUltra.exe`（GUI）与 `pc/build/vdu_host.exe`（CLI，支持 `--list`、`--scan-profile`、`--test-hdr`）。

### Android 端（JDK 17 + Android SDK 34 + Gradle 8.4）
```powershell
cd android
gradle assembleDebug
```

### 打包 Release ZIP
```powershell
powershell -ExecutionPolicy Bypass -File scripts\package_release.ps1
```

## License

[MIT](LICENSE)
