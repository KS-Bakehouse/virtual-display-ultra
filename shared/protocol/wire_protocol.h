#pragma once

// PadDisplay Binary Wire Protocol v1
// Shared single-source-of-truth header for Windows PC Host (pc/) and Android NDK (android/).
// All multi-byte fields are Little-Endian. All structs are 1-byte packed with compile-time size checks.

#include <cstdint>

namespace paddisplay::proto {

constexpr uint32_t kProtocolMagic = 0x50445350u; // ASCII "PDSP"
constexpr uint8_t kProtocolVersion = 1u;

constexpr uint16_t kDefaultControlPort = 27190u;
constexpr uint16_t kDefaultVideoPort = 27191u;
constexpr uint16_t kDefaultAudioPort = 27192u;

enum class MsgType : uint8_t {
    HelloClient = 0x01,
    HelloHost = 0x02,
    SessionConfig = 0x03,
    FeatureToggle = 0x04,
    Heartbeat = 0x05,
    TelemetryStats = 0x06,

    VideoFrame = 0x10,
    AudioPacket = 0x20,

    StylusBatch = 0x30,
    TouchFrame = 0x31,
};

enum class VideoCodec : uint8_t {
    H264_8Bit = 0,
    Hevc_8Bit = 1,
    Hevc_10Bit = 2,
    Av1_8Bit = 3,
    Av1_10Bit = 4,
};

enum class HdrMode : uint8_t {
    Sdr = 0,
    Hdr10Pq = 1,
    Hlg = 2,
    Hdr10Plus = 3,
};

enum class DisplayLayoutMode : uint8_t {
    FullBleed = 0,
    NotchSafe = 1,
    Portrait = 2,
};

enum class AudioMode : uint8_t {
    Off = 0,         // Default: zero capture thread, zero USB audio packets
    TabletOnly = 1,  // Route PC audio to tablet speakers (restore on disconnect)
    Mirror = 2,      // WASAPI loopback mirror to tablet while keeping PC output
};

enum class AudioFormat : uint8_t {
    Opus48k2p5ms = 0,
    PcmS24_48k = 1,
};

enum class InputMode : uint8_t {
    Off = 0,             // Default: STRICTLY non-resident; no SyntheticPointerDevice handle on PC
    StylusOnly = 1,      // Pen only, fingers ignored
    TouchOnly = 2,       // Touch only
    StylusAndTouch = 3,  // Both with palm rejection
};

enum class ToggleTarget : uint8_t {
    InputMode = 0,
    AudioMode = 1,
    AudioFormat = 2,
    DisplayLayout = 3,
    HdrLuminance = 4,
    GameGuard = 5,
    RequestIdr = 6,
    RefreshRate = 7,
};

enum class VddBackend : uint8_t {
    None = 0,
    SudoVda = 1,
    MttVdd = 2,
    PhysicalDummy = 3,
};

enum CodecMask : uint16_t {
    kCodecH264 = 1u << 0,
    kCodecHevc8 = 1u << 1,
    kCodecHevc10 = 1u << 2,
    kCodecAv1_8 = 1u << 3,
    kCodecAv1_10 = 1u << 4,
};

enum HdrMask : uint16_t {
    kHdr10 = 1u << 0,
    kHdrHlg = 1u << 1,
    kHdr10Plus = 1u << 2,
    kHdrDolbyVision = 1u << 3,
};

enum ClientCapsMask : uint16_t {
    kClientCapDesiredHdrHeadroom = 1u << 0,
    kClientCapOboeAAudio = 1u << 1,
    kClientCapStylusHover = 1u << 2,
    kClientCapStylusTilt = 1u << 3,
    kClientCapStylusPressure = 1u << 4,
};

enum HostCapsMask : uint16_t {
    kHostCapIddCx110 = 1u << 0,
    kHostCapFp16ScRgb = 1u << 1,
    kHostCapSyntheticPen = 1u << 2,
    kHostCapGameGuard = 1u << 3,
    kHostCapPcm24Bit = 1u << 4,
    kHostCapOpus = 1u << 5,
};

enum VideoFrameFlags : uint8_t {
    kVideoFlagIdr = 1u << 0,
    kVideoFlagHasStaticHdr = 1u << 1,
    kVideoFlagHasDynamicHdr10Plus = 1u << 2,
    kVideoFlagStaticSharpRefresh = 1u << 3,
};

enum StylusButtonMask : uint16_t {
    kStylusBtnBarrel1 = 1u << 0,
    kStylusBtnBarrel2 = 1u << 1,
    kStylusBtnInvertedEraser = 1u << 2,
};

enum class StylusToolType : uint8_t {
    Stylus = 1,
    Eraser = 2,
};

enum class StylusAction : uint8_t {
    HoverEnter = 0,
    HoverMove = 1,
    HoverExit = 2,
    Down = 3,
    Move = 4,
    Up = 5,
    Cancel = 6,
};

enum class TouchAction : uint8_t {
    Down = 0,
    Move = 1,
    Up = 2,
    Cancel = 3,
};

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic;        // kProtocolMagic
    uint8_t version;       // kProtocolVersion
    uint8_t msg_type;      // MsgType
    uint16_t flags;        // General flags
    uint32_t payload_size; // Bytes following this header
    uint32_t timestamp_us; // Monotonic microseconds (mod 2^32)
};
static_assert(sizeof(PacketHeader) == 16, "PacketHeader must be 16 bytes");

