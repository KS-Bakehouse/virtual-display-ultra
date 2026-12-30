#include "session.h"
#include "encoder.h"
#include "hdr_converter.h"
#include "transport.h"

#include <windows.h>
#include <intrin.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace paddisplay::host {

namespace {

SOCKET ToSocket(uintptr_t v) { return static_cast<SOCKET>(v); }
uintptr_t FromSocket(SOCKET s) { return static_cast<uintptr_t>(s); }

struct PendingVideoFrame {
    std::vector<uint8_t> payload;
    bool is_keyframe = false;
    uint32_t enc_us = 0;
};

void CopyAsciiString(char* dst, size_t dst_size, const std::wstring& src) {
    if (dst_size == 0) return;
    size_t i = 0;
    for (; i + 1 < dst_size && i < src.size(); ++i) {
        dst[i] = (src[i] < 128) ? static_cast<char>(src[i]) : '?';
    }
    dst[i] = '\0';
}

std::wstring FormatW(const wchar_t* fmt, ...) {
    wchar_t buf[1024]{};
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, args);
    va_end(args);
    return buf;
}

const wchar_t* HdrModeName(proto::HdrMode mode) {
    switch (mode) {
    case proto::HdrMode::Hdr10Pq: return L"HDR10 (PQ 10-bit)";
    case proto::HdrMode::Hlg: return L"HLG (10-bit)";
    case proto::HdrMode::Hdr10Plus: return L"HDR10+ (10-bit)";
    default: return L"SDR (BT.709 8-bit)";
    }
}

void WaitUntilQpc(HANDLE timer, int64_t target_qpc, int64_t qpc_freq) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    int64_t remain = target_qpc - now.QuadPart;
    if (remain <= 0) return;

    // Sleep via high-resolution waitable timer until ~0.8ms before deadline.
    int64_t spin_ticks = (qpc_freq * 8) / 10000; // 0.8 ms
    if (timer && remain > spin_ticks) {
        LARGE_INTEGER due{};
        due.QuadPart = -(((remain - spin_ticks) * 10000000LL) / qpc_freq);
        if (due.QuadPart < 0) {
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 20);
        }
    }

    // Tight spin finish for sub-0.05ms 120.00 Hz pacing.
    do {
        _mm_pause();
        QueryPerformanceCounter(&now);
    } while (now.QuadPart < target_qpc);
}

} // namespace

std::wstring Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring FindAdbPath() {
    wchar_t exe[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0) {
        std::wstring dir = exe;
        auto slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            dir = dir.substr(0, slash + 1);
            const std::wstring local_candidates[] = {
                dir + L"adb.exe",
                dir + L"platform-tools\\adb.exe",
                dir + L"tools\\platform-tools\\adb.exe",
            };
            for (const auto& c : local_candidates) {
                if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    return c;
                }
            }
        }
    }
    wchar_t buf[MAX_PATH]{};
    DWORD n = SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, buf, nullptr);
    if (n > 0 && n < MAX_PATH) {
        return buf;
    }
    const wchar_t* env_vars[] = { L"ANDROID_HOME", L"ANDROID_SDK_ROOT" };
    for (const wchar_t* ev : env_vars) {
        wchar_t sdk[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableW(ev, sdk, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::wstring c = std::wstring(sdk) + L"\\platform-tools\\adb.exe";
            if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return c;
            }
        }
    }
    wchar_t local_app[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH) > 0) {
        std::wstring c = std::wstring(local_app) + L"\\Android\\Sdk\\platform-tools\\adb.exe";
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return c;
        }
    }
    return L"";
}

std::wstring RunProcessCapture(const std::wstring& cmdline, unsigned long& out_exit_code) {
    out_exit_code = 1;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return L"CreatePipe 失败";
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    std::wstring mutable_cmd = cmdline;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(
        nullptr,
        mutable_cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    CloseHandle(write_pipe);

    if (!ok) {
        CloseHandle(read_pipe);
        return FormatW(L"启动进程失败 (err=%lu)", GetLastError());
    }

    std::string output;
    char buffer[2048];
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, buffer, sizeof(buffer), &bytes_read, nullptr) && bytes_read > 0) {
        output.append(buffer, bytes_read);
    }
    CloseHandle(read_pipe);

    WaitForSingleObject(pi.hProcess, 60000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out_exit_code = exit_code;
    return Utf8ToWide(output);
}

std::mutex g_adb_cache_mtx;
std::unordered_map<std::wstring, bool> g_adb_client_cache;

std::wstring AdbPrefix(const std::wstring& adb, const std::wstring& serial) {
    if (serial.empty()) {
        return L"\"" + adb + L"\"";
    }
    return L"\"" + adb + L"\" -s \"" + serial + L"\"";
}

void InvalidateAdbClientCache() {
    std::lock_guard<std::mutex> lock(g_adb_cache_mtx);
    g_adb_client_cache.clear();
}

