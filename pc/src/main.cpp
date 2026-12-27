#include "device_profile.h"
#include "encoder.h"
#include "hdr_converter.h"
#include "input_injector.h"
#include "session.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace paddisplay;
using namespace paddisplay::host;

namespace {

std::atomic<bool> g_stop_requested{ false };

BOOL WINAPI ConsoleCtrlHandler(DWORD) {
    g_stop_requested.store(true);
    return TRUE;
}

void PrintLineUtf8(const std::wstring& line) {
    std::string u8 = WideToUtf8(line);
    std::fwrite(u8.data(), 1, u8.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void PrintDisplays(const std::vector<DisplayInfo>& displays) {
    std::printf("=== DXGI Display Outputs (%zu) ===\n", displays.size());
    for (size_t i = 0; i < displays.size(); ++i) {
        const auto& d = displays[i];
        std::string dev = WideToUtf8(d.device_name);
        std::string adp = WideToUtf8(d.adapter_name);
        std::printf("[%zu] %s | %s | %ux%u at (%d,%d) %s%s\n",
            i, dev.c_str(), adp.c_str(),
            d.width, d.height, d.left, d.top,
            d.is_primary ? "[PRIMARY]" : "[SECONDARY]",
            d.is_virtual ? " [VIRTUAL]" : "");
    }
    std::fflush(stdout);
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    bool list_only = false;
    bool test_hdr = false;
    bool test_input = false;
    bool scan_profile = false;
    HostSettings settings;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--list") {
            list_only = true;
        } else if (arg == "--test-hdr") {
            test_hdr = true;
        } else if (arg == "--test-input") {
            test_input = true;
        } else if (arg == "--scan-profile") {
            scan_profile = true;
        } else if (arg == "--output" && i + 1 < argc) {
            settings.output_index = std::atoi(argv[++i]);
        } else if (arg == "--codec" && i + 1 < argc) {
            std::string c = argv[++i];
            settings.codec = (c == "h264") ? proto::VideoCodec::H264_8Bit : proto::VideoCodec::Hevc_8Bit;
        } else if (arg == "--bitrate" && i + 1 < argc) {
            settings.bitrate_mbps = static_cast<uint32_t>(std::max(10, std::atoi(argv[++i])));
        } else if (arg == "--fps" && i + 1 < argc) {
            settings.fps = static_cast<uint32_t>(std::max(30, std::min(240, std::atoi(argv[++i]))));
        } else if (arg == "--layout" && i + 1 < argc) {
            std::string l = argv[++i];
            settings.layout = (l == "notch-safe") ? proto::DisplayLayoutMode::NotchSafe : proto::DisplayLayoutMode::FullBleed;
        } else if (arg == "--no-adb") {
            settings.auto_adb_reverse = false;
        }
    }

    auto displays = EnumerateDisplays();
    PrintDisplays(displays);
    if (list_only) {
        timeEndPeriod(1);
        return displays.empty() ? 1 : 0;
    }

    if (test_input) {
        if (displays.empty()) {
            std::printf("[TestInput] FAILED: no displays found\n");
            timeEndPeriod(1);
            return 1;
        }
        InputInjector injector;
        const DisplayInfo& d = displays.back();
        injector.Configure(
            proto::InputMode::StylusAndTouch,
            false,
            d,
            d.width,
            d.height,
            PrintLineUtf8);
        const bool created_ok = (injector.State() == InputRuntimeState::Active);
        std::printf("[TestInput] After Configure(StylusAndTouch): state=%d label=%s\n",
            static_cast<int>(injector.State()),
            WideToUtf8(injector.StatusLabel()).c_str());
        injector.DestroyAll();
        const bool destroyed_ok = (injector.State() == InputRuntimeState::Off);
        std::printf("[TestInput] After DestroyAll(): state=%d label=%s\n",
            static_cast<int>(injector.State()),
            WideToUtf8(injector.StatusLabel()).c_str());
        std::fflush(stdout);
        timeEndPeriod(1);
        return (created_ok && destroyed_ok) ? 0 : 1;
    }

    if (scan_profile) {
        DeviceProfile prof;
        std::wstring log;
        if (!ScanConnectedDeviceProfile(prof, log)) {
            PrintLineUtf8(L"[ScanProfile] FAILED: " + log);
            timeEndPeriod(1);
            return 1;
        }
        SaveDeviceProfile(prof);
        PrintLineUtf8(L"[ScanProfile] " + log);
        std::printf("  Serial=%s\n  Device=%s\n  Resolution=%ux%u\n  NotchTop=%upx\n  MaxHz=%u\n  HDR10=%d HLG=%d\n  HEVC=%d AV1=%d\n  UsbLink=%s (tier=%u)\n  RecommendedBitrate=%u Mbps\n  Locked=%d\n  SavedTo=%s\n",
            WideToUtf8(prof.serial).c_str(),
            WideToUtf8(FriendlyDeviceName(prof)).c_str(),
            prof.panel_width, prof.panel_height,
            prof.notch_top_px,
            prof.max_refresh_hz,
            prof.supports_hdr10 ? 1 : 0, prof.supports_hlg ? 1 : 0,
            prof.supports_hevc ? 1 : 0, prof.supports_av1 ? 1 : 0,
            WideToUtf8(prof.usb_speed_label).c_str(), static_cast<unsigned>(prof.usb_tier),
            prof.recommended_bitrate_mbps,
            prof.locked ? 1 : 0,
            WideToUtf8(ProfilesIniPath()).c_str());
        std::fflush(stdout);
        timeEndPeriod(1);
        return 0;
    }

    if (test_hdr) {
        if (displays.empty()) {
            std::printf("[TestHDR] No displays found.\n");
            timeEndPeriod(1);
            return 1;
        }
        size_t chosen = 0;
        if (settings.output_index >= 0 && static_cast<size_t>(settings.output_index) < displays.size()) {
            chosen = static_cast<size_t>(settings.output_index);
        } else {
            for (size_t i = 0; i < displays.size(); ++i) {
                if (!displays[i].is_primary) {
                    chosen = i;
                    break;
                }
            }
        }
        const auto& d = displays[chosen];
        std::printf("[TestHDR] Using [%zu] %s (%ux%u, is_hdr=%d)\n",
            chosen, WideToUtf8(d.device_name).c_str(), d.width, d.height, d.is_hdr ? 1 : 0);

        DesktopCapture cap;
        if (!cap.Initialize(d.adapter_idx, d.output_idx)) {
            std::printf("[TestHDR] Capture init failed.\n");
            timeEndPeriod(1);
            return 1;
        }

        HardwareVideoEncoder enc;
        if (!enc.Initialize(cap.Device(), d.width, d.height, 120, 250,
                proto::VideoCodec::Hevc_8Bit, proto::HdrMode::Hdr10Pq)) {
            std::printf("[TestHDR] Encoder init failed.\n");
            timeEndPeriod(1);
            return 1;
        }

        HdrConverter conv;
        if (!conv.Initialize(cap.Device(), cap.Context(), d.width, d.height, enc.UsesP010())) {
            std::printf("[TestHDR] Converter init failed.\n");
            timeEndPeriod(1);
            return 1;
        }

        bool new_frame = false;
        for (int tries = 0; tries < 5 && cap.LatestTexture() == nullptr; ++tries) {
            cap.AcquireLatestFrame(100, new_frame);
        }
        if (!cap.LatestTexture()) {
            std::printf("[TestHDR] No frame captured.\n");
            timeEndPeriod(1);
            return 1;
        }

        std::vector<EncodedPacket> pkts;
        size_t total_packets = 0;
        size_t total_bytes = 0;
        double total_enc_ms = 0.0;
        int enc_frames = 0;
        for (int f = 0; f < 30; ++f) {
            auto t0 = std::chrono::steady_clock::now();
            if (!conv.Convert(cap.LatestTexture(), cap.LatestFormat(),
                    enc.ActiveHdrMode(), 1000.0f, 200.0f, &cap.Cursor())) {
                std::printf("[TestHDR] Convert failed on frame %d.\n", f);
                break;
            }
            if (enc.EncodeFrame(conv.OutputTexture(), static_cast<uint64_t>(f) * 8333u, pkts)) {
                auto dt_us = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - t0).count();
                if (f >= 10) {
                    total_enc_ms += dt_us / 1000.0;
                    ++enc_frames;
                }
                total_packets += pkts.size();
                for (const auto& p : pkts) total_bytes += p.data.size();
            }
        }
        double avg_ms = enc_frames > 0 ? (total_enc_ms / enc_frames) : 0.0;
        std::printf("[TestHDR] Result: encoder='%ls' codec=%u hdr_mode=%u p010=%d packets=%zu bytes=%zu steady_enc=%.2f ms\n",
            enc.EncoderName().c_str(),
            static_cast<unsigned>(enc.ActiveCodec()),
            static_cast<unsigned>(enc.ActiveHdrMode()),
            enc.UsesP010() ? 1 : 0,
            total_packets,
            total_bytes,
            avg_ms);
        timeEndPeriod(1);
        return (enc.UsesP010() && total_packets > 0) ? 0 : 1;
    }

    HostSession session;
    SessionCallbacks cbs;
    cbs.on_log = [](const std::wstring& msg) {
        PrintLineUtf8(msg);
    };
    cbs.on_status = [](const std::wstring& state, double fps, double mbps, double enc_ms, bool connected) {
        if (connected) {
            std::printf("[Stats] %s | %.1f fps | %.1f Mbps | enc=%.2f ms\n",
                WideToUtf8(state).c_str(), fps, mbps, enc_ms);
            std::fflush(stdout);
        }
    };
    session.SetCallbacks(std::move(cbs));

    if (!session.Start(settings)) {
        timeEndPeriod(1);
        return 1;
    }

    while (session.IsRunning() && !g_stop_requested.load()) {
        Sleep(100);
    }
    session.Stop();
    timeEndPeriod(1);
    return 0;
}