struct HelloClient {
    uint16_t panel_width;
    uint16_t panel_height;
    uint16_t notch_safe_top;
    uint16_t notch_safe_bottom;
    uint16_t notch_safe_left;
    uint16_t notch_safe_right;
    uint16_t dpi_x;
    uint16_t dpi_y;
    uint16_t max_refresh_hz;
    uint16_t supported_codecs_mask; // CodecMask
    uint16_t supported_hdr_mask;    // HdrMask
    uint16_t panel_peak_nits;
    uint16_t panel_max_fall_nits;
    uint16_t panel_min_nits_x10000; // e.g. 5 = 0.0005 nit
    uint16_t usb_link_speed_mbps;   // 480 / 5000 / 10000
    uint16_t client_caps_mask;      // ClientCapsMask
    uint8_t android_sdk_int;
    uint8_t reserved;
    char model_name[32];
};
static_assert(sizeof(HelloClient) == 66, "HelloClient must be 66 bytes");

struct HelloHost {
    uint16_t encoder_caps_mask; // CodecMask
    uint16_t host_caps_mask;    // HostCapsMask
    uint16_t max_bitrate_mbps;
    uint8_t vdd_backend;        // VddBackend
    uint8_t reserved;
    char gpu_name[64];
};
static_assert(sizeof(HelloHost) == 72, "HelloHost must be 72 bytes");

struct HdrLuminanceConfig {
    uint8_t hdr_mode;              // HdrMode
    uint8_t reserved;
    uint16_t max_luminance_nits;   // e.g. 600 / 900 / 1600
    uint16_t max_fall_nits;        // e.g. 400 / 600 / 900
    uint16_t min_luminance_x10000; // e.g. 5 = 0.0005 nit
    uint16_t sdr_white_nits;       // e.g. 200 nit
    uint16_t headroom_x100;        // e.g. 160 = 1.60x; 0 = auto
};
static_assert(sizeof(HdrLuminanceConfig) == 12, "HdrLuminanceConfig must be 12 bytes");

struct SessionConfig {
    uint16_t width;
    uint16_t height;
    uint16_t refresh_hz;
    uint16_t bitrate_mbps;
    uint8_t codec;              // VideoCodec
    uint8_t layout_mode;        // DisplayLayoutMode
    uint8_t audio_mode;         // AudioMode (default Off)
    uint8_t audio_format;       // AudioFormat
    uint8_t input_mode;         // InputMode (default Off, non-resident)
    uint8_t game_guard_enabled; // 1 = auto pause/destroy pointer during fullscreen games
    uint8_t portrait_rotation;  // 0=0, 1=90, 2=180, 3=270
    uint8_t reserved;
    HdrLuminanceConfig hdr;
};
static_assert(sizeof(SessionConfig) == 28, "SessionConfig must be 28 bytes");

struct FeatureToggle {
    uint8_t target;         // ToggleTarget
    uint8_t value_u8;
    uint16_t value_u16;
    HdrLuminanceConfig hdr; // Valid when target == ToggleTarget::HdrLuminance
};
static_assert(sizeof(FeatureToggle) == 16, "FeatureToggle must be 16 bytes");