bool HasVirtualDisplayClientInstalled(const std::wstring& serial, bool force_refresh) {
    if (serial.empty()) return false;
    if (!force_refresh) {
        std::lock_guard<std::mutex> lock(g_adb_cache_mtx);
        auto it = g_adb_client_cache.find(serial);
        if (it != g_adb_client_cache.end()) {
            return it->second;
        }
    }
    std::wstring adb = FindAdbPath();
    if (adb.empty()) return false;
    unsigned long ec = 0;
    std::wstring out = RunProcessCapture(
        AdbPrefix(adb, serial) + L" shell pm path com.paddisplay.client", ec);
    const bool installed = (ec == 0 && out.find(L"package:") != std::wstring::npos);
    {
        std::lock_guard<std::mutex> lock(g_adb_cache_mtx);
        g_adb_client_cache[serial] = installed;
    }
    return installed;
}

TabletUsbState ProbeTabletUsbState(std::wstring& out_desc, std::wstring* out_serial) {
    if (out_serial) out_serial->clear();
    std::wstring adb = FindAdbPath();
    if (adb.empty()) {
        out_desc = L"未找到 adb.exe";
        return TabletUsbState::Disconnected;
    }
    unsigned long ec = 0;
    std::wstring out = RunProcessCapture(FormatW(L"\"%s\" devices -l", adb.c_str()), ec);
    if (ec != 0) {
        out_desc = L"ADB 检测失败";
        return TabletUsbState::Disconnected;
    }

    std::vector<std::pair<std::wstring, std::wstring>> ready_devices;
    std::unordered_set<std::wstring> present_serials;
    bool has_unauthorized = false;

    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? out.substr(pos) : out.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.find(L" device ") != std::wstring::npos || line.find(L"\tdevice") != std::wstring::npos) {
            size_t ws = line.find_first_of(L" \t");
            std::wstring serial = (ws == std::wstring::npos) ? L"" : line.substr(0, ws);
            if (!serial.empty()) {
                ready_devices.emplace_back(serial, line);
                present_serials.insert(serial);
            }
        } else if (line.find(L"unauthorized") != std::wstring::npos) {
            has_unauthorized = true;
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }

    // Prune disconnected serials from the installed-client cache.
    {
        std::lock_guard<std::mutex> lock(g_adb_cache_mtx);
        for (auto it = g_adb_client_cache.begin(); it != g_adb_client_cache.end();) {
            if (present_serials.find(it->first) == present_serials.end()) {
                it = g_adb_client_cache.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (const auto& [serial, line] : ready_devices) {
        if (!HasVirtualDisplayClientInstalled(serial)) {
            continue;
        }
        if (out_serial) *out_serial = serial;
        if (line.find(L"25032RP42C") != std::wstring::npos) {
            out_desc = L"已连接：小米平板 7 Ultra (25032RP42C)";
        } else if (line.find(L"25091RP04C") != std::wstring::npos) {
            out_desc = L"已连接：Xiaomi Pad 8 Pro (25091RP04C)";
        } else {
            out_desc = L"已连接：" + line;
        }
        return TabletUsbState::Ready;
    }

    if (!ready_devices.empty()) {
        out_desc = L"检测到 " + std::to_wstring(ready_devices.size()) + L" 个非副屏设备（未安装客户端，已忽略）";
        return TabletUsbState::Disconnected;
    }
    if (has_unauthorized) {
        out_desc = L"未授权：请在平板上点击允许 USB 调试";
        return TabletUsbState::Unauthorized;
    }
    out_desc = L"未检测到已连接的副屏平板";
    return TabletUsbState::Disconnected;
}

std::wstring QueryConnectedTablet() {
    std::wstring desc;
    ProbeTabletUsbState(desc);
    return desc;
}

bool SetupAdbReverse(std::wstring& out_log, const std::wstring& serial) {
    std::wstring adb = FindAdbPath();
    if (adb.empty()) {
        out_log = L"未找到 adb.exe，跳过端口转发";
        return false;
    }
    const std::wstring prefix = AdbPrefix(adb, serial);
    unsigned long ec1 = 0, ec2 = 0;
    std::wstring r1, r2;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) {
            Sleep(500);
        }
        r1 = RunProcessCapture(
            FormatW(L"%s reverse tcp:%u tcp:%u", prefix.c_str(), proto::kDefaultControlPort, proto::kDefaultControlPort), ec1);
        r2 = RunProcessCapture(
            FormatW(L"%s reverse tcp:%u tcp:%u", prefix.c_str(), proto::kDefaultVideoPort, proto::kDefaultVideoPort), ec2);
        if (ec1 == 0 && ec2 == 0) {
            out_log = FormatW(L"ADB 端口转发就绪：%u (控制) / %u (视频)", proto::kDefaultControlPort, proto::kDefaultVideoPort);
            return true;
        }
    }
    out_log = FormatW(L"ADB 端口转发失败 (ec=%lu/%lu)：%s %s", ec1, ec2, r1.c_str(), r2.c_str());
    return false;
}

bool LaunchTabletClientAutoConnect(std::wstring& out_log, const std::wstring& serial) {
    std::wstring adb = FindAdbPath();
    if (adb.empty()) {
        out_log = L"未找到 adb.exe，无法自动拉起平板端";
        return false;
    }
    const std::wstring prefix = AdbPrefix(adb, serial);
    unsigned long ec_wake = 0;
    RunProcessCapture(prefix + L" shell input keyevent KEYCODE_WAKEUP", ec_wake);

    unsigned long ec = 0;
    std::wstring out = RunProcessCapture(
        prefix + L" shell am start -n com.paddisplay.client/.MainActivity --ez auto_connect true", ec);
    if (ec == 0) {
        out_log = L"已自动唤醒平板并拉起 Virtual Display Ultra，正在直连...";
        return true;
    }
    out_log = L"自动拉起平板端失败（请确认已安装最新 APK）：" + out;
    return false;
}

