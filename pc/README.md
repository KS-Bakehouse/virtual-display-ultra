# PadDisplay PC Host (`pc/`)

计划技术栈：**Windows 11 / CMake + MSVC C++20 / Direct3D 11 + DXGI 1.6 + HLSL / AMD AMF SDK / WASAPI + Opus**。

## 规划模块
- `display/`：已签名用户态 IddCx 1.10+ 虚拟屏管理（满屏 / 避刘海 / 竖屏，动态亮度元数据同步）。
- `capture/`：`IDXGIOutput5::DuplicateOutput1`（仅绑定副屏 Output，支持 `R16G16B16A16_FLOAT` scRGB）。
- `color_hdr/`：HLSL Compute Shader（scRGB → NV12 / P010，HDR10 PQ / HLG / HDR10+ 动态元数据归约）。
- `encoder/`：AMD AMF 超低延迟硬编封装（HEVC 10-bit / AV1 10-bit）。
- `transport/`：ADB Reverse TCP 三通道服务端（共享 `../shared/protocol/wire_protocol.h`）。
- `audio/`：可彻底关闭的音频采集与编码模块（`OFF` / `TABLET_ONLY` / `MIRROR`；Opus / PCM24）。
- `input/`：**严格非驻留**的 `CreateSyntheticPointerDevice` 管理器（`OFF` 时不创建或立即销毁句柄，副屏坐标钳位，游戏保护联动）。
- `ui/`：轻量控制面板 / 托盘与实时性能遥测。
