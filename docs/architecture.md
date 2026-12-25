# PadDisplay 系统架构设计文档

> 版本：v1.0  
> 目标主机：Windows 11（Build 26300+） / AMD Radeon RX 9070 XT（RDNA 4）  
> 目标副屏：小米平板 7 Ultra（`25032RP42C`，玄戒 O1，Android 15 / HyperOS 2+）

---

## 1. 目标硬件与能力基线

### 1.1 PC 主机端
- **操作系统**：Windows 11 专业版（Build 26300+），开启 Secure Boot 与 HVCI，**禁止** `testsigning`。
- **显卡与编码器**：AMD Radeon RX 9070 XT（RDNA 4 / VCN 媒体引擎）
  - **硬件编码能力**：支持超低延迟 `HEVC 10-bit (P010 / Main10)` 与 `AV1 10-bit (P010)`。
  - **已知硬件边界**：AMD VCN 硬件编码器（与绝大多数移动 SoC 硬解器一样）原生仅支持 **4:2:0** 色度抽样，不支持原生硬件 4:4:4。
  - **补偿设计**：在 USB 3.2 Gen 2 高带宽下将码率拉升至 **100~250 Mbps**；对代码/文档等静止画面（静止超过 ~100ms），支持触发高码率静态锐化刷新帧（`StaticSharpRefresh` 标记），改善细小彩色文字边缘。

### 1.2 平板端（小米平板 7 Ultra / `25032RP42C`，代号 `jinghu`）— 实机探针数据
- **SoC / GPU**：小米自研 **玄戒 O1 (XRING O1, 3nm)** + ARM Immortalis-G925 MC16。
- **系统底层**：**Android 17 (SDK 37) / HyperOS OS4.0**（完整支持 `COLOR_MODE_HDR`、`setDesiredHdrHeadroom()`、`Surface.setFrameRate()`）。
- **屏幕规格（实测）**：
  - 14 英寸 **3:2 OLED**（M9 发光材料，双微腔），**顶部居中带小刘海**（横屏实测刘海高 **43 px** / 宽 **290 px**，四角圆角半径 `70 px`）。
  - 物理分辨率：**3200 × 2136 (3.2K)**，密度 `360`（实测 `274.84 × 275.53 dpi`）。
  - **避刘海安全区精确分辨率（YUV 4:2:0 偶数对齐）**：**3200 × 2092**。
  - 刷新率模式：`120Hz (modeId=1)`、`90Hz (modeId=2)`、`60Hz (modeId=3)`，全部支持 `supportedHdrTypes = [1, 2, 3, 4]`（Dolby Vision / HDR10 / HLG / HDR10+）。
  - **关键实测发现 — 默认 HDR 亮度上限保守**：HAL `HdrCapabilities` 默认仅上报 `mMaxLuminance = 420.0 nit`、`mMaxAverageLuminance = 210.16 nit`、`mMinLuminance = 0.323 nit`。这直接证实了 Phase 2 必须通过用户可调激发亮度 + `COLOR_MODE_HDR` + `setDesiredHdrHeadroom()` + `KEY_HDR_STATIC_INFO` 覆盖，才能真正激发 M9 OLED 面板的 **900 nit 全局 / 1600 nit 峰值**物理亮度。
- **硬件视频解码器（实测）**：
  - `c2.xring.hevc.decoder`：`Main10`、`Main10HDR10`、`Main10HDR10Plus`（支持 `feature-low-latency`）。
  - `c2.xring.av1.decoder`：`Main10`、`Main10HDR10`、`Main10HDRPlus`（支持 `feature-low-latency`）。
- **连接接口**：**USB Type-C (USB 3.2 Gen 2, 10 Gbps)**，支持 DP-Out（不支持 DP-In）。
  - *线材与工具注意*：部分高功率快充线内部仅为 USB 2.0（480 Mbps），需使用 USB 3.2（5Gbps/10Gbps）数据线；另外 SuperDisplay 自带旧版 `adb (v40)`，运行 PadDisplay 的 `adb (v41)` 隧道前应先退出 SuperDisplay 避免版本互踢。