bool InstallOrPushApk(const std::wstring& apk_path, std::wstring& out_message, const std::wstring& preferred_serial) {
    std::wstring adb = FindAdbPath();
    if (adb.empty()) {
        out_message = L"未找到 adb.exe。请将 adb.exe 放到程序同目录、加入系统 PATH，或设置 ANDROID_HOME 环境变量。";
        return false;
    }
    if (GetFileAttributesW(apk_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        out_message = L"未找到 APK 文件：\n" + apk_path;
        return false;
    }

    std::wstring target_serial = preferred_serial;
    if (target_serial.empty()) {
        std::wstring desc;
        ProbeTabletUsbState(desc, &target_serial);
    }
    if (target_serial.empty()) {
        unsigned long ec_dev = 0;
        std::wstring dev_out = RunProcessCapture(FormatW(L"\"%s\" devices", adb.c_str()), ec_dev);
        std::vector<std::wstring> online;
        size_t pos = 0;
        while (pos < dev_out.size()) {
            size_t nl = dev_out.find(L'\n', pos);
            std::wstring line = (nl == std::wstring::npos) ? dev_out.substr(pos) : dev_out.substr(pos, nl - pos);
            if (!line.empty() && line.back() == L'\r') line.pop_back();
            size_t tab = line.find(L'\t');
            if (tab != std::wstring::npos && line.substr(tab + 1) == L"device") {
                online.push_back(line.substr(0, tab));
            }
            if (nl == std::wstring::npos) break;
            pos = nl + 1;
        }
        if (online.size() == 1) {
            target_serial = online[0];
        } else if (online.size() > 1) {
            out_message = L"检测到多个尚未安装客户端的 Android 设备，请先拔掉其他设备，仅保留目标平板后再点安装/推送。";
            return false;
        } else {
            out_message = L"未检测到已授权连接的 Android 平板。";
            return false;
        }
    }

    const std::wstring prefix = AdbPrefix(adb, target_serial);
    unsigned long ec = 0;
    std::wstring out = RunProcessCapture(FormatW(L"%s install -r \"%s\"", prefix.c_str(), apk_path.c_str()), ec);
    if (ec == 0 && out.find(L"Success") != std::wstring::npos) {
        InvalidateAdbClientCache();
        unsigned long ec_start = 0;
        RunProcessCapture(prefix + L" shell am start -n com.paddisplay.client/.MainActivity", ec_start);
        out_message = L"APK 已成功安装到平板并已自动启动！";
        return true;
    }

    if (out.find(L"INSTALL_FAILED_USER_RESTRICTED") != std::wstring::npos) {
        unsigned long ec_mk = 0, ec_app_push = 0, ec_dl_push = 0, ec_wake = 0, ec_start = 0;
        RunProcessCapture(prefix + L" shell mkdir -p /sdcard/Android/data/com.paddisplay.client/files", ec_mk);
        RunProcessCapture(
            FormatW(L"%s push \"%s\" /sdcard/Android/data/com.paddisplay.client/files/update.apk", prefix.c_str(), apk_path.c_str()), ec_app_push);
        std::wstring push_out = RunProcessCapture(
            FormatW(L"%s push \"%s\" /sdcard/Download/VirtualDisplayUltra.apk", prefix.c_str(), apk_path.c_str()), ec_dl_push);
        if (ec_app_push == 0 || ec_dl_push == 0) {
            InvalidateAdbClientCache();
            RunProcessCapture(prefix + L" shell input keyevent KEYCODE_WAKEUP", ec_wake);
            RunProcessCapture(
                prefix + L" shell am start -n com.paddisplay.client/.MainActivity --ez check_update true", ec_start);
            out_message =
                L"澎湃 OS 拦截了静默 USB 安装（INSTALL_FAILED_USER_RESTRICTED）。\n\n"
                L"已自动将更新包直接推送到平板 App 内部：\n"
                L"  /sdcard/Android/data/com.paddisplay.client/files/update.apk\n"
                L"（同时备份到 /sdcard/Download/VirtualDisplayUltra.apk）\n\n"
                L"请直接在平板的 Virtual Display Ultra 界面点击绿色「安装已推送更新」按钮即可更新！\n"
                L"（若当前平板还是老版本 App，先从「文件管理 -> Download」最后手动装一次，以后就全部在 App 内一键更新了。）";
            return true;
        }
        out_message = L"直接安装被澎湃 OS 拦截，且自动推送也失败：\n" + push_out;
        return false;
    }

    out_message = L"安装失败：\n" + out;
    return false;
}

HostSession::~HostSession() {
    Stop();
}

void HostSession::SetCallbacks(SessionCallbacks callbacks) {
    std::lock_guard<std::mutex> lock(cb_mutex_);
    callbacks_ = std::move(callbacks);
}

HostSettings HostSession::CurrentSettings() const {
    std::lock_guard<std::mutex> lock(settings_mutex_);
    return settings_;
}

void HostSession::EmitLog(const std::wstring& msg) {
    std::function<void(const std::wstring&)> fn;
    {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        fn = callbacks_.on_log;
    }
    if (fn) fn(msg);
}

void HostSession::EmitStatus(const std::wstring& state, double fps, double mbps, double encode_ms, bool connected) {
    std::function<void(const std::wstring&, double, double, double, bool)> fn;
    {
        std::lock_guard<std::mutex> lock(cb_mutex_);
        fn = callbacks_.on_status;
    }
    if (fn) fn(state, fps, mbps, encode_ms, connected);
}

bool HostSession::Start(const HostSettings& settings) {
    if (running_.load()) return false;
    // Safely join any previously finished worker thread before reassigning std::thread
    // (overwriting a joinable std::thread invokes std::terminate / ucrtbase.dll 0xc0000409!).
    if (worker_.joinable()) {
        if (worker_.get_id() != std::this_thread::get_id()) {
            worker_.join();
        } else {
            worker_.detach();
        }
    }
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_ = settings;
    }
    running_.store(true);
    connected_.store(false);
    need_idr_.store(true);
    need_reconfig_pipeline_.store(false);
    worker_ = std::thread(&HostSession::WorkerMain, this, settings);
    return true;
}