struct Heartbeat {
    uint32_t seq;
    uint32_t echo_timestamp_us;
};
static_assert(sizeof(Heartbeat) == 8, "Heartbeat must be 8 bytes");

struct TelemetryStats {
    uint32_t frame_id;
    uint16_t fps_x10;             // 1200 = 120.0 fps
    uint16_t bitrate_kbps_div100; // 0.1 Mbps units
    uint16_t encode_us_div10;
    uint16_t transport_us_div10;
    uint16_t decode_us_div10;
    uint16_t dropped_frames;
    uint16_t active_peak_nits;
    uint8_t input_active;         // 1 if SyntheticPointerDevice exists, 0 if destroyed
    uint8_t audio_active;         // 1 if audio stream active, 0 if stopped
};
static_assert(sizeof(TelemetryStats) == 20, "TelemetryStats must be 20 bytes");

struct HdrStaticMetadata {
    uint16_t primary_r_x;            // CIE 1931 * 50000
    uint16_t primary_r_y;
    uint16_t primary_g_x;
    uint16_t primary_g_y;
    uint16_t primary_b_x;
    uint16_t primary_b_y;
    uint16_t white_point_x;
    uint16_t white_point_y;
    uint16_t max_display_lum_nits;
    uint16_t min_display_lum_x10000;
    uint16_t max_cll_nits;
    uint16_t max_fall_nits;
};
static_assert(sizeof(HdrStaticMetadata) == 24, "HdrStaticMetadata must be 24 bytes");

struct VideoFrameHeader {
    uint32_t frame_id;
    uint16_t width;
    uint16_t height;
    uint8_t codec;                // VideoCodec
    uint8_t hdr_mode;             // HdrMode
    uint8_t frame_flags;          // VideoFrameFlags
    uint8_t reserved;
    uint32_t capture_to_encode_us;
    uint32_t bitstream_size;      // Bytes following hdr10plus_meta
    uint16_t hdr10plus_meta_size; // Bytes following this header (0 if absent)
    uint16_t reserved2;
    HdrStaticMetadata static_hdr;
};
static_assert(sizeof(VideoFrameHeader) == 48, "VideoFrameHeader must be 48 bytes");

struct AudioPacketHeader {
    uint32_t seq;
    uint32_t sample_rate;   // 48000
    uint16_t frame_samples; // e.g. 120 for 2.5ms @ 48kHz
    uint8_t channels;       // 2
    uint8_t format;         // AudioFormat
};
static_assert(sizeof(AudioPacketHeader) == 12, "AudioPacketHeader must be 12 bytes");

struct StylusBatchHeader {
    uint32_t batch_seq;
    uint16_t sample_count;
    uint16_t reserved;
};
static_assert(sizeof(StylusBatchHeader) == 8, "StylusBatchHeader must be 8 bytes");

struct StylusSample {
    uint32_t delta_us;    // Offset from batch PacketHeader::timestamp_us
    float norm_x;         // [0.0, 1.0]
    float norm_y;         // [0.0, 1.0]
    uint16_t pressure_16; // [0, 65535] -> mapped to [0, 1024] for Windows Ink
    int16_t tilt_x_deg;   // [-90, 90]
    int16_t tilt_y_deg;   // [-90, 90]
    uint16_t buttons;     // StylusButtonMask
    uint8_t tool_type;    // StylusToolType
    uint8_t action;       // StylusAction
    uint16_t reserved;
};
static_assert(sizeof(StylusSample) == 24, "StylusSample must be 24 bytes");

struct TouchFrameHeader {
    uint32_t seq;
    uint8_t contact_count;
    uint8_t reserved[3];
};
static_assert(sizeof(TouchFrameHeader) == 8, "TouchFrameHeader must be 8 bytes");

struct TouchContact {
    uint16_t pointer_id;
    uint8_t action; // TouchAction
    uint8_t reserved;
    float norm_x;         // [0.0, 1.0]
    float norm_y;         // [0.0, 1.0]
    uint16_t pressure_16;
    uint16_t major_px;
};
static_assert(sizeof(TouchContact) == 16, "TouchContact must be 16 bytes");

#pragma pack(pop)

} // namespace paddisplay::proto