- **本机已复用工具链（`D:\tool\`）**：
  - PC：`D:\tool\vs-buildtools`（MSVC `14.44.35207` + CMake + Ninja）+ Windows 11 SDK `10.0.26100.0`。
  - Android：`D:\tool\jdk-17`、`D:\tool\android-sdk`（`platform-tools`、`build-tools/34.0.0`、`platforms/android-34`）、本地缓存 Gradle 8.4。
  - **下载策略**：所有构建脚本显式清空代理环境变量并强制走阿里云国内镜像站（`maven.aliyun.com`）。
- **音频**：8 扬声器系统（4 低音 + 4 中高音，大音腔）。
- **手写笔**：小米焦点触控笔（8192 级压感）/ Pro（16384 级压感），**240Hz 笔采样率**，支持侧锋倾角、悬停预览、笔身侧键。

---

## 2. 系统总体架构

```text
┌────────────────────────────────────────────────────────────────────────────┐
│                           Windows 11 PC Host (pc/)                         │
│                                                                            │
│  [控制面板 / 托盘 UI]                                                      │
│   • 屏幕布局：满屏 3200×2136 / 避刘海安全区 / 竖屏                        │
│   • HDR 与亮度：SDR / HDR10 / HLG / HDR10+，Peak/MaxFALL nit 设定         │
│   • 音频开关：OFF（零开销）/ TABLET_ONLY / MIRROR + Opus/PCM24            │
│   • 输入开关：OFF（不创建句柄）/ STYLUS / TOUCH / 两者 + 游戏保护         │
│                                                                            │
│  ┌─────────────────────┐  ┌──────────────────────────┐  ┌───────────────┐  │
│  │ 虚拟屏管理 (路线 2)  │  │ 视频采集与 HDR 编码管线   │  │ 按需外设子系统 │  │
│  │ 已签名 IddCx 1.10+   │→ │ DXGI OutputDuplication   │  │               │  │
│  │ (SudoVDA / VDD)     │  │ (FP16 scRGB, 仅副屏)     │  │ 音频(可关闭)： │  │
│  │ 动态模式 & 亮度配置  │  │ HLSL Compute Shader      │  │ WASAPI/虚拟声卡│  │
│  └─────────────────────┘  │ scRGB → NV12 / P010      │  │ Opus/PCM24    │  │
│                           │ + HDR10+ 动态直方图统计   │  │               │  │
│                           │ AMD AMF 低延迟硬编        │  │ 输入(非常驻)： │  │
│                           │ (HEVC10 / AV1 10-bit)    │  │ SyntheticPtr  │  │
│                           └─────────────┬────────────┘  │ (副屏边界钳位) │  │
│                                         │               └───────▲───────┘  │
│             shared/protocol/wire_protocol.h (TCP 3 独立通道)     │          │
└─────────────────────────────────────────┼────────────────────────┼─────────┘
                                          ▼ USB 3.2 Gen 2          │