void HostSession::CloseAllSockets() {
    std::lock_guard<std::mutex> lock(sock_mutex_);
    SOCKET cs = ToSocket(ctrl_sock_);
    SOCKET vs = ToSocket(vid_sock_);
    SOCKET cl = ToSocket(ctrl_listen_);
    SOCKET vl = ToSocket(vid_listen_);
    CloseSocket(cs);
    CloseSocket(vs);
    CloseSocket(cl);
    CloseSocket(vl);
    ctrl_sock_ = FromSocket(INVALID_SOCKET);
    vid_sock_ = FromSocket(INVALID_SOCKET);
    ctrl_listen_ = FromSocket(INVALID_SOCKET);
    vid_listen_ = FromSocket(INVALID_SOCKET);
}

void HostSession::Stop() {
    running_.store(false);
    connected_.store(false);
    CloseAllSockets();
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

void HostSession::RequestKeyFrame() {
    need_idr_.store(true);
}

bool HostSession::SendControlPacket(proto::MsgType type, const void* payload, uint32_t size) {
    std::lock_guard<std::mutex> lock(sock_mutex_);
    SOCKET cs = ToSocket(ctrl_sock_);
    if (cs == INVALID_SOCKET) return false;
    return SendPacket(cs, type, 0, NowUs32(), payload, size);
}

void HostSession::SendFeatureToggle(const proto::FeatureToggle& tog) {
    if (!connected_.load()) return;
    SendControlPacket(proto::MsgType::FeatureToggle, &tog, sizeof(tog));
}

void HostSession::UpdateSettingsLive(const HostSettings& new_settings) {
    HostSettings old_s;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        old_s = settings_;
        settings_ = new_settings;
    }
    if (!connected_.load()) return;

    if (old_s.hdr.hdr_mode != new_settings.hdr.hdr_mode ||
        old_s.codec != new_settings.codec ||
        old_s.bitrate_mbps != new_settings.bitrate_mbps ||
        old_s.fps != new_settings.fps) {
        need_reconfig_pipeline_.store(true);
    }

    if (old_s.layout != new_settings.layout) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::DisplayLayout);
        t.value_u8 = static_cast<uint8_t>(new_settings.layout);
        SendFeatureToggle(t);
        need_idr_.store(true);
    }
    if (old_s.hdr.hdr_mode != new_settings.hdr.hdr_mode ||
        old_s.hdr.max_luminance_nits != new_settings.hdr.max_luminance_nits ||
        old_s.hdr.max_fall_nits != new_settings.hdr.max_fall_nits ||
        old_s.hdr.sdr_white_nits != new_settings.hdr.sdr_white_nits) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::HdrLuminance);
        t.hdr = new_settings.hdr;
        SendFeatureToggle(t);
    }
    if (old_s.audio_mode != new_settings.audio_mode) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::AudioMode);
        t.value_u8 = static_cast<uint8_t>(new_settings.audio_mode);
        SendFeatureToggle(t);
    }
    if (old_s.audio_format != new_settings.audio_format) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::AudioFormat);
        t.value_u8 = static_cast<uint8_t>(new_settings.audio_format);
        SendFeatureToggle(t);
    }
    if (old_s.input_mode != new_settings.input_mode ||
        old_s.game_guard_enabled != new_settings.game_guard_enabled) {
        input_injector_.UpdateMode(new_settings.input_mode, new_settings.game_guard_enabled);
    }
    if (old_s.input_mode != new_settings.input_mode) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::InputMode);
        t.value_u8 = static_cast<uint8_t>(new_settings.input_mode);
        SendFeatureToggle(t);
    }
    if (old_s.game_guard_enabled != new_settings.game_guard_enabled) {
        proto::FeatureToggle t{};
        t.target = static_cast<uint8_t>(proto::ToggleTarget::GameGuard);
        t.value_u8 = new_settings.game_guard_enabled ? 1 : 0;
        SendFeatureToggle(t);
    }
}

