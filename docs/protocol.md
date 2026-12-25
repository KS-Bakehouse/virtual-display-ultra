# PadDisplay 二进制通信协议规范（v1）

- **单源真相头文件**：[wire_protocol.h](../shared/protocol/wire_protocol.h)
- **字节序**：全协议统一 **Little-Endian（小端序）**
- **结构体对齐**：`#pragma pack(push, 1)`，无隐式填充字节
- **协议版本**：`kProtocolVersion = 1`
- **魔数**：`kProtocolMagic = 0x50445350`（ASCII `"PDSP"`，小端字节序内存为 `50 53 44 50`）

---

## 1. 传输通道与默认端口（ADB Reverse TCP）

| 通道 | 默认端口 | 方向 | 说明 |
| :--- | :--- | :--- | :--- |
| Control + Input | `27190` | 双向 | 握手、`SessionConfig`、`FeatureToggle`、心跳、遥测、手写笔/触控 |
| Video | `27191` | PC → 平板 | `VideoFrameHeader` + 编码码流（+ 可选 HDR10+ 动态元数据） |
| Audio | `27192` | PC → 平板 | `AudioPacketHeader` + Opus/PCM24 载荷（`AudioMode == OFF` 时不发送） |

所有通道均应开启 `TCP_NODELAY`，视频通道采用“拥塞丢旧保新”策略。

---

## 2. 通用包头：`PacketHeader`（16 字节）

每个消息帧均以 16 字节 `PacketHeader` 开头，后接 `payload_size` 字节的载荷。

| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| 0 | `uint32_t` | `magic` | 固定 `0x50445350` |
| 4 | `uint8_t` | `version` | 固定 `1` |
| 5 | `uint8_t` | `msg_type` | 见下表 `MsgType` 枚举 |
| 6 | `uint16_t` | `flags` | 预留通用标志位 |
| 8 | `uint32_t` | `payload_size` | 紧随包头之后的载荷字节总数 |
| 12 | `uint32_t` | `timestamp_us` | 单调微秒时间戳（`mod 2^32`，做差时强制转为 `int32_t` 处理回绕） |

### `MsgType` 枚举值

| 值 | 名称 | 通道 | 方向 | 载荷 |
| :--- | :--- | :--- | :--- | :--- |
| `0x01` | `HelloClient` | Control | 平板 → PC | `HelloClient` (66B) |
| `0x02` | `HelloHost` | Control | PC → 平板 | `HelloHost` (72B) |
| `0x03` | `SessionConfig` | Control | 双向 | `SessionConfig` (28B) |
| `0x04` | `FeatureToggle` | Control | 双向 | `FeatureToggle` (16B) |
| `0x05` | `Heartbeat` | Control | 双向 | `Heartbeat` (8B) |
| `0x06` | `TelemetryStats` | Control | 双向 | `TelemetryStats` (20B) |
| `0x10` | `VideoFrame` | Video | PC → 平板 | `VideoFrameHeader` (48B) + `hdr10plus_meta` + `bitstream` |
| `0x20` | `AudioPacket` | Audio | PC → 平板 | `AudioPacketHeader` (12B) + audio payload |
| `0x30` | `StylusBatch` | Control | 平板 → PC | `StylusBatchHeader` (8B) + `sample_count * StylusSample` (24B) |
| `0x31` | `TouchFrame` | Control | 平板 → PC | `TouchFrameHeader` (8B) + `contact_count * TouchContact` (16B) |

---

## 3. 核心枚举定义

- **`VideoCodec` (`uint8_t`)**：`0=H264_8BIT`, `1=HEVC_8BIT`, `2=HEVC_10BIT`, `3=AV1_8BIT`, `4=AV1_10BIT`
- **`HdrMode` (`uint8_t`)**：`0=SDR`, `1=HDR10_PQ`, `2=HLG`, `3=HDR10_PLUS`
- **`DisplayLayoutMode` (`uint8_t`)**：`0=FULL_BLEED`, `1=NOTCH_SAFE`, `2=PORTRAIT`
- **`AudioMode` (`uint8_t`)**：`0=OFF`（默认，零开销）, `1=TABLET_ONLY`, `2=MIRROR`
- **`AudioFormat` (`uint8_t`)**：`0=OPUS_48K_2P5MS`, `1=PCM_S24_48K`
- **`InputMode` (`uint8_t`)**：`0=OFF`（默认，**非驻留**，PC 不创建句柄）, `1=STYLUS_ONLY`, `2=TOUCH_ONLY`, `3=STYLUS_AND_TOUCH`
- **`ToggleTarget` (`uint8_t`)**：`0=InputMode`, `1=AudioMode`, `2=AudioFormat`, `3=DisplayLayout`, `4=HdrLuminance`, `5=GameGuard`, `6=RequestIdr`, `7=RefreshRate`

---

## 4. 控制与配置消息详情