┌─────────────────────────────────────────┼────────────────────────┼─────────┐
│                    Android Client (android/, Kotlin + NDK C++)   │         │
│  ┌──────────────────────────────────────┴───────────┐  ┌─────────┴──────┐  │
│  │ AMediaCodec 硬解 (KEY_LOW_LATENCY)               │  │ 按需输入采集器  │  │
│  │ SurfaceView (禁用 TextureView)                   │  │ (OFF 时停采集)  │  │
│  │ Android 15 COLOR_MODE_HDR + setDesiredHdrHeadroom│  │ 240Hz 历史点    │  │
│  │ 锁 120Hz (preferredDisplayModeId + setFrameRate) │  │ 压感/倾角/悬停  │  │
│  │ Oboe (AAudio 低延迟，OFF 时完全释放流)            │  │ 防误触滤波      │  │
│  └──────────────────────────────────────────────────┘  └────────────────┘  │
└────────────────────────────────────────────────────────────────────────────┘
```

---

## 3. 纯软件虚拟屏底座（路线 2）与内核反作弊安全红线

用户在连接 SuperDisplay 时运行《英雄联盟》等反作弊游戏无异常，原因在于 SuperDisplay 采用的是**微软正式签名的用户态（UMDF / `WUDFRd.sys`）IddCx 虚拟显示器驱动**。本项目采用相同等级的安全路线，并立下 **3 条绝对红线**：

1. **绝不开启 Windows `testsigning`（测试签名模式）**，绝不关闭 Secure Boot 或 HVCI（内核隔离/内存完整性）。
2. **绝不安装自编译未过微软 WHQL 的内核驱动**；虚拟显示器底座复用正规签名的开源用户态 **IddCx 1.10+** 驱动（如 `SudoVDA` 或新版 `VirtualDrivers/Virtual-Display-Driver`），并在断开连接时支持卸载/禁用虚拟屏输出以恢复单屏拓扑。
3. **绝不 Hook / 注入任何游戏进程**；抓屏严格使用 Windows 官方 `IDXGIOutput5::DuplicateOutput1` 且**仅绑定副屏 `IDXGIOutput`**；输入注入通过独立开关控制并严格钳位在副屏坐标矩形内。

### 3.1 显示布局模式
- **`FULL_BLEED`（真·满屏模式）**：注册并请求 `3200 × 2136 @ 120Hz`，Android 端设置 `LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS` 铺满包含刘海在内的整块面板。
- **`NOTCH_SAFE`（避刘海安全区模式）**：根据 Android 上报的 `safeInsetTop`（顶部刘海像素高度）动态计算安全高度（`3200 × (2136 - safeInsetTop) @ 120Hz`），保证 Windows 标题栏、浏览器标签页与菜单栏不被刘海遮挡。
- **`PORTRAIT`（竖屏模式）**：`2136 × 3200 @ 120Hz`（或扣安全区后尺寸），随旋转状态同步切换。

---

## 4. 视频采集、多标准 HDR 与激发亮度双端闭环

### 4.1 零拷贝采集与 HLSL 转换管线
1. **源端采集**：通过 `IDXGIOutput5::DuplicateOutput1` 采集目标副屏桌面纹理：
   - SDR 模式优先 `DXGI_FORMAT_B8G8R8A8_UNORM`。
   - HDR 模式强制 `DXGI_FORMAT_R16G16B16A16_FLOAT`（16-bit FP16 scRGB，保留完整广色域与高于 1.0 的高亮线性值）。
2. **GPU HLSL Compute Shader 转换**（全程留在 RX 9070 XT 显存内，零 CPU 拷贝）：
   - **SDR**：scRGB/BGRA → BT.709 `NV12`。
   - **HDR10 (`HDR10_PQ`)**：BT.709/scRGB 矩阵转 BT.2020 → 按目标 `max_luminance_nits` 软裁剪/映射 → ST.2084 PQ 曲线量化 → `P010`（10-bit 4:2:0）。
   - **HLG (`HLG`)**：BT.2020 转换 → ARIB STD-B67 HLG 曲线量化 → `P010`，输出对应 VUI 传递特性。
   - **HDR10+ (`HDR10_PLUS`)**：在 Compute Shader 中同步执行亮度直方图/百分位归约，逐帧计算 `MaxSCL` 与分布曲线，生成 **SMPTE ST 2094-40 动态元数据载荷**随帧下发。
3. **关于 Dolby Vision / HDR Vivid 的边界说明**：
   - 杜比视界与 HDR Vivid 属于闭源商业授权标准，自研编码器无法合法生成官方私有码流；但通过可自定义激发亮度的 **HDR10 (PQ) + HLG + HDR10+（动态元数据）**，可完整跑满小米平板 7 Ultra 这块 M9 OLED 屏的 **10-bit 色深、P3/BT.2020 广色域与 900/1600 nit 物理激发亮度**。

### 4.2 双端激发亮度（nit）同步闭环
用户可在 PC 或平板端调节目标 `max_luminance_nits`（如日常办公护眼 `400~600 nit`，影音/创作 `900~1600 nit`）、`max_fall_nits`（如 `900 nit`）与 `sdr_white_nits`（如 `200 nit`），系统通过热控制包 `FeatureToggle` 同步更新 4 个环节：
1. **Windows 虚拟屏元数据**：与虚拟屏的 CTA-861 HDR 静态元数据块 / MHC2 ICC 校准配置保持一致，让 Windows 桌面和游戏按目标亮度做原生 Tone Mapping。
2. **HLSL Shader**：更新高亮压缩/裁剪上限，防止过曝或灰蒙。
3. **码流与帧头**：实时更新 `VideoFrameHeader.static_hdr`（含 Mastering Display、MaxCLL、MaxFALL）及编码器 SEI。
4. **Android 15 端激发亮度渲染**：
   - 渲染容器**强制使用 `SurfaceView`**（严禁使用 `TextureView`，防止系统合成器降级为 SDR）。
   - 设置 `window.colorMode = ActivityInfo.COLOR_MODE_HDR`。
   - 将 `KEY_HDR_STATIC_INFO`（及 HDR10+ 的 `KEY_HDR10_PLUS_INFO`）喂给 `AMediaCodec`。
   - 在 Android 15 上调用 **`setDesiredHdrHeadroom()`** 按 `max_luminance_nits / sdr_white_nits` 向 SurfaceFlinger 申请足额 HDR Headroom，精准激发 OLED 亮度上限。

### 4.3 AMD AMF 低延迟编码参数
- 编码器：`HEVC Main10 (P010)` 为默认主力，`AV1 Main10 (P010)` 为可选（待 Step 2 真机探针确认玄戒 O1 AV1 低延迟硬解稳定性）。
- 低延迟配置：
  - `Usage = ULTRA_LOW_LATENCY`
  - **禁用 B 帧**（`MaxNumRefFrames = 1~2`）
  - 开启 **Intra-Refresh** 减少瞬时大 I 帧对 USB 队列的冲击
  - 码率控制：`CBR` 或 `LCVBR`（100~250 Mbps 可调）

---

## 5. USB 3.2 Gen 2 传输层

### 5.1 Phase 1：ADB Reverse TCP（默认起步，免写 USB 驱动）
通过 3 条独立的本地 TCP 转发通道隔离流量，全部开启 `TCP_NODELAY`，避免队头阻塞：
- **控制与输入通道**（`tcp:27190`）：握手、热切换 `FeatureToggle`、心跳、遥测、手写笔/触控包。
- **视频通道**（`tcp:27191`）：单向 PC → 平板，大发送缓冲区；编码端检测到拥塞时执行 **丢旧保新**（跳至最新帧并请求 IDR/Intra-Refresh），绝不堆积延迟。
- **音频通道**（`tcp:27192`）：单向 PC → 平板；**仅当 `AudioMode != OFF` 时激活**。

### 5.2 USB 速率降级检测
- 握手阶段上报/读取 `usb_link_speed_mbps`。
- 若检测到仅协商在 **USB 2.0 (480 Mbps)**，UI 弹出明显提醒（检查是否误用快充线或插在主板 USB 2.0 口），并自动将安全码率上限降至 ~120 Mbps 以防卡顿。

### 5.3 Phase 2 演进预留
- 可选增加 **USB NCM/RNDIS + UDP** 传输后端（控制面仍用 ADB 自动发现与拉起，视频/音频/高频输入改走无队头阻塞的 UDP）。

---

## 6. 音频子系统（独立开关，可彻底关闭）

提供 3 档运行模式，通过 `FeatureToggle(ToggleTarget::AudioMode)` 热切换：
1. **`OFF`（关闭）**：完全停止 Windows WASAPI / 虚拟声卡采集线程、关闭音频编码器、不发送任何 USB 音频包，Android 端关闭并释放 `Oboe` 输出流。**零 CPU / 零带宽开销。**
2. **`TABLET_ONLY`（仅平板发声）**：将系统输出定向到虚拟音频端点（电脑静音，平板 8 扬声器独享），断开连接时**自动恢复原默认播放设备**。
3. **`MIRROR`（同步发声）**：保留电脑原声卡发声，同时通过 WASAPI Loopback 镜像到平板。

编码格式支持 2 档：
- **`OPUS_48K_2P5MS`**：48kHz 立体声，2.5ms 帧长，极低延迟。
- **`PCM_S24_48K`**：无损 48kHz / 24-bit 原始 PCM 直传（仅占 ~2.3 Mbps，适合 USB 3.2 下释放 8 扬声器素质）。

---

## 7. 手写笔与触控子系统（明确独立开关、严禁常驻！）

根据用户明确要求，手写笔与触控功能是**可按需开启/关闭的独立模块**，绝不允许默认强制常驻系统。

### 7.1 四档运行模式（`InputMode`）
- **`OFF`（默认 / 完全关闭）**
- **`STYLUS_ONLY`（仅手写笔，屏蔽手指触控）**
- **`TOUCH_ONLY`（仅手指触控）**
- **`STYLUS_AND_TOUCH`（手写笔 + 触控，内置防误触）**

### 7.2 严格的非驻留生命周期
- 当处于 **`OFF`** 状态时：
  - **PC 端**：**绝不调用** `CreateSyntheticPointerDevice`；若从开启态切换至关闭态，**立即调用 `DestroySyntheticPointerDevice()` 彻底销毁设备句柄**，并通过 `TelemetryStats.input_active = 0` 向客户端确认。
  - **Android 端**：禁用输入采样转发线程，**不向控制通道发送任何手写笔或触控数据包**。
- 当用户主动切换至开启态时：
  - **PC 端**：按需创建 `PT_PEN`（及/或 `PT_TOUCH`）合成指针句柄；所有注入坐标**强制映射到副屏虚拟显示器的桌面矩形并做严格边界钳位**，绝不越界到主屏。
  - **Android 端**：
    - 完整读取 `MotionEvent.historySize` 中的所有历史采样点，按批次打包（`StylusBatchHeader` + `StylusSample[]`），保留焦点触控笔 **240Hz** 原始采样率。
    - 上报亚像素归一化坐标 `(norm_x, norm_y)`、压感（`0..65535`，PC 端映射 Windows Ink `0..1024`）、倾角（`AXIS_TILT` + `AXIS_ORIENTATION` → `tilt_x_deg / tilt_y_deg`）、悬停（`ACTION_HOVER_MOVE`）、橡皮擦与笔身侧键。
    - 在 `STYLUS_AND_TOUCH` 模式下，检测到手写笔悬停或接触时自动抑制手指误触。

### 7.3 游戏保护模式（`game_guard_enabled`）
- 当开启游戏保护且检测到主屏出现全屏独占/无边框全屏游戏进程（或用户手动点击“游戏模式”）时，PC 端**自动暂停并销毁合成指针设备句柄**（仅保留只读 HDR 副屏画面显示），从根本上避免反作弊系统对输入注入句柄的任何误判。

---

## 8. 工程目录与里程碑

```text
d:\1\antigravity\Display\
├── docs/
│   ├── architecture.md       # 本文档
│   └── protocol.md           # 二进制通信协议 v1 规范
├── shared/
│   └── protocol/
│       └── wire_protocol.h   # 双端共享 C++20 packed 协议头
├── scripts/
│   └── probe_env.ps1         # 只读本机环境与平板 ADB 探针
├── pc/                       # Windows 11 主机端（CMake + MSVC C++20 + D3D11/AMF）
└── android/                  # Android 平板端（Gradle + Kotlin + NDK C++20 + Oboe）
```

1. **Step 1**：仓库骨架、架构与协议规范、共享头文件、只读探针脚本。
2. **Step 2**：安装最小命令行编译工具链 + 执行小米平板 7 Ultra 真机只读探针（确认实际刘海像素、硬解 Profile、HDR 能力与 USB 协商速率）。
3. **Phase 1 (MVP)**：`3200×2136 @ 120Hz` USB 3.2 低延迟副屏闭环（含满屏 / 避刘海切换）。
4. **Phase 2**：FP16 scRGB + HLSL HDR10 / HLG / HDR10+ + 双端激发亮度（nit）闭环控制。
5. **Phase 3**：非驻留手写笔/触控开关 + 240Hz 压感/倾角/悬停注入 + 游戏保护模式。
6. **Phase 4**：音频三模式开关（Opus / 无损 PCM 24-bit）+ 热插拔自动连接 + 性能浮窗。