void HostSession::WorkerMain(HostSettings settings) try {
    auto displays = EnumerateDisplays();
    if (displays.empty()) {
        EmitLog(L"[错误] 未枚举到任何 DXGI 显示器输出。");
        EmitStatus(L"未找到显示器", 0, 0, 0, false);
        running_.store(false);
        return;
    }

    int chosen = settings.output_index;
    if (chosen < 0 || chosen >= static_cast<int>(displays.size())) {
        chosen = -1;
        // Prefer virtual displays (MttVDD / Virtual Display Driver) over physical secondary monitors.
        for (size_t i = 0; i < displays.size(); ++i) {
            if (displays[i].is_virtual) {
                chosen = static_cast<int>(i);
                break;
            }
        }
        if (chosen < 0) {
            for (size_t i = 0; i < displays.size(); ++i) {
                if (!displays[i].is_primary) {
                    chosen = static_cast<int>(i);
                    break;
                }
            }
        }
        if (chosen < 0) {
            if (settings.allow_primary_fallback) {
                chosen = 0;
            } else {
                EmitLog(L"[副屏] 未检测到 2 号扩展副屏，已拒绝自动回退镜像主屏！请点击「启用虚拟副屏」或在下拉框中手动选择主屏。");
                EmitStatus(L"等待启用 2 号副屏", 0, 0, 0, false);
                running_.store(false);
                return;
            }
        }
    }

    const DisplayInfo& disp = displays[chosen];
    EmitLog(FormatW(L"[服务] 采集目标 [%d] %s | %ux%u | %s | 源HDR=%s",
        chosen, disp.device_name.c_str(), disp.width, disp.height,
        disp.is_primary ? L"主屏" : L"扩展副屏",
        disp.is_hdr ? L"是" : L"否"));
    EmitLog(FormatW(L"[服务] 恒定帧率 CFR=%s | 音频=关闭 | 手写笔句柄=未创建(非驻留)",
        settings.force_cfr ? L"已锁定" : L"按需"));

    std::wstring adb_serial = settings.target_adb_serial;
    bool adb_ready = false;
    if (settings.auto_adb_reverse) {
        if (adb_serial.empty()) {
            std::wstring probe_desc;
            ProbeTabletUsbState(probe_desc, &adb_serial);
        }
        std::wstring adb_log;
        if (!adb_serial.empty()) {
            adb_ready = SetupAdbReverse(adb_log, adb_serial);
        } else {
            adb_log = L"未检测到已安装 Virtual Display Ultra 客户端的设备，跳过自动转发与拉起";
        }
        EmitLog(L"[ADB] " + adb_log);
    }

    if (!InitWinsock()) {
        EmitLog(L"[错误] WSAStartup 失败。");
        EmitStatus(L"网络初始化失败", 0, 0, 0, false);
        running_.store(false);
        return;
    }

    SOCKET cl = CreateListenSocket(proto::kDefaultControlPort);
    SOCKET vl = CreateListenSocket(proto::kDefaultVideoPort);
    if (cl == INVALID_SOCKET || vl == INVALID_SOCKET) {
        CloseSocket(cl);
        CloseSocket(vl);
        CleanupWinsock();
        EmitLog(L"[错误] 监听端口 27190/27191 失败（可能已有实例正在运行）。");
        EmitStatus(L"端口占用", 0, 0, 0, false);
        running_.store(false);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(sock_mutex_);
        ctrl_listen_ = FromSocket(cl);
        vid_listen_ = FromSocket(vl);
    }

    if (settings.auto_adb_reverse && adb_ready) {
        EmitStatus(L"正在自动唤醒平板并直连...", 0, 0, 0, false);
        std::function<void(const std::wstring&)> log_fn;
        {
            std::lock_guard<std::mutex> lock(cb_mutex_);
            log_fn = callbacks_.on_log;
        }
        std::thread([log_fn, adb_serial]() {
            std::wstring launch_log;
            LaunchTabletClientAutoConnect(launch_log, adb_serial);
            if (log_fn) log_fn(L"[ADB] " + launch_log);
        }).detach();
    } else {
        EmitStatus(L"等待平板连接 (USB 27190/27191)...", 0, 0, 0, false);
    }
    SOCKET cs = AcceptClient(cl, 64 * 1024);
    SOCKET vs = (cs != INVALID_SOCKET && running_.load()) ? AcceptClient(vl, 4 * 1024 * 1024) : INVALID_SOCKET;
    if (!running_.load() || cs == INVALID_SOCKET || vs == INVALID_SOCKET) {
        CloseSocket(cs);
        CloseSocket(vs);
        running_.store(false);
        connected_.store(false);
        CloseAllSockets();
        CleanupWinsock();
        EmitStatus(L"已停止", 0, 0, 0, false);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(sock_mutex_);
        ctrl_sock_ = FromSocket(cs);
        vid_sock_ = FromSocket(vs);
    }
    connected_.store(true);

    proto::PacketHeader hdr{};
    std::vector<uint8_t> payload;
    proto::HelloClient client_hello{};
    if (RecvPacket(cs, hdr, payload) &&
        hdr.msg_type == static_cast<uint8_t>(proto::MsgType::HelloClient) &&
        payload.size() == sizeof(proto::HelloClient)) {
        std::memcpy(&client_hello, payload.data(), sizeof(client_hello));
        EmitLog(FormatW(L"[握手] 平板=%S | %ux%u | 刘海=%upx | 最高=%uHz | SDK=%u",
            client_hello.model_name, client_hello.panel_width, client_hello.panel_height,
            client_hello.notch_safe_top, client_hello.max_refresh_hz, client_hello.android_sdk_int));
    }

    proto::HelloHost host_hello{};
    host_hello.encoder_caps_mask = proto::kCodecH264 | proto::kCodecHevc8 | proto::kCodecHevc10 | proto::kCodecAv1_10;
    host_hello.host_caps_mask = proto::kHostCapFp16ScRgb | proto::kHostCapSyntheticPen | proto::kHostCapGameGuard;
    host_hello.max_bitrate_mbps = static_cast<uint16_t>(settings.bitrate_mbps);
    host_hello.vdd_backend = static_cast<uint8_t>(proto::VddBackend::MttVdd);
    CopyAsciiString(host_hello.gpu_name, sizeof(host_hello.gpu_name), disp.adapter_name);
    SendControlPacket(proto::MsgType::HelloHost, &host_hello, sizeof(host_hello));

    uint32_t target_w = client_hello.panel_width > 0 ? client_hello.panel_width : disp.width;
    uint32_t target_h = client_hello.panel_height > 0 ? client_hello.panel_height : disp.height;
    if (settings.layout == proto::DisplayLayoutMode::NotchSafe && client_hello.notch_safe_top > 0) {
        target_h = (target_h > client_hello.notch_safe_top) ? (target_h - client_hello.notch_safe_top) : target_h;
    } else if (settings.layout == proto::DisplayLayoutMode::Portrait) {
        std::swap(target_w, target_h);
    }
    target_w &= ~1u;
    target_h &= ~1u;

    DesktopCapture capture;
    if (!capture.Initialize(disp.adapter_idx, disp.output_idx)) {
        EmitLog(L"[错误] DXGI 桌面采集初始化失败。");
        EmitStatus(L"采集失败", 0, 0, 0, false);
        running_.store(false);
        connected_.store(false);
        CloseAllSockets();
        CleanupWinsock();
        return;
    }

    HdrConverter converter;
    HardwareVideoEncoder encoder;

    auto init_pipeline = [&](const HostSettings& snap) -> bool {
        auto req_hdr = static_cast<proto::HdrMode>(snap.hdr.hdr_mode);
        if (!encoder.Initialize(capture.Device(), target_w, target_h, snap.fps, snap.bitrate_mbps, snap.codec, req_hdr)) {
            EmitLog(L"[错误] 硬件视频编码器初始化失败。");
            return false;
        }
        if (!converter.Initialize(capture.Device(), capture.Context(), target_w, target_h, encoder.UsesP010())) {
            EmitLog(L"[错误] HLSL 色彩/HDR 转换管线初始化失败。");
            return false;
        }

        proto::SessionConfig cfg{};
        cfg.width = static_cast<uint16_t>(target_w);
        cfg.height = static_cast<uint16_t>(target_h);
        cfg.refresh_hz = static_cast<uint16_t>(snap.fps);
        cfg.bitrate_mbps = static_cast<uint16_t>(snap.bitrate_mbps);
        cfg.codec = static_cast<uint8_t>(encoder.ActiveCodec());
        cfg.layout_mode = static_cast<uint8_t>(snap.layout);
        cfg.audio_mode = static_cast<uint8_t>(snap.audio_mode);
        cfg.audio_format = static_cast<uint8_t>(snap.audio_format);
        cfg.input_mode = static_cast<uint8_t>(snap.input_mode);
        cfg.game_guard_enabled = snap.game_guard_enabled ? 1 : 0;
        cfg.hdr = snap.hdr;
        cfg.hdr.hdr_mode = static_cast<uint8_t>(encoder.ActiveHdrMode());
        SendControlPacket(proto::MsgType::SessionConfig, &cfg, sizeof(cfg));

        EmitLog(FormatW(L"[管线] %s | %s | %ux%u @ %uHz | %u Mbps CBR",
            encoder.EncoderName().c_str(), HdrModeName(encoder.ActiveHdrMode()),
            target_w, target_h, snap.fps, snap.bitrate_mbps));
        if (req_hdr != proto::HdrMode::Sdr && encoder.ActiveHdrMode() == proto::HdrMode::Sdr) {
            EmitLog(L"[警告] 当前显卡未成功启用 10-bit P010 硬件编码（HEVC/AV1），已自动安全回退到 SDR 8-bit。");
        }
        need_idr_.store(true);
        return true;
    };

    if (!init_pipeline(CurrentSettings())) {
        EmitStatus(L"编码管线失败", 0, 0, 0, false);
        running_.store(false);
        connected_.store(false);
        CloseAllSockets();
        CleanupWinsock();
        return;
    }

    {
        HostSettings cur_s = CurrentSettings();
        input_injector_.Configure(
            cur_s.input_mode,
            cur_s.game_guard_enabled,
            disp,
            target_w,
            target_h,
            [this](const std::wstring& m) { EmitLog(m); });
        EmitLog(FormatW(L"[输入] 输入句柄状态：%s", input_injector_.StatusLabel().c_str()));
    }

    // Dedicated high-priority async video sender thread (bounded 2-slot drop-oldest-non-IDR queue).
    std::mutex q_mtx;
    std::condition_variable q_cv;
    std::deque<PendingVideoFrame> send_queue;
    std::atomic<uint64_t> sent_bytes{ 0 };
    std::atomic<uint32_t> sent_frames{ 0 };

    std::thread sender_thread([&]() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        while (running_.load()) {
            PendingVideoFrame item;
            {
                std::unique_lock<std::mutex> lock(q_mtx);
                q_cv.wait(lock, [&]() { return !send_queue.empty() || !running_.load(); });
                if (!running_.load() && send_queue.empty()) break;
                item = std::move(send_queue.front());
                send_queue.pop_front();
            }
            if (!SendPacket(vs, proto::MsgType::VideoFrame, 0, NowUs32(),
                    item.payload.data(), static_cast<uint32_t>(item.payload.size()))) {
                running_.store(false);
                break;
            }
            sent_bytes.fetch_add(item.payload.size(), std::memory_order_relaxed);
            sent_frames.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::thread ctrl_thread([&]() {
        proto::PacketHeader chdr{};
        std::vector<uint8_t> cpayload;
        while (running_.load()) {
            if (!RecvPacket(cs, chdr, cpayload)) {
                running_.store(false);
                q_cv.notify_all();
                break;
            }
            auto type = static_cast<proto::MsgType>(chdr.msg_type);
            if (type == proto::MsgType::Heartbeat && cpayload.size() == sizeof(proto::Heartbeat)) {
                SendControlPacket(proto::MsgType::Heartbeat, cpayload.data(), static_cast<uint32_t>(cpayload.size()));
            } else if (type == proto::MsgType::FeatureToggle && cpayload.size() == sizeof(proto::FeatureToggle)) {
                proto::FeatureToggle tog{};
                std::memcpy(&tog, cpayload.data(), sizeof(tog));
                auto tgt = static_cast<proto::ToggleTarget>(tog.target);
                if (tgt == proto::ToggleTarget::RequestIdr) {
                    need_idr_.store(true);
                } else if (tgt == proto::ToggleTarget::DisplayLayout) {
                    need_idr_.store(true);
                } else if (tgt == proto::ToggleTarget::HdrLuminance) {
                    std::lock_guard<std::mutex> lock(settings_mutex_);
                    bool mode_changed = (settings_.hdr.hdr_mode != tog.hdr.hdr_mode);
                    settings_.hdr = tog.hdr;
                    if (mode_changed) need_reconfig_pipeline_.store(true);
                } else if (tgt == proto::ToggleTarget::RefreshRate && tog.value_u16 > 0) {
                    std::lock_guard<std::mutex> lock(settings_mutex_);
                    settings_.fps = tog.value_u16;
                    need_reconfig_pipeline_.store(true);
                } else if (tgt == proto::ToggleTarget::InputMode) {
                    proto::InputMode new_mode = proto::InputMode::Off;
                    bool gg = true;
                    {
                        std::lock_guard<std::mutex> lock(settings_mutex_);
                        settings_.input_mode = static_cast<proto::InputMode>(tog.value_u8);
                        new_mode = settings_.input_mode;
                        gg = settings_.game_guard_enabled;
                    }
                    input_injector_.UpdateMode(new_mode, gg);
                } else if (tgt == proto::ToggleTarget::GameGuard) {
                    proto::InputMode cur_mode = proto::InputMode::Off;
                    bool gg = (tog.value_u8 != 0);
                    {
                        std::lock_guard<std::mutex> lock(settings_mutex_);
                        settings_.game_guard_enabled = gg;
                        cur_mode = settings_.input_mode;
                    }
                    input_injector_.UpdateMode(cur_mode, gg);
                }
                std::function<void(const proto::FeatureToggle&)> fn;
                {
                    std::lock_guard<std::mutex> lock(cb_mutex_);
                    fn = callbacks_.on_remote_toggle;
                }
                if (fn) fn(tog);
            } else if (type == proto::MsgType::TouchFrame) {
                input_injector_.HandleTouchFrame(cpayload.data(), cpayload.size());
            } else if (type == proto::MsgType::StylusBatch) {
                input_injector_.HandleStylusBatch(cpayload.data(), cpayload.size());
            }
        }
    });

    HANDLE pacer_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER qpc_freq_li{};
    QueryPerformanceFrequency(&qpc_freq_li);
    const int64_t qpc_freq = qpc_freq_li.QuadPart;
    LARGE_INTEGER next_qpc{};
    QueryPerformanceCounter(&next_qpc);

    uint32_t frame_id = 0;
    uint64_t stat_enc_us = 0;
    uint32_t stat_enc_frames = 0;
    auto stat_start = std::chrono::steady_clock::now();
    std::vector<EncodedPacket> encoded;

    while (running_.load()) {
        HostSettings snap = CurrentSettings();
        const int64_t frame_ticks = qpc_freq / static_cast<int64_t>(snap.fps > 0 ? snap.fps : 120);

        if (need_reconfig_pipeline_.exchange(false)) {
            {
                std::lock_guard<std::mutex> lock(q_mtx);
                send_queue.clear();
            }
            if (!init_pipeline(snap)) {
                running_.store(false);
                break;
            }
            QueryPerformanceCounter(&next_qpc);
        }

        bool new_frame = false;
        uint32_t timeout = (capture.LatestTexture() == nullptr) ? 8u : 0u;
        capture.AcquireLatestFrame(timeout, new_frame);

        if (capture.LatestTexture() != nullptr && (snap.force_cfr || new_frame || need_idr_.load())) {
            if (need_idr_.exchange(false)) {
                encoder.ForceKeyFrame();
            }

            auto enc_t0 = std::chrono::steady_clock::now();
            if (converter.Convert(
                    capture.LatestTexture(),
                    capture.LatestFormat(),
                    encoder.ActiveHdrMode(),
                    static_cast<float>(snap.hdr.max_luminance_nits),
                    static_cast<float>(snap.hdr.sdr_white_nits),
                    &capture.Cursor(),
                    capture.SourceRotation(),
                    true)) {
                uint32_t ts = NowUs32();
                if (encoder.EncodeFrame(converter.OutputTexture(), ts, encoded)) {
                    auto enc_us = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - enc_t0).count());
                    stat_enc_us += enc_us;
                    ++stat_enc_frames;

                    for (const auto& pkt : encoded) {
                        proto::VideoFrameHeader vhdr{};
                        vhdr.frame_id = ++frame_id;
                        vhdr.width = static_cast<uint16_t>(target_w);
                        vhdr.height = static_cast<uint16_t>(target_h);
                        vhdr.codec = static_cast<uint8_t>(encoder.ActiveCodec());
                        vhdr.hdr_mode = static_cast<uint8_t>(encoder.ActiveHdrMode());
                        vhdr.frame_flags = pkt.is_keyframe ? proto::kVideoFlagIdr : 0;
                        vhdr.capture_to_encode_us = enc_us;
                        vhdr.bitstream_size = static_cast<uint32_t>(pkt.data.size());
                        vhdr.static_hdr.max_display_lum_nits = snap.hdr.max_luminance_nits;
                        vhdr.static_hdr.min_display_lum_x10000 = snap.hdr.min_luminance_x10000;
                        vhdr.static_hdr.max_cll_nits = snap.hdr.max_luminance_nits;
                        vhdr.static_hdr.max_fall_nits = snap.hdr.max_fall_nits;

                        PendingVideoFrame pf;
                        pf.is_keyframe = pkt.is_keyframe;
                        pf.enc_us = enc_us;
                        pf.payload.resize(sizeof(vhdr) + pkt.data.size());
                        std::memcpy(pf.payload.data(), &vhdr, sizeof(vhdr));
                        std::memcpy(pf.payload.data() + sizeof(vhdr), pkt.data.data(), pkt.data.size());

                        {
                            std::lock_guard<std::mutex> lock(q_mtx);
                            if (send_queue.size() >= 2 && !send_queue.front().is_keyframe) {
                                send_queue.pop_front();
                            }
                            send_queue.push_back(std::move(pf));
                        }
                        q_cv.notify_one();
                    }
                }
            }
        }

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - stat_start).count();
        if (dt >= 1.0) {
            input_injector_.PollGameGuard();
            uint32_t frames = sent_frames.exchange(0, std::memory_order_relaxed);
            uint64_t bytes = sent_bytes.exchange(0, std::memory_order_relaxed);
            double fps_out = frames / dt;
            double mbps = (bytes * 8.0) / (dt * 1000000.0);
            double avg_enc_ms = stat_enc_frames > 0 ? (stat_enc_us / 1000.0 / stat_enc_frames) : 0.0;
            EmitStatus(FormatW(L"%s (%ux%u @ %uHz)",
                HdrModeName(encoder.ActiveHdrMode()), target_w, target_h, snap.fps),
                fps_out, mbps, avg_enc_ms, true);
            stat_enc_us = 0;
            stat_enc_frames = 0;
            stat_start = now;
        }

        next_qpc.QuadPart += frame_ticks;
        LARGE_INTEGER cur{};
        QueryPerformanceCounter(&cur);
        if (next_qpc.QuadPart < cur.QuadPart - frame_ticks * 2) {
            next_qpc.QuadPart = cur.QuadPart;
        }
        WaitUntilQpc(pacer_timer, next_qpc.QuadPart, qpc_freq);
    }

    if (pacer_timer) CloseHandle(pacer_timer);
    running_.store(false);
    connected_.store(false);
    q_cv.notify_all();
    CloseAllSockets();
    if (sender_thread.joinable()) sender_thread.join();
    if (ctrl_thread.joinable()) ctrl_thread.join();
    input_injector_.DestroyAll();
    CleanupWinsock();
    EmitStatus(L"已停止", 0, 0, 0, false);
    EmitLog(L"[服务] 会话已安全结束（无残留进程/句柄）。");
} catch (const std::exception& e) {
    running_.store(false);
    connected_.store(false);
    CloseAllSockets();
    input_injector_.DestroyAll();
    CleanupWinsock();
    EmitLog(L"[错误] 会话线程异常退出：" + Utf8ToWide(e.what()));
    EmitStatus(L"已停止", 0, 0, 0, false);
} catch (...) {
    running_.store(false);
    connected_.store(false);
    CloseAllSockets();
    input_injector_.DestroyAll();
    CleanupWinsock();
    EmitLog(L"[错误] 会话线程发生未知异常，已安全停止。");
    EmitStatus(L"已停止", 0, 0, 0, false);
}

} // namespace paddisplay::host
