# PadDisplay Android Client (`android/`)

计划技术栈：**Android API 35 (Android 15) / Gradle + Kotlin + NDK C++20 (`AMediaCodec` + `Oboe`)**。

## 规划模块
- `transport/`：ADB Reverse 本地端口客户端（三独立 Socket，共享 `../shared/protocol/wire_protocol.h`）。
- `display/`：
  - `SurfaceView`（禁用 `TextureView`）低延迟渲染容器。
  - `preferredDisplayModeId` + `Surface.setFrameRate(120f)` 强锁 120Hz。
  - `window.colorMode = COLOR_MODE_HDR` + `KEY_HDR_STATIC_INFO` / `KEY_HDR10_PLUS_INFO` + `setDesiredHdrHeadroom()` 精准激发亮度。
  - 满屏穿透刘海 / 避刘海安全区切换。
- `decoder/`：`AMediaCodec`（`KEY_LOW_LATENCY`）硬解 HEVC 10-bit / AV1 10-bit。
- `audio/`：`Oboe (AAudio LowLatency)` 播放引擎；当 `AudioMode == OFF` 时完全释放音频流。
- `input/`：独立开关的手写笔/触控采集器（`OFF` 时停止采样与发包；开启时读取 240Hz `MotionEvent.historySize`、压感、倾角、悬停、侧键并防误触）。
