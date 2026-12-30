#pragma once

#include "capture.h"
#include "input_injector.h"
#include "wire_protocol.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace paddisplay::host {

struct HostSettings {
    int output_index = -1;
    proto::DisplayLayoutMode layout = proto::DisplayLayoutMode::FullBleed;
    uint32_t fps = 120;
    uint32_t bitrate_mbps = 250;
    proto::VideoCodec codec = proto::VideoCodec::Hevc_8Bit;
    proto::HdrLuminanceConfig hdr{
        static_cast<uint8_t>(proto::HdrMode::Sdr),
        0,
        1000, // max_luminance_nits
        600,  // max_fall_nits
        5,    // min_luminance_x10000 (0.0005 nit)
        200,  // sdr_white_nits
        0,    // headroom_x100 (0 = auto)
    };
    proto::AudioMode audio_mode = proto::AudioMode::Off;
    proto::AudioFormat audio_format = proto::AudioFormat::Opus48k2p5ms;
    proto::InputMode input_mode = proto::InputMode::Off; // Strictly non-resident!
    bool game_guard_enabled = true;
    bool auto_adb_reverse = true;
    bool force_cfr = true;              // Default ON: locked constant 120fps
    bool allow_primary_fallback = false; // Strict secondary-only default!
    std::wstring target_adb_serial;      // Verified ADB serial with com.paddisplay.client installed
};

struct SessionCallbacks {
    std::function<void(const std::wstring&)> on_log;
    std::function<void(const std::wstring& state, double fps, double mbps, double encode_ms, bool connected)> on_status;
    std::function<void(const proto::FeatureToggle&)> on_remote_toggle;
};

class HostSession {
public:
    HostSession() = default;
    ~HostSession();

    HostSession(const HostSession&) = delete;
    HostSession& operator=(const HostSession&) = delete;

    void SetCallbacks(SessionCallbacks callbacks);

    bool Start(const HostSettings& settings);
    void Stop();
    bool IsRunning() const { return running_.load(); }
    bool IsConnected() const { return connected_.load(); }

    void RequestKeyFrame();
    void SendFeatureToggle(const proto::FeatureToggle& tog);
    void UpdateSettingsLive(const HostSettings& new_settings);

    HostSettings CurrentSettings() const;
    std::wstring InputStatusLabel() const { return input_injector_.StatusLabel(); }

private:
    void WorkerMain(HostSettings settings);
    void CloseAllSockets();
    void EmitLog(const std::wstring& msg);
    void EmitStatus(const std::wstring& state, double fps, double mbps, double encode_ms, bool connected);
    bool SendControlPacket(proto::MsgType type, const void* payload, uint32_t size);

    SessionCallbacks callbacks_;
    mutable std::mutex cb_mutex_;
    mutable std::mutex settings_mutex_;
    HostSettings settings_;

    std::atomic<bool> running_{ false };
    std::atomic<bool> connected_{ false };
    std::atomic<bool> need_idr_{ true };
    std::atomic<bool> need_reconfig_pipeline_{ false };

    std::mutex sock_mutex_;
    uintptr_t ctrl_listen_ = ~uintptr_t(0);
    uintptr_t vid_listen_ = ~uintptr_t(0);
    uintptr_t ctrl_sock_ = ~uintptr_t(0);
    uintptr_t vid_sock_ = ~uintptr_t(0);

    InputInjector input_injector_;
    std::thread worker_;
};

enum class TabletUsbState {
    Disconnected = 0,
    Unauthorized = 1,
    Ready = 2,
};

// ADB helper utilities (hidden CreateProcessW, zero console flash)
std::wstring FindAdbPath();
std::wstring RunProcessCapture(const std::wstring& cmdline, unsigned long& out_exit_code);
void InvalidateAdbClientCache();
bool HasVirtualDisplayClientInstalled(const std::wstring& serial, bool force_refresh = false);
TabletUsbState ProbeTabletUsbState(std::wstring& out_desc, std::wstring* out_serial = nullptr);
std::wstring QueryConnectedTablet();
bool SetupAdbReverse(std::wstring& out_log, const std::wstring& serial = L"");
bool LaunchTabletClientAutoConnect(std::wstring& out_log, const std::wstring& serial = L"");
bool InstallOrPushApk(const std::wstring& apk_path, std::wstring& out_message, const std::wstring& preferred_serial = L"");

std::wstring Utf8ToWide(const std::string& utf8);
std::string WideToUtf8(const std::wstring& wide);

} // namespace paddisplay::host