### 4.1 `HelloClient`（66 字节）
平板连接后发送的首包，汇报面板与系统真实能力：
- 物理像素 `panel_width` / `panel_height`（小米平板 7 Ultra 为 `3200 × 2136`）
- 刘海安全区内边距 `notch_safe_top/bottom/left/right`（来自 `DisplayCutout`）
- `dpi_x` / `dpi_y`、`max_refresh_hz`
- `supported_codecs_mask`、`supported_hdr_mask`、`client_caps_mask`
- `panel_peak_nits`、`panel_max_fall_nits`、`panel_min_nits_x10000`
- `usb_link_speed_mbps`（如 `480` / `5000` / `10000`）
- `android_sdk_int`、`reserved`、`model_name[32]`

### 4.2 `HelloHost`（72 字节）
PC 端回复编码与驱动底座能力：
- `encoder_caps_mask`、`host_caps_mask`、`max_bitrate_mbps`
- `vdd_backend`（`0=None`, `1=SudoVDA`, `2=MttVDD`, `3=PhysicalDummy`）
- `reserved`、`gpu_name[64]`

### 4.3 `HdrLuminanceConfig`（12 字节）
| 字段 | 类型 | 说明 |
| :--- | :--- | :--- |
| `hdr_mode` | `uint8_t` | `HdrMode` 枚举 |
| `reserved` | `uint8_t` | 对齐保留 |
| `max_luminance_nits` | `uint16_t` | 目标峰值激发亮度（如 `600` / `900` / `1600`） |
| `max_fall_nits` | `uint16_t` | 全屏持续平均亮度（如 `400` / `600` / `900`） |
| `min_luminance_x10000` | `uint16_t` | 黑位（如 `5` 表示 `0.0005 nit`） |
| `sdr_white_nits` | `uint16_t` | HDR 模式下 SDR 内容白点亮度（如 `200 nit`） |
| `headroom_x100` | `uint16_t` | Android HDR Headroom 乘 100；`0` 表示自动 `max / sdr_white` |

### 4.4 `SessionConfig`（28 字节）
协商初始会话参数（默认 `audio_mode = OFF`、`input_mode = OFF`、`game_guard_enabled = 1`）。

### 4.5 `FeatureToggle`（16 字节）
运行时**无闪烁热切换**控制包，无需重建视频流连接：
- `target`：要切换的功能项（`ToggleTarget`）
- `value_u8` / `value_u16`：对应枚举或标量值（如 `InputMode`、`AudioMode`、`RefreshRate`）
- `hdr`：当 `target == HdrLuminance` 时生效的 `HdrLuminanceConfig`

### 4.6 `Heartbeat`（8 字节）与 `TelemetryStats`（20 字节）
- `Heartbeat` 用于 RTT 测算与保活。
- `TelemetryStats` 用于性能浮窗展示帧率、码率、编码/传输/解码耗时、丢帧数、当前激活峰值亮度，以及明确指示 `input_active`（PC 合成指针句柄是否存活）与 `audio_active`。

---

## 5. 媒体与输入消息详情

### 5.1 `VideoFrameHeader`（48 字节）
载荷布局：`VideoFrameHeader (48B)` + `hdr10plus_meta (hdr10plus_meta_size B)` + `bitstream (bitstream_size B)`。
- `frame_flags`：`bit0=IDR`, `bit1=HasStaticHdr`, `bit2=HasDynamicHdr10Plus`, `bit3=StaticSharpRefresh`
- 内含 24 字节 `HdrStaticMetadata`（CIE 1931 原色/白点 ×50000、显示最大/最小亮度、MaxCLL、MaxFALL），与 CTA-861 及 Android `KEY_HDR_STATIC_INFO` 一一对应。

### 5.2 `AudioPacketHeader`（12 字节）
仅当 `AudioMode != OFF` 时发送。包含 `seq`、`sample_rate`（48000）、`frame_samples`（如 120 对应 2.5ms）、`channels`（2）、`format`。

### 5.3 `StylusBatchHeader`（8 字节）+ `StylusSample`（24 字节/点）
仅当 `InputMode` 为 `STYLUS_ONLY` 或 `STYLUS_AND_TOUCH` 时发送。支持把同一 VSync 周期内 `MotionEvent.historySize` 累积的多个 **240Hz** 手写笔采样点一次批量回传：
- `delta_us`：相对包头 `timestamp_us` 的微秒偏移
- `norm_x` / `norm_y`：归一化坐标 `[0.0, 1.0]`
- `pressure_16`：`[0, 65535]`（PC 端映射 Windows Ink `0..1024`）
- `tilt_x_deg` / `tilt_y_deg`：`[-90, 90]`
- `buttons`：`bit0=Barrel1`, `bit1=Barrel2`, `bit2=InvertedEraser`
- `tool_type`：`1=Stylus`, `2=Eraser`
- `action`：`0=HoverEnter`, `1=HoverMove`, `2=HoverExit`, `3=Down`, `4=Move`, `5=Up`, `6=Cancel`

### 5.4 `TouchFrameHeader`（8 字节）+ `TouchContact`（16 字节/点）
仅当 `InputMode` 为 `TOUCH_ONLY` 或 `STYLUS_AND_TOUCH` 时发送。支持多点触控上报。
