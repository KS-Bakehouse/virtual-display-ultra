#include "device_profile.h"
#include "session.h"
#include "vdd.h"

#include <windows.h>
#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using namespace paddisplay;
using namespace paddisplay::host;

namespace {

constexpr UINT WM_APP_LOG = WM_APP + 1;
constexpr UINT WM_APP_STATUS = WM_APP + 2;
constexpr UINT WM_APP_REMOTE_TOGGLE = WM_APP + 3;
constexpr UINT WM_APP_VDD_RESULT = WM_APP + 4;
constexpr UINT WM_APP_TRAY = WM_APP + 5;
constexpr UINT WM_APP_USB_STATE = WM_APP + 6;
constexpr UINT WM_APP_SHOW_WINDOW = WM_APP + 7;
constexpr UINT WM_APP_PROFILE_SCANNED = WM_APP + 8;

constexpr UINT kTrayIconId = 1;
constexpr int kHotkeyRecallWindows = 1;
constexpr UINT_PTR kTimerAutoReconnect = 101;
constexpr GUID kUsbDeviceInterfaceGuid = {
    0xA5DCBF10, 0x6530, 0x11D2, { 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED }
};

constexpr const wchar_t* kRunRegPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunRegValueName = L"VirtualDisplayUltra";
constexpr const wchar_t* kLegacyRunRegValueName = L"PadDisplay";
constexpr const wchar_t* kMainWndClass = L"VirtualDisplayUltraMainWindow";
constexpr const wchar_t* kSingleInstanceMutex = L"Local\\VirtualDisplayUltraSingleInstanceMutex";

enum ControlId : int {
    ID_BTN_REFRESH_DEV = 1001,
    ID_BTN_INSTALL_APK,
    ID_BTN_START_STOP,
    ID_BTN_IDR,
    ID_BTN_REFRESH_DISP,
    ID_BTN_APPLY_HDR,
    ID_BTN_PRESET_500,
    ID_BTN_PRESET_1000,
    ID_BTN_PRESET_1600,
    ID_BTN_ENABLE_VDD,
    ID_BTN_DISABLE_VDD,
    ID_BTN_OPEN_DISPLAY_SETTINGS,
    ID_BTN_SCAN_PROFILE,

    ID_CMB_DISPLAY = 1101,
    ID_CMB_LAYOUT,
    ID_CMB_FPS,
    ID_CMB_CODEC,
    ID_CMB_HDR_MODE,
    ID_CMB_AUDIO_MODE,
    ID_CMB_AUDIO_FMT,
    ID_CMB_INPUT_MODE,

    ID_TRK_BITRATE = 1201,
    ID_TRK_PEAK_NIT,
    ID_TRK_FALL_NIT,
    ID_TRK_SDR_WHITE,

    ID_CHK_GAME_GUARD = 1301,
    ID_CHK_AUTO_ADB,
    ID_CHK_AUTO_VDD,
    ID_CHK_FORCE_CFR,
    ID_CHK_AUTO_START,
    ID_CHK_AUTO_USB,
    ID_CHK_START_MENU,
    ID_CHK_AUTO_PROFILE,

    ID_TRAY_SHOW = 1401,
    ID_TRAY_TOGGLE_START,
    ID_TRAY_AUTO_START,
    ID_TRAY_AUTO_USB,
    ID_TRAY_AUTO_VDD,
    ID_TRAY_START_MENU,
    ID_TRAY_RECALL_WINDOWS,
    ID_TRAY_EXIT,
};

struct StatusPayload {
    std::wstring state;
    double fps = 0;
    double mbps = 0;
    double enc_ms = 0;
    bool connected = false;
};

struct AppState {
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT font_bold = nullptr;
    UINT dpi = 96;

    HostSession session;
    HostSettings settings;
    std::vector<DisplayInfo> displays;

    // Controls
    HWND lbl_tablet = nullptr;
    HWND btn_refresh_dev = nullptr;
    HWND btn_install_apk = nullptr;
    HWND btn_start_stop = nullptr;
    HWND btn_idr = nullptr;
    HWND chk_auto_start = nullptr;
    HWND chk_auto_usb = nullptr;
    HWND chk_start_menu = nullptr;
    HWND chk_auto_profile = nullptr;
    HWND btn_scan_profile = nullptr;
    HWND lbl_usb_watch = nullptr;
    HWND lbl_profile = nullptr;

    // Startup, tray & USB watcher state
    bool auto_start = true;
    bool auto_start_on_usb = true;
    bool start_menu_shortcut = false;
    bool auto_profile_match = true;
    bool profile_scan_in_progress = false;
    std::wstring last_connected_serial;
    DeviceProfile active_profile;
    bool force_exit = false;
    bool is_shutdown = false;
    bool tray_added = false;
    bool tray_balloon_shown = false;
    bool usb_device_ready = false;
    bool suppress_auto_start_until_unplug = false;
    bool session_was_connected = false;
    bool manual_stop_requested = false;
    int reconnect_attempts = 0;
    HDEVNOTIFY dev_notify = nullptr;

    std::atomic<bool> usb_watch_stop{ false };
    std::mutex usb_mtx;
    std::condition_variable usb_cv;
    bool usb_probe_requested = false;
    uint32_t usb_probe_delay_ms = 0;
    std::thread usb_watch_thread;

    HWND cmb_display = nullptr;
    HWND btn_refresh_disp = nullptr;
    HWND lbl_vdd_status = nullptr;
    HWND btn_enable_vdd = nullptr;
    HWND btn_disable_vdd = nullptr;
    HWND btn_open_disp_settings = nullptr;
    HWND chk_auto_vdd = nullptr;
    bool auto_manage_vdd = true;
    bool vdd_enabled_by_us = false;
    bool vdd_op_in_progress = false;
    bool pending_start_after_vdd = false;
    bool pending_start_is_auto = false;

    HWND cmb_layout = nullptr;
    HWND cmb_fps = nullptr;
    HWND cmb_codec = nullptr;
    HWND trk_bitrate = nullptr;
    HWND lbl_bitrate = nullptr;

    HWND cmb_hdr_mode = nullptr;
    HWND trk_peak = nullptr;
    HWND lbl_peak = nullptr;
    HWND trk_fall = nullptr;
    HWND lbl_fall = nullptr;
    HWND trk_sdr_white = nullptr;
    HWND lbl_sdr_white = nullptr;
    HWND btn_preset_500 = nullptr;
    HWND btn_preset_1000 = nullptr;
    HWND btn_preset_1600 = nullptr;
    HWND btn_apply_hdr = nullptr;

    HWND cmb_audio_mode = nullptr;
    HWND cmb_audio_fmt = nullptr;
    HWND cmb_input_mode = nullptr;
    HWND chk_game_guard = nullptr;
    HWND chk_auto_adb = nullptr;
    HWND chk_force_cfr = nullptr;
    HWND lbl_telemetry = nullptr;
    HWND edit_log = nullptr;
    bool updating_ui = false;
};

AppState g;

int S(int px) {
    return MulDiv(px, static_cast<int>(g.dpi), 96);
}

std::wstring ExePath() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return exe;
}

std::wstring IniPath() {
    std::wstring path = ExePath();
    auto slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        path = path.substr(0, slash + 1);
    }
    std::wstring ini = path + L"VirtualDisplayUltra.ini";
    std::wstring legacy = path + L"PadDisplay.ini";
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(legacy.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CopyFileW(legacy.c_str(), ini.c_str(), TRUE);
    }
    return ini;
}

std::wstring StartMenuShortcutPath() {
    PWSTR programs_dir = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs_dir)) && programs_dir) {
        result = std::wstring(programs_dir) + L"\\Virtual Display Ultra.lnk";
        CoTaskMemFree(programs_dir);
    }
    return result;
}

bool HasStartMenuShortcut() {
    std::wstring lnk = StartMenuShortcutPath();
    return !lnk.empty() && GetFileAttributesW(lnk.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool SetStartMenuShortcut(bool enable, std::wstring& out_err) {
    std::wstring lnk = StartMenuShortcutPath();
    if (lnk.empty()) {
        out_err = L"无法定位 Windows 开始菜单目录。";
        return false;
    }
    if (!enable) {
        if (GetFileAttributesW(lnk.c_str()) == INVALID_FILE_ATTRIBUTES || DeleteFileW(lnk.c_str())) {
            return true;
        }
        out_err = L"移除开始菜单快捷方式失败 (err=" + std::to_wstring(GetLastError()) + L")";
        return false;
    }

    Microsoft::WRL::ComPtr<IShellLinkW> shell_link;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell_link));
    if (FAILED(hr)) {
        out_err = L"创建快捷方式组件失败 (hr=" + std::to_wstring(hr) + L")";
        return false;
    }

    std::wstring exe = ExePath();
    std::wstring work_dir = exe;
    auto slash = work_dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        work_dir = work_dir.substr(0, slash);
    }

    shell_link->SetPath(exe.c_str());
    shell_link->SetWorkingDirectory(work_dir.c_str());
    shell_link->SetDescription(L"Virtual Display Ultra — 低延迟 USB 有线副屏控制中心");

    Microsoft::WRL::ComPtr<IPersistFile> pf;
    hr = shell_link.As(&pf);
    if (FAILED(hr)) {
        out_err = L"获取 IPersistFile 接口失败。";
        return false;
    }
    hr = pf->Save(lnk.c_str(), TRUE);
    if (FAILED(hr)) {
        out_err = L"保存开始菜单快捷方式失败 (hr=" + std::to_wstring(hr) + L")";
        return false;
    }
    return true;
}

bool HasRunRegEntry() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(hkey, kRunRegValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(hkey);
    return (rc == ERROR_SUCCESS && type == REG_SZ && size > sizeof(wchar_t));
}

bool HasAutoStartTask() {
    unsigned long ec = 1;
    RunProcessCapture(L"schtasks.exe /Query /TN \"VirtualDisplayUltra\"", ec);
    return ec == 0;
}

bool RunElevatedSchtasks(const std::wstring& args, DWORD& out_exit_code) {
    out_exit_code = 1;
    if (IsProcessElevated()) {
        unsigned long ec = 1;
        RunProcessCapture(L"schtasks.exe " + args, ec);
        out_exit_code = ec;
        return ec == 0;
    }
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"schtasks.exe";
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        out_exit_code = GetLastError();
        return false;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 15000);
        GetExitCodeProcess(sei.hProcess, &out_exit_code);
        CloseHandle(sei.hProcess);
    }
    return out_exit_code == 0;
}

bool IsAutoStartEnabled() {
    return HasAutoStartTask() || HasRunRegEntry();
}

void DeleteRunRegValue() {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) == ERROR_SUCCESS) {
        RegDeleteValueW(hkey, kRunRegValueName);
        RegDeleteValueW(hkey, kLegacyRunRegValueName);
        RegCloseKey(hkey);
    }
}

bool SetAutoStartEnabled(bool enable, std::wstring& out_err) {
    if (!enable) {
        DeleteRunRegValue();
        if (HasAutoStartTask()) {
            DWORD ec = 0;
            RunElevatedSchtasks(L"/Delete /F /TN \"VirtualDisplayUltra\"", ec);
        }
        return true;
    }

    // Try elevated logon Scheduled Task first so boot startup runs with zero UAC prompts when opening MttVDD.
    std::wstring tr = L"\\\"" + ExePath() + L"\\\" --minimized";
    std::wstring task_args = L"/Create /F /TN \"VirtualDisplayUltra\" /SC ONLOGON /RL HIGHEST /TR \"" + tr + L"\"";
    DWORD task_ec = 1;
    if (RunElevatedSchtasks(task_args, task_ec)) {
        DeleteRunRegValue();
        return true;
    }

    // Fallback to standard HKCU\Run if user declined UAC.
    HKEY hkey = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr);
    if (rc != ERROR_SUCCESS) {
        out_err = L"无法打开开机启动注册表项 (err=" + std::to_wstring(rc) + L")";
        return false;
    }
    std::wstring cmd = L"\"" + ExePath() + L"\" --minimized";
    const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    rc = RegSetValueExW(hkey, kRunRegValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
    RegDeleteValueW(hkey, kLegacyRunRegValueName);
    RegCloseKey(hkey);
    if (rc != ERROR_SUCCESS) {
        out_err = L"写入开机启动项失败 (err=" + std::to_wstring(rc) + L")";
        return false;
    }
    out_err = L"未授予管理员权限，已回退为普通开机自启（首次自动开虚拟屏时仍可能弹出一次 UAC）。";
    return true;
}

std::wstring DefaultApkPath() {
    std::wstring exe = ExePath();
    auto slash = exe.find_last_of(L"\\/");
    std::wstring exe_dir = (slash != std::wstring::npos) ? exe.substr(0, slash) : L".";

    // 1. Check Release-bundled APK beside VirtualDisplayUltra.exe (VirtualDisplayUltra*.apk or app-debug.apk)
    WIN32_FIND_DATAW fd{};
    HANDLE hf = FindFirstFileW((exe_dir + L"\\VirtualDisplayUltra*.apk").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        std::wstring found = exe_dir + L"\\" + fd.cFileName;
        FindClose(hf);
        return found;
    }
    std::wstring beside_debug = exe_dir + L"\\app-debug.apk";
    if (GetFileAttributesW(beside_debug.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return beside_debug;
    }

    // 2. Fallback to developer repo build output path (prefer signed Release APK)
    std::wstring path = exe;
    for (int i = 0; i < 3; ++i) {
        auto s = path.find_last_of(L"\\/");
        if (s != std::wstring::npos) path = path.substr(0, s);
    }
    std::wstring release_apk = path + L"\\android\\app\\build\\outputs\\apk\\release\\app-release.apk";
    if (GetFileAttributesW(release_apk.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return release_apk;
    }
    return path + L"\\android\\app\\build\\outputs\\apk\\debug\\app-debug.apk";
}

void LoadSettings() {
    std::wstring ini = IniPath();
    g.settings.layout = static_cast<proto::DisplayLayoutMode>(GetPrivateProfileIntW(L"Display", L"Layout", 0, ini.c_str()));
    g.settings.fps = GetPrivateProfileIntW(L"Display", L"Fps", 120, ini.c_str());
    g.settings.bitrate_mbps = GetPrivateProfileIntW(L"Display", L"BitrateMbps", 250, ini.c_str());
    g.settings.codec = static_cast<proto::VideoCodec>(GetPrivateProfileIntW(L"Display", L"Codec", 1, ini.c_str()));
    g.settings.hdr.hdr_mode = static_cast<uint8_t>(GetPrivateProfileIntW(L"HDR", L"Mode", 0, ini.c_str()));
    g.settings.hdr.max_luminance_nits = static_cast<uint16_t>(GetPrivateProfileIntW(L"HDR", L"PeakNits", 1000, ini.c_str()));
    g.settings.hdr.max_fall_nits = static_cast<uint16_t>(GetPrivateProfileIntW(L"HDR", L"MaxFallNits", 600, ini.c_str()));
    g.settings.hdr.sdr_white_nits = static_cast<uint16_t>(GetPrivateProfileIntW(L"HDR", L"SdrWhiteNits", 200, ini.c_str()));
    g.settings.audio_mode = static_cast<proto::AudioMode>(GetPrivateProfileIntW(L"Audio", L"Mode", 0, ini.c_str()));
    g.settings.audio_format = static_cast<proto::AudioFormat>(GetPrivateProfileIntW(L"Audio", L"Format", 0, ini.c_str()));
    g.settings.input_mode = static_cast<proto::InputMode>(GetPrivateProfileIntW(L"Input", L"Mode", 0, ini.c_str()));
    g.settings.game_guard_enabled = GetPrivateProfileIntW(L"Input", L"GameGuard", 1, ini.c_str()) != 0;
    g.settings.auto_adb_reverse = GetPrivateProfileIntW(L"Network", L"AutoAdb", 1, ini.c_str()) != 0;
    g.settings.force_cfr = GetPrivateProfileIntW(L"Display", L"ForceCfr", 1, ini.c_str()) != 0;
    g.auto_manage_vdd = GetPrivateProfileIntW(L"Display", L"AutoManageVdd", 1, ini.c_str()) != 0;

    int auto_start_init = GetPrivateProfileIntW(L"Startup", L"AutoStartInitialized", 0, ini.c_str());
    g.auto_start_on_usb = GetPrivateProfileIntW(L"Startup", L"AutoStartOnUsb", 1, ini.c_str()) != 0;
    g.auto_profile_match = GetPrivateProfileIntW(L"Startup", L"AutoProfileMatch", 1, ini.c_str()) != 0;
    if (auto_start_init == 0) {
        // Opt-in only: never silently add to Windows Startup registry on first launch.
        g.auto_start = IsAutoStartEnabled();
        WritePrivateProfileStringW(L"Startup", L"AutoStartInitialized", L"1", ini.c_str());
        WritePrivateProfileStringW(L"Startup", L"AutoStartOnUsb", g.auto_start_on_usb ? L"1" : L"0", ini.c_str());
        WritePrivateProfileStringW(L"Startup", L"AutoProfileMatch", g.auto_profile_match ? L"1" : L"0", ini.c_str());
    } else {
        g.auto_start = IsAutoStartEnabled();
    }
    g.start_menu_shortcut = HasStartMenuShortcut();
}

void SaveSettings() {
    std::wstring ini = IniPath();
    auto put = [&](const wchar_t* sec, const wchar_t* key, int val) {
        WritePrivateProfileStringW(sec, key, std::to_wstring(val).c_str(), ini.c_str());
    };
    put(L"Display", L"Layout", static_cast<int>(g.settings.layout));
    put(L"Display", L"Fps", static_cast<int>(g.settings.fps));
    put(L"Display", L"BitrateMbps", static_cast<int>(g.settings.bitrate_mbps));
    put(L"Display", L"Codec", static_cast<int>(g.settings.codec));
    put(L"HDR", L"Mode", g.settings.hdr.hdr_mode);
    put(L"HDR", L"PeakNits", g.settings.hdr.max_luminance_nits);
    put(L"HDR", L"MaxFallNits", g.settings.hdr.max_fall_nits);
    put(L"HDR", L"SdrWhiteNits", g.settings.hdr.sdr_white_nits);
    put(L"Audio", L"Mode", static_cast<int>(g.settings.audio_mode));
    put(L"Audio", L"Format", static_cast<int>(g.settings.audio_format));
    put(L"Input", L"Mode", static_cast<int>(g.settings.input_mode));
    put(L"Input", L"GameGuard", g.settings.game_guard_enabled ? 1 : 0);
    put(L"Network", L"AutoAdb", g.settings.auto_adb_reverse ? 1 : 0);
    put(L"Display", L"ForceCfr", g.settings.force_cfr ? 1 : 0);
    put(L"Display", L"AutoManageVdd", g.auto_manage_vdd ? 1 : 0);
    put(L"Startup", L"AutoStartInitialized", 1);
    put(L"Startup", L"AutoStartOnUsb", g.auto_start_on_usb ? 1 : 0);
    put(L"Startup", L"AutoProfileMatch", g.auto_profile_match ? 1 : 0);
}

void AppendLog(const std::wstring& msg) {
    if (!g.edit_log) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[1280]{};
    _snwprintf_s(line, _TRUNCATE, L"[%02d:%02d:%02d] %s\r\n", st.wHour, st.wMinute, st.wSecond, msg.c_str());
    int len = GetWindowTextLengthW(g.edit_log);
    SendMessageW(g.edit_log, EM_SETSEL, len, len);
    SendMessageW(g.edit_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line));
}

HWND MakeCtrl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0, bool bold = false) {
    HWND hw = CreateWindowExW(
        0, cls, text, WS_CHILD | WS_VISIBLE | style,
        S(x), S(y), S(w), S(h),
        g.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
    SendMessageW(hw, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? g.font_bold : g.font), TRUE);
    return hw;
}

void AddItems(HWND cmb, const std::vector<const wchar_t*>& items) {
    SendMessageW(cmb, CB_RESETCONTENT, 0, 0);
    for (const auto* s : items) {
        SendMessageW(cmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
    }
}

void TargetSizeForLayout(proto::DisplayLayoutMode layout, uint32_t& out_w, uint32_t& out_h) {
    uint32_t base_w = g.active_profile.panel_width > 0 ? g.active_profile.panel_width : 3200u;
    uint32_t base_h = g.active_profile.panel_height > 0 ? g.active_profile.panel_height : 2136u;
    uint32_t notch = g.active_profile.locked ? g.active_profile.notch_top_px : 44u;
    if (layout == proto::DisplayLayoutMode::NotchSafe) {
        out_w = base_w & ~1u;
        out_h = (base_h > notch ? (base_h - notch) : base_h) & ~1u;
    } else if (layout == proto::DisplayLayoutMode::Portrait) {
        out_w = base_h & ~1u;
        out_h = base_w & ~1u;
    } else {
        out_w = base_w & ~1u;
        out_h = base_h & ~1u;
    }
}

void UpdateLayoutComboLabels() {
    if (!g.cmb_layout) return;
    int prev = static_cast<int>(g.settings.layout);
    uint32_t base_w = g.active_profile.panel_width > 0 ? g.active_profile.panel_width : 3200u;
    uint32_t base_h = g.active_profile.panel_height > 0 ? g.active_profile.panel_height : 2136u;
    uint32_t notch = g.active_profile.locked ? g.active_profile.notch_top_px : 44u;
    uint32_t safe_h = (base_h > notch ? (base_h - notch) : base_h) & ~1u;

    wchar_t full_lbl[96]{}, notch_lbl[96]{}, port_lbl[96]{};
    _snwprintf_s(full_lbl, _TRUNCATE, L"满屏铺满 (%ux%u)", base_w, base_h);
    if (g.active_profile.locked && notch == 0) {
        _snwprintf_s(notch_lbl, _TRUNCATE, L"避刘海安全区 (无刘海 %ux%u)", base_w, base_h);
    } else {
        _snwprintf_s(notch_lbl, _TRUNCATE, L"避刘海安全区 (%ux%u)", base_w, safe_h);
    }
    _snwprintf_s(port_lbl, _TRUNCATE, L"竖屏 (%ux%u)", base_h, base_w);
    AddItems(g.cmb_layout, { full_lbl, notch_lbl, port_lbl });
    SendMessageW(g.cmb_layout, CB_SETCURSEL, prev, 0);
}

void UpdateProfileLabel() {
    if (!g.lbl_profile) return;
    if (g.active_profile.locked && !g.active_profile.serial.empty()) {
        wchar_t buf[256]{};
        _snwprintf_s(buf, _TRUNCATE, L"已锁定档案：%s | %ux%u @ %uHz | %s | %u Mbps",
            FriendlyDeviceName(g.active_profile).c_str(),
            g.active_profile.panel_width, g.active_profile.panel_height,
            g.active_profile.max_refresh_hz,
            g.active_profile.usb_speed_label.c_str(),
            g.active_profile.recommended_bitrate_mbps);
        SetWindowTextW(g.lbl_profile, buf);
    } else {
        SetWindowTextW(g.lbl_profile, L"设备档案：未锁定（连接平板后可自动扫描并固定）");
    }
}

void UpdateVddStatusLabel() {
    bool has_virtual = false;
    for (const auto& d : g.displays) {
        if (d.is_virtual) { has_virtual = true; break; }
    }
    if (has_virtual) {
        wchar_t buf[128]{};
        _snwprintf_s(buf, _TRUNCATE, L"虚拟副屏：已就绪（共 %zu 块屏）", g.displays.size());
        SetWindowTextW(g.lbl_vdd_status, buf);
    } else if (g.auto_manage_vdd) {
        SetWindowTextW(g.lbl_vdd_status, L"虚拟副屏：未启用（连接时自动打开）");
    } else {
        SetWindowTextW(g.lbl_vdd_status, L"虚拟副屏：未启用");
    }
}

void RefreshDisplays(bool prefer_virtual = false) {
    int prev_sel = g.settings.output_index;
    g.displays = EnumerateDisplays();
    SendMessageW(g.cmb_display, CB_RESETCONTENT, 0, 0);
    int select_idx = -1;
    for (size_t i = 0; i < g.displays.size(); ++i) {
        const auto& d = g.displays[i];
        const wchar_t* tag = d.is_virtual ? L"[虚拟副屏]" : (d.is_primary ? L"[主屏]" : L"[副屏]");
        wchar_t buf[256]{};
        _snwprintf_s(buf, _TRUNCATE, L"[%zu] %s  %ux%u  (%s) %s",
            i, d.device_name.c_str(), d.width, d.height, d.adapter_name.c_str(), tag);
        SendMessageW(g.cmb_display, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buf));
    }
    if (!g.displays.empty()) {
        if (prefer_virtual) {
            for (size_t i = 0; i < g.displays.size(); ++i) {
                if (g.displays[i].is_virtual) { select_idx = static_cast<int>(i); break; }
            }
        }
        // Keep the user's explicit display selection if still valid.
        if (select_idx < 0 && prev_sel >= 0 && prev_sel < static_cast<int>(g.displays.size())) {
            select_idx = prev_sel;
        }
        if (select_idx < 0) {
            // Otherwise prefer virtual display, then first secondary, then primary.
            for (size_t i = 0; i < g.displays.size(); ++i) {
                if (g.displays[i].is_virtual) { select_idx = static_cast<int>(i); break; }
            }
            if (select_idx < 0) {
                for (size_t i = 0; i < g.displays.size(); ++i) {
                    if (!g.displays[i].is_primary) { select_idx = static_cast<int>(i); break; }
                }
            }
            if (select_idx < 0) select_idx = 0;
        }
        bool was_updating = g.updating_ui;
        g.updating_ui = true;
        SendMessageW(g.cmb_display, CB_SETCURSEL, select_idx, 0);
        g.updating_ui = was_updating;
        g.settings.output_index = select_idx;
    }
    if (g.lbl_vdd_status) {
        UpdateVddStatusLabel();
    }
}

void UpdateSliderLabels() {
    wchar_t buf[64]{};
    _snwprintf_s(buf, _TRUNCATE, L"%u Mbps", g.settings.bitrate_mbps);
    SetWindowTextW(g.lbl_bitrate, buf);
    _snwprintf_s(buf, _TRUNCATE, L"%u nit", g.settings.hdr.max_luminance_nits);
    SetWindowTextW(g.lbl_peak, buf);
    _snwprintf_s(buf, _TRUNCATE, L"%u nit", g.settings.hdr.max_fall_nits);
    SetWindowTextW(g.lbl_fall, buf);
    _snwprintf_s(buf, _TRUNCATE, L"%u nit", g.settings.hdr.sdr_white_nits);
    SetWindowTextW(g.lbl_sdr_white, buf);
}

void UpdateUsbWatchLabel() {
    if (!g.lbl_usb_watch) return;
    if (g.auto_start_on_usb) {
        SetWindowTextW(g.lbl_usb_watch, L"USB 监听：已开启（关闭窗口将驻留托盘）");
    } else {
        SetWindowTextW(g.lbl_usb_watch, L"USB 监听：已关闭");
    }
}

void UpdateTrayTooltip(const wchar_t* text) {
    if (!g.tray_added || !g.hwnd) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g.hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP;
    _snwprintf_s(nid.szTip, _TRUNCATE, L"%s", text);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void ShowTrayBalloon(const wchar_t* title, const wchar_t* info) {
    if (!g.tray_added || !g.hwnd) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g.hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    _snwprintf_s(nid.szInfoTitle, _TRUNCATE, L"%s", title);
    _snwprintf_s(nid.szInfo, _TRUNCATE, L"%s", info);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void AddTrayIcon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    _snwprintf_s(nid.szTip, _TRUNCATE, L"Virtual Display Ultra — 等待 USB 接入");
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        g.tray_added = true;
    }
}

void RemoveTrayIcon() {
    if (!g.tray_added || !g.hwnd) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g.hwnd;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g.tray_added = false;
}

int RecallAllWindowsToPrimary() {
    HMONITOR primary = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(primary, &mi)) {
        return 0;
    }
    const RECT work = mi.rcWork;
    const int work_w = work.right - work.left;
    const int work_h = work.bottom - work.top;

    struct RecallCtx {
        HMONITOR primary;
        RECT work;
        int work_w;
        int work_h;
        int moved;
    } ctx{ primary, work, work_w, work_h, 0 };

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* c = reinterpret_cast<RecallCtx*>(lParam);
        if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
        LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((ex_style & WS_EX_TOOLWINDOW) != 0) return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            return TRUE;
        }

        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
            return TRUE;
        }

        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (mon == c->primary) return TRUE;

        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (!GetWindowPlacement(hwnd, &wp)) return TRUE;

        if (wp.showCmd == SW_SHOWMAXIMIZED) {
            ShowWindow(hwnd, SW_RESTORE);
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            int w = std::min(static_cast<int>(wr.right - wr.left), c->work_w);
            int h = std::min(static_cast<int>(wr.bottom - wr.top), c->work_h);
            int nx = c->work.left + std::max(0, (c->work_w - w) / 2);
            int ny = c->work.top + std::max(0, (c->work_h - h) / 2);
            SetWindowPos(hwnd, nullptr, nx, ny, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            ShowWindow(hwnd, SW_MAXIMIZE);
            ++c->moved;
        } else if (wp.showCmd == SW_SHOWMINIMIZED) {
            int w = std::min(static_cast<int>(wp.rcNormalPosition.right - wp.rcNormalPosition.left), c->work_w);
            int h = std::min(static_cast<int>(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top), c->work_h);
            wp.rcNormalPosition.left = c->work.left + std::max(0, (c->work_w - w) / 2);
            wp.rcNormalPosition.top = c->work.top + std::max(0, (c->work_h - h) / 2);
            wp.rcNormalPosition.right = wp.rcNormalPosition.left + w;
            wp.rcNormalPosition.bottom = wp.rcNormalPosition.top + h;
            SetWindowPlacement(hwnd, &wp);
            ++c->moved;
        } else {
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            int w = std::min(static_cast<int>(wr.right - wr.left), c->work_w);
            int h = std::min(static_cast<int>(wr.bottom - wr.top), c->work_h);
            int nx = c->work.left + std::max(0, (c->work_w - w) / 2);
            int ny = c->work.top + std::max(0, (c->work_h - h) / 2);
            SetWindowPos(hwnd, nullptr, nx, ny, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            ++c->moved;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.moved;
}

void DisableVirtualDisplayAsync() {
    if (g.vdd_op_in_progress) return;
    g.vdd_op_in_progress = true;
    if (g.btn_enable_vdd) EnableWindow(g.btn_enable_vdd, FALSE);
    if (g.btn_disable_vdd) EnableWindow(g.btn_disable_vdd, FALSE);
    std::thread([]() {
        std::wstring msg;
        bool ok = DisableVirtualDisplay(msg);
        auto* p = new std::wstring(msg);
        PostMessageW(g.hwnd, WM_APP_VDD_RESULT, ok ? 2 : 0, reinterpret_cast<LPARAM>(p));
    }).detach();
}

void ShowMainWindow(HWND hwnd) {
    ShowWindow(hwnd, SW_SHOW);
    ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

void TriggerUsbProbe(uint32_t delay_ms) {
    {
        std::lock_guard<std::mutex> lock(g.usb_mtx);
        g.usb_probe_requested = true;
        g.usb_probe_delay_ms = delay_ms;
    }
    g.usb_cv.notify_all();
}

struct UsbProbePayload {
    std::wstring desc;
    std::wstring serial;
};

void StartUsbWatcher() {
    g.usb_watch_stop.store(false);
    g.usb_watch_thread = std::thread([]() {
        while (!g.usb_watch_stop.load()) {
            uint32_t delay_ms = 0;
            bool should_probe = false;
            {
                std::unique_lock<std::mutex> lock(g.usb_mtx);
                g.usb_cv.wait_for(lock, std::chrono::milliseconds(1200), []() {
                    return g.usb_watch_stop.load() || g.usb_probe_requested;
                });
                if (g.usb_watch_stop.load()) break;
                if (g.usb_probe_requested) {
                    delay_ms = g.usb_probe_delay_ms;
                    g.usb_probe_requested = false;
                    g.usb_probe_delay_ms = 0;
                    should_probe = true;
                } else {
                    should_probe = g.auto_start_on_usb && !g.session.IsConnected();
                }
            }

            if (delay_ms > 0) {
                std::unique_lock<std::mutex> lock(g.usb_mtx);
                g.usb_cv.wait_for(lock, std::chrono::milliseconds(delay_ms), []() {
                    return g.usb_watch_stop.load();
                });
                if (g.usb_watch_stop.load()) break;
            }

            if (!should_probe) continue;
            auto* payload = new UsbProbePayload();
            TabletUsbState st = ProbeTabletUsbState(payload->desc, &payload->serial);
            if (!g.usb_watch_stop.load() && g.hwnd) {
                PostMessageW(g.hwnd, WM_APP_USB_STATE, static_cast<WPARAM>(st), reinterpret_cast<LPARAM>(payload));
            } else {
                delete payload;
            }
        }
    });
}

void StopUsbWatcher() {
    g.usb_watch_stop.store(true);
    g.usb_cv.notify_all();
    if (g.usb_watch_thread.joinable()) {
        g.usb_watch_thread.join();
    }
}

void SyncUiFromSettings() {
    g.updating_ui = true;
    UpdateLayoutComboLabels();
    SendMessageW(g.cmb_layout, CB_SETCURSEL, static_cast<WPARAM>(g.settings.layout), 0);
    int fps_idx = (g.settings.fps >= 138) ? 0 : (g.settings.fps >= 110 ? 1 : (g.settings.fps >= 85 ? 2 : 3));
    SendMessageW(g.cmb_fps, CB_SETCURSEL, fps_idx, 0);
    SendMessageW(g.cmb_codec, CB_SETCURSEL, (g.settings.codec == proto::VideoCodec::H264_8Bit) ? 1 : 0, 0);
    SendMessageW(g.trk_bitrate, TBM_SETPOS, TRUE, g.settings.bitrate_mbps);

    SendMessageW(g.cmb_hdr_mode, CB_SETCURSEL, g.settings.hdr.hdr_mode, 0);
    SendMessageW(g.trk_peak, TBM_SETPOS, TRUE, g.settings.hdr.max_luminance_nits);
    SendMessageW(g.trk_fall, TBM_SETPOS, TRUE, g.settings.hdr.max_fall_nits);
    SendMessageW(g.trk_sdr_white, TBM_SETPOS, TRUE, g.settings.hdr.sdr_white_nits);

    SendMessageW(g.cmb_audio_mode, CB_SETCURSEL, static_cast<WPARAM>(g.settings.audio_mode), 0);
    SendMessageW(g.cmb_audio_fmt, CB_SETCURSEL, static_cast<WPARAM>(g.settings.audio_format), 0);
    SendMessageW(g.cmb_input_mode, CB_SETCURSEL, static_cast<WPARAM>(g.settings.input_mode), 0);
    SendMessageW(g.chk_game_guard, BM_SETCHECK, g.settings.game_guard_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g.chk_auto_adb, BM_SETCHECK, g.settings.auto_adb_reverse ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g.chk_force_cfr, BM_SETCHECK, g.settings.force_cfr ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g.chk_auto_vdd, BM_SETCHECK, g.auto_manage_vdd ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g.chk_auto_start) SendMessageW(g.chk_auto_start, BM_SETCHECK, g.auto_start ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g.chk_auto_usb) SendMessageW(g.chk_auto_usb, BM_SETCHECK, g.auto_start_on_usb ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g.chk_start_menu) SendMessageW(g.chk_start_menu, BM_SETCHECK, g.start_menu_shortcut ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g.chk_auto_profile) SendMessageW(g.chk_auto_profile, BM_SETCHECK, g.auto_profile_match ? BST_CHECKED : BST_UNCHECKED, 0);
    UpdateProfileLabel();
    UpdateUsbWatchLabel();
    UpdateSliderLabels();
    g.updating_ui = false;
}

void ApplyProfileToUi(const DeviceProfile& prof, bool try_apply_display_mode) {
    g.active_profile = prof;
    g.settings.fps = prof.max_refresh_hz;
    g.settings.bitrate_mbps = prof.recommended_bitrate_mbps;
    g.settings.codec = prof.recommended_codec;
    SyncUiFromSettings();
    SaveSettings();

    if (try_apply_display_mode) {
        uint32_t tw = prof.panel_width, th = prof.panel_height;
        TargetSizeForLayout(g.settings.layout, tw, th);
        for (const auto& d : g.displays) {
            if (d.is_virtual) {
                std::wstring mode_msg;
                if (ApplyDisplayMode(d.device_name, tw, th, prof.max_refresh_hz, mode_msg)) {
                    AppendLog(L"[档案] " + mode_msg);
                } else {
                    AppendLog(L"[档案] 虚拟副屏尚未包含新分辨率 " + std::to_wstring(tw) + L"x" + std::to_wstring(th) + L"，请点击一次「启用虚拟副屏」注册。");
                }
                break;
            }
        }
    }
    g.session.UpdateSettingsLive(g.settings);
}

void StartProfileScanAsync(bool manual) {
    if (g.profile_scan_in_progress) return;
    g.profile_scan_in_progress = true;
    if (g.btn_scan_profile) EnableWindow(g.btn_scan_profile, FALSE);
    AppendLog(manual ? L"[档案] 正在手动扫描设备屏幕参数与 USB 接口速率..." : L"[档案] 检测到新设备，正在自动扫描并固定配置...");
    std::wstring target_serial = g.settings.target_adb_serial;
    std::thread([target_serial]() {
        auto* prof = new DeviceProfile();
        std::wstring log;
        bool ok = ScanConnectedDeviceProfile(*prof, log, target_serial);
        if (ok) {
            SaveDeviceProfile(*prof);
        }
        auto* msg = new std::wstring(std::move(log));
        PostMessageW(g.hwnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(msg));
        if (ok) {
            PostMessageW(g.hwnd, WM_APP_PROFILE_SCANNED, 1, reinterpret_cast<LPARAM>(prof));
        } else {
            delete prof;
            PostMessageW(g.hwnd, WM_APP_PROFILE_SCANNED, 0, 0);
        }
    }).detach();
}

void ReadSettingsFromUi(bool commit_live = true) {
    if (g.updating_ui) return;
    int disp_sel = static_cast<int>(SendMessageW(g.cmb_display, CB_GETCURSEL, 0, 0));
    if (disp_sel >= 0) g.settings.output_index = disp_sel;

    int layout_sel = static_cast<int>(SendMessageW(g.cmb_layout, CB_GETCURSEL, 0, 0));
    if (layout_sel >= 0) g.settings.layout = static_cast<proto::DisplayLayoutMode>(layout_sel);

    int fps_sel = static_cast<int>(SendMessageW(g.cmb_fps, CB_GETCURSEL, 0, 0));
    g.settings.fps = (fps_sel == 3) ? 60 : (fps_sel == 2 ? 90 : (fps_sel == 1 ? 120 : 144));

    int codec_sel = static_cast<int>(SendMessageW(g.cmb_codec, CB_GETCURSEL, 0, 0));
    g.settings.codec = (codec_sel == 1) ? proto::VideoCodec::H264_8Bit : proto::VideoCodec::Hevc_8Bit;

    g.settings.bitrate_mbps = static_cast<uint32_t>(SendMessageW(g.trk_bitrate, TBM_GETPOS, 0, 0));
    g.settings.hdr.hdr_mode = static_cast<uint8_t>(std::max(0, static_cast<int>(SendMessageW(g.cmb_hdr_mode, CB_GETCURSEL, 0, 0))));
    g.settings.hdr.max_luminance_nits = static_cast<uint16_t>(SendMessageW(g.trk_peak, TBM_GETPOS, 0, 0));
    g.settings.hdr.max_fall_nits = static_cast<uint16_t>(SendMessageW(g.trk_fall, TBM_GETPOS, 0, 0));
    g.settings.hdr.sdr_white_nits = static_cast<uint16_t>(SendMessageW(g.trk_sdr_white, TBM_GETPOS, 0, 0));

    int audio_sel = static_cast<int>(SendMessageW(g.cmb_audio_mode, CB_GETCURSEL, 0, 0));
    if (audio_sel >= 0) g.settings.audio_mode = static_cast<proto::AudioMode>(audio_sel);
    int afmt_sel = static_cast<int>(SendMessageW(g.cmb_audio_fmt, CB_GETCURSEL, 0, 0));
    if (afmt_sel >= 0) g.settings.audio_format = static_cast<proto::AudioFormat>(afmt_sel);

    int in_sel = static_cast<int>(SendMessageW(g.cmb_input_mode, CB_GETCURSEL, 0, 0));
    if (in_sel >= 0) g.settings.input_mode = static_cast<proto::InputMode>(in_sel);

    g.settings.game_guard_enabled = (SendMessageW(g.chk_game_guard, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g.settings.auto_adb_reverse = (SendMessageW(g.chk_auto_adb, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g.settings.force_cfr = (SendMessageW(g.chk_force_cfr, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g.auto_manage_vdd = (SendMessageW(g.chk_auto_vdd, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (g.chk_auto_profile) {
        g.auto_profile_match = (SendMessageW(g.chk_auto_profile, BM_GETCHECK, 0, 0) == BST_CHECKED);
    }

    UpdateSliderLabels();
    if (commit_live) {
        SaveSettings();
        g.session.UpdateSettingsLive(g.settings);
    }
}

void CheckTabletAsync() {
    TriggerUsbProbe(0);
}

void StartSession(bool is_auto) {
    if (g.session.IsRunning() || g.pending_start_after_vdd) return;
    KillTimer(g.hwnd, kTimerAutoReconnect);
    g.manual_stop_requested = false;
    g.session_was_connected = false;
    if (!is_auto) {
        g.reconnect_attempts = 0;
    }
    ReadSettingsFromUi();
    RefreshDisplays();
    bool has_virtual = false;
    for (const auto& d : g.displays) {
        if (d.is_virtual) { has_virtual = true; break; }
    }
    if (g.auto_manage_vdd && !has_virtual) {
        uint32_t tw = 3200, th = 2136;
        TargetSizeForLayout(g.settings.layout, tw, th);
        uint32_t tfps = g.settings.fps;
        bool thdr = (g.settings.hdr.hdr_mode != static_cast<uint8_t>(proto::HdrMode::Sdr));
        g.pending_start_after_vdd = true;
        g.pending_start_is_auto = is_auto;
        g.vdd_op_in_progress = true;
        EnableWindow(g.btn_enable_vdd, FALSE);
        EnableWindow(g.btn_disable_vdd, FALSE);
        AppendLog(is_auto
            ? L"[虚拟屏] 检测到平板连接且未开启虚拟副屏，正在自动打开虚拟副屏（如弹出 UAC 请点『是』）..."
            : L"[虚拟屏] 未检测到虚拟副屏，正在自动打开虚拟副屏（如弹出 UAC 请点『是』）...");
        UpdateTrayTooltip(L"Virtual Display Ultra — 正在自动打开虚拟副屏...");
        std::thread([tw, th, tfps, thdr]() {
            std::wstring msg;
            bool ok = EnableVirtualDisplay(tw, th, tfps, thdr, msg);
            auto* p = new std::wstring(msg);
            PostMessageW(g.hwnd, WM_APP_VDD_RESULT, ok ? 1 : 0, reinterpret_cast<LPARAM>(p));
        }).detach();
    } else {
        g.settings.allow_primary_fallback = !g.auto_manage_vdd;
        if (g.session.Start(g.settings)) {
            SetWindowTextW(g.btn_start_stop, L"停止服务");
            UpdateTrayTooltip(L"Virtual Display Ultra — 正在连接平板...");
        }
    }
}

void StopSession(bool manual_stop) {
    KillTimer(g.hwnd, kTimerAutoReconnect);
    g.session_was_connected = false;
    if (manual_stop) {
        g.manual_stop_requested = true;
        g.reconnect_attempts = 0;
        g.suppress_auto_start_until_unplug = true;
    }
    if (g.session.IsRunning()) {
        g.session.Stop();
    }
    SetWindowTextW(g.btn_start_stop, L"启动副屏服务");
    UpdateTrayTooltip(L"Virtual Display Ultra — 等待 USB 接入");
    if (manual_stop && g.auto_manage_vdd && g.vdd_enabled_by_us) {
        g.vdd_enabled_by_us = false;
        RecallAllWindowsToPrimary();
        AppendLog(L"正在自动关闭 2 号虚拟副屏（恢复单屏）...");
        DisableVirtualDisplayAsync();
    }
}

void ApplyAutoStartToggle(bool enable) {
    std::wstring err;
    if (SetAutoStartEnabled(enable, err)) {
        g.auto_start = enable;
        if (enable && !err.empty()) {
            AppendLog(L"[启动] " + err);
        } else {
            AppendLog(enable
                ? L"[启动] 已开启 Windows 免 UAC 管理员开机自启动（登录自动最小化到托盘，插线秒开虚拟屏）。"
                : L"[启动] 已关闭 Windows 开机自启动。");
        }
    } else {
        g.auto_start = IsAutoStartEnabled();
        AppendLog(L"[启动] " + err);
        MessageBoxW(g.hwnd, err.c_str(), L"Virtual Display Ultra 开机自启动", MB_ICONWARNING);
    }
    SyncUiFromSettings();
    SaveSettings();
}

void ApplyStartMenuToggle(bool enable) {
    std::wstring err;
    if (SetStartMenuShortcut(enable, err)) {
        g.start_menu_shortcut = enable;
        AppendLog(enable
            ? L"[开始菜单] 已创建开始菜单快捷方式：Virtual Display Ultra。"
            : L"[开始菜单] 已从开始菜单移除快捷方式。");
    } else {
        g.start_menu_shortcut = HasStartMenuShortcut();
        AppendLog(L"[开始菜单] " + err);
        MessageBoxW(g.hwnd, err.c_str(), L"Virtual Display Ultra 开始菜单", MB_ICONWARNING);
    }
    SyncUiFromSettings();
}

void ApplyAutoUsbToggle(bool enable) {
    g.auto_start_on_usb = enable;
    if (enable) {
        g.suppress_auto_start_until_unplug = false;
        g.usb_device_ready = false;
        AppendLog(L"[USB自动] 已开启：插上平板 USB 将自动开启副屏并拉起平板端。");
        TriggerUsbProbe(0);
    } else {
        AppendLog(L"[USB自动] 已关闭。");
    }
    SyncUiFromSettings();
    SaveSettings();
}

void ApplyAutoVddToggle(bool enable) {
    g.auto_manage_vdd = enable;
    UpdateVddStatusLabel();
    SyncUiFromSettings();
    SaveSettings();
    AppendLog(enable
        ? L"[虚拟屏] 已开启「连接副屏自动打开虚拟屏」：平板连接时若无虚拟屏将自动打开。"
        : L"[虚拟屏] 已关闭「连接副屏自动打开虚拟屏」。");
    if (enable && g.auto_start_on_usb && g.usb_device_ready && !g.session.IsRunning() && !g.pending_start_after_vdd) {
        g.suppress_auto_start_until_unplug = false;
        StartSession(true);
    }
}

void ShowTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示控制中心");
    AppendMenuW(menu, MF_STRING, ID_TRAY_TOGGLE_START, g.session.IsRunning() ? L"停止副屏服务" : L"启动副屏服务");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.auto_start ? MF_CHECKED : 0), ID_TRAY_AUTO_START, L"开机自启动（免UAC托盘）");
    AppendMenuW(menu, MF_STRING | (g.auto_start_on_usb ? MF_CHECKED : 0), ID_TRAY_AUTO_USB, L"插上 USB 自动开启副屏");
    AppendMenuW(menu, MF_STRING | (g.auto_manage_vdd ? MF_CHECKED : 0), ID_TRAY_AUTO_VDD, L"连接自动开/拔出关机自动关虚拟屏");
    AppendMenuW(menu, MF_STRING | (g.start_menu_shortcut ? MF_CHECKED : 0), ID_TRAY_START_MENU, L"添加到开始菜单");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_RECALL_WINDOWS, L"一键收回所有窗口到主屏 (Ctrl+Alt+Home)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"彻底退出 Virtual Display Ultra");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void BuildUi(HWND hwnd) {
    g.hwnd = hwnd;
    g.dpi = GetDpiForWindow(hwnd);
    g.font = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g.font_bold = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");

    // 1. Connection & Startup group (+30px height for universal auto-profile row)
    MakeCtrl(L"BUTTON", L"连接与设备控制（支持任意 Android 平板/手机，请先退出 SuperDisplay 避免 ADB 冲突）", BS_GROUPBOX, 16, 12, 872, 136);
    g.lbl_tablet = MakeCtrl(L"STATIC", L"正在检测 Android 设备...", 0, 30, 42, 410, 24, 0, true);
    g.btn_refresh_dev = MakeCtrl(L"BUTTON", L"刷新设备", BS_PUSHBUTTON, 452, 36, 92, 32, ID_BTN_REFRESH_DEV);
    g.btn_install_apk = MakeCtrl(L"BUTTON", L"安装/推送 APK", BS_PUSHBUTTON, 552, 36, 118, 32, ID_BTN_INSTALL_APK);
    g.btn_start_stop = MakeCtrl(L"BUTTON", L"启动副屏服务", BS_DEFPUSHBUTTON, 678, 36, 112, 32, ID_BTN_START_STOP, true);
    g.btn_idr = MakeCtrl(L"BUTTON", L"刷新帧", BS_PUSHBUTTON, 798, 36, 76, 32, ID_BTN_IDR);

    g.chk_auto_start = MakeCtrl(L"BUTTON", L"开机自启动（免UAC托盘）", BS_AUTOCHECKBOX, 30, 78, 210, 24, ID_CHK_AUTO_START);
    g.chk_auto_usb = MakeCtrl(L"BUTTON", L"插上 USB 自动开启副屏", BS_AUTOCHECKBOX, 246, 78, 188, 24, ID_CHK_AUTO_USB);
    g.chk_start_menu = MakeCtrl(L"BUTTON", L"添加到开始菜单", BS_AUTOCHECKBOX, 440, 78, 132, 24, ID_CHK_START_MENU);
    g.lbl_usb_watch = MakeCtrl(L"STATIC", L"USB 监听：已开启（关闭窗口将驻留托盘）", 0, 578, 80, 296, 22);

    g.chk_auto_profile = MakeCtrl(L"BUTTON", L"扫描屏幕性能并自动匹配（按设备固定）", BS_AUTOCHECKBOX, 30, 110, 278, 24, ID_CHK_AUTO_PROFILE);
    g.btn_scan_profile = MakeCtrl(L"BUTTON", L"扫描并固定设备配置", BS_PUSHBUTTON, 314, 107, 148, 28, ID_BTN_SCAN_PROFILE);
    g.lbl_profile = MakeCtrl(L"STATIC", L"设备档案：未锁定", 0, 474, 111, 400, 22);

    // 2. Display & Encoding group (+30px offset)
    MakeCtrl(L"BUTTON", L"显示与编码设置", BS_GROUPBOX, 16, 158, 872, 174);
    MakeCtrl(L"STATIC", L"采集屏幕：", 0, 32, 186, 80, 22);
    g.cmb_display = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 112, 182, 646, 200, ID_CMB_DISPLAY);
    g.btn_refresh_disp = MakeCtrl(L"BUTTON", L"刷新屏幕", BS_PUSHBUTTON, 770, 181, 102, 27, ID_BTN_REFRESH_DISP);

    g.lbl_vdd_status = MakeCtrl(L"STATIC", L"虚拟副屏：检测中...", 0, 32, 220, 210, 22, 0, true);
    g.btn_enable_vdd = MakeCtrl(L"BUTTON", L"启用虚拟副屏", BS_PUSHBUTTON, 248, 214, 104, 28, ID_BTN_ENABLE_VDD);
    g.btn_disable_vdd = MakeCtrl(L"BUTTON", L"禁用虚拟副屏", BS_PUSHBUTTON, 358, 214, 104, 28, ID_BTN_DISABLE_VDD);
    g.btn_open_disp_settings = MakeCtrl(L"BUTTON", L"打开 Windows 显示设置", BS_PUSHBUTTON, 468, 214, 164, 28, ID_BTN_OPEN_DISPLAY_SETTINGS);
    g.chk_auto_vdd = MakeCtrl(L"BUTTON", L"连接自动开/拔出关机自动关虚拟屏", BS_AUTOCHECKBOX, 642, 217, 236, 24, ID_CHK_AUTO_VDD);

    MakeCtrl(L"STATIC", L"显示布局：", 0, 32, 256, 80, 22);
    g.cmb_layout = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 112, 252, 210, 200, ID_CMB_LAYOUT);
    AddItems(g.cmb_layout, { L"满屏铺满 (3200×2136)", L"避刘海安全区 (3200×2092)", L"竖屏 (2136×3200)" });

    MakeCtrl(L"STATIC", L"刷新率：", 0, 342, 256, 62, 22);
    g.cmb_fps = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 404, 252, 108, 200, ID_CMB_FPS);
    AddItems(g.cmb_fps, { L"144 Hz", L"120 Hz", L"90 Hz", L"60 Hz" });

    MakeCtrl(L"STATIC", L"编码器：", 0, 524, 256, 58, 22);
    g.cmb_codec = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 584, 252, 128, 200, ID_CMB_CODEC);
    AddItems(g.cmb_codec, { L"HEVC (H.265)", L"H.264 (AVC)" });

    g.chk_auto_adb = MakeCtrl(L"BUTTON", L"自动拉起平板并直连", BS_AUTOCHECKBOX, 722, 254, 154, 24, ID_CHK_AUTO_ADB);

    MakeCtrl(L"STATIC", L"目标码率：", 0, 32, 294, 80, 22);
    g.trk_bitrate = MakeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 112, 289, 470, 28, ID_TRK_BITRATE);
    SendMessageW(g.trk_bitrate, TBM_SETRANGE, TRUE, MAKELONG(20, 300));
    SendMessageW(g.trk_bitrate, TBM_SETTICFREQ, 20, 0);
    g.lbl_bitrate = MakeCtrl(L"STATIC", L"250 Mbps", 0, 590, 294, 92, 22, 0, true);
    g.chk_force_cfr = MakeCtrl(L"BUTTON", L"强制锁定 120 帧 (CFR)", BS_AUTOCHECKBOX, 690, 292, 182, 24, ID_CHK_FORCE_CFR);

    // 3. HDR & Luminance group (+30px offset)
    MakeCtrl(L"BUTTON", L"HDR 标准与屏幕激发亮度（双端联动设置）", BS_GROUPBOX, 16, 342, 872, 160);
    MakeCtrl(L"STATIC", L"HDR 标准：", 0, 32, 370, 80, 22);
    g.cmb_hdr_mode = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 112, 366, 186, 200, ID_CMB_HDR_MODE);
    AddItems(g.cmb_hdr_mode, { L"SDR (BT.709)", L"HDR10 (ST.2084 PQ)", L"HLG (ARIB STD-B67)", L"HDR10+ (动态元数据)" });

    g.btn_preset_500 = MakeCtrl(L"BUTTON", L"护眼 500", BS_PUSHBUTTON, 320, 365, 86, 28, ID_BTN_PRESET_500);
    g.btn_preset_1000 = MakeCtrl(L"BUTTON", L"均衡 1000", BS_PUSHBUTTON, 414, 365, 92, 28, ID_BTN_PRESET_1000);
    g.btn_preset_1600 = MakeCtrl(L"BUTTON", L"极限 1600", BS_PUSHBUTTON, 514, 365, 92, 28, ID_BTN_PRESET_1600);
    g.btn_apply_hdr = MakeCtrl(L"BUTTON", L"应用 HDR / 亮度", BS_PUSHBUTTON, 738, 365, 134, 28, ID_BTN_APPLY_HDR);

    MakeCtrl(L"STATIC", L"峰值激发亮度：", 0, 32, 406, 106, 22);
    g.trk_peak = MakeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ, 142, 401, 616, 28, ID_TRK_PEAK_NIT);
    SendMessageW(g.trk_peak, TBM_SETRANGE, TRUE, MAKELONG(300, 1600));
    g.lbl_peak = MakeCtrl(L"STATIC", L"1000 nit", 0, 770, 406, 100, 22, 0, true);

    MakeCtrl(L"STATIC", L"全屏持续亮度：", 0, 32, 438, 106, 22);
    g.trk_fall = MakeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ, 142, 433, 616, 28, ID_TRK_FALL_NIT);
    SendMessageW(g.trk_fall, TBM_SETRANGE, TRUE, MAKELONG(200, 900));
    g.lbl_fall = MakeCtrl(L"STATIC", L"600 nit", 0, 770, 438, 100, 22, 0, true);

    MakeCtrl(L"STATIC", L"SDR 白点亮度：", 0, 32, 470, 106, 22);
    g.trk_sdr_white = MakeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ, 142, 465, 616, 28, ID_TRK_SDR_WHITE);
    SendMessageW(g.trk_sdr_white, TBM_SETRANGE, TRUE, MAKELONG(80, 400));
    g.lbl_sdr_white = MakeCtrl(L"STATIC", L"200 nit", 0, 770, 470, 100, 22, 0, true);

    // 4. Audio & Input side-by-side (+30px offset)
    MakeCtrl(L"BUTTON", L"声音设定（可彻底关闭）", BS_GROUPBOX, 16, 512, 428, 102);
    MakeCtrl(L"STATIC", L"输出模式：", 0, 32, 541, 76, 22);
    g.cmb_audio_mode = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 112, 537, 314, 200, ID_CMB_AUDIO_MODE);
    AddItems(g.cmb_audio_mode, { L"关闭（零线程 / 零带宽开销）", L"仅平板发声（独立扬声器）", L"PC + 平板同步镜像" });
    MakeCtrl(L"STATIC", L"音频格式：", 0, 32, 576, 76, 22);
    g.cmb_audio_fmt = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 112, 572, 314, 200, ID_CMB_AUDIO_FMT);
    AddItems(g.cmb_audio_fmt, { L"Opus 2.5ms 超低延迟", L"无损 PCM (48kHz / 24-bit)" });

    MakeCtrl(L"BUTTON", L"手写笔与触控（独立开关，严禁常驻）", BS_GROUPBOX, 460, 512, 428, 102);
    MakeCtrl(L"STATIC", L"输入模式：", 0, 476, 541, 76, 22);
    g.cmb_input_mode = MakeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 556, 537, 314, 200, ID_CMB_INPUT_MODE);
    AddItems(g.cmb_input_mode, { L"关闭（不创建句柄 / 零常驻）", L"仅手写笔（屏蔽手指）", L"仅触控", L"手写笔 + 触控（防误触）" });
    g.chk_game_guard = MakeCtrl(L"BUTTON", L"反作弊游戏保护模式（全屏游戏自动销毁输入句柄）", BS_AUTOCHECKBOX, 476, 574, 396, 24, ID_CHK_GAME_GUARD);

    // 5. Telemetry & Log (+30px offset)
    MakeCtrl(L"BUTTON", L"实时状态与运行日志", BS_GROUPBOX, 16, 624, 872, 186);
    g.lbl_telemetry = MakeCtrl(L"STATIC", L"状态：待机 | FPS: 0.0 | 码率: 0.0 Mbps | 编码: 0.00 ms | 声音: 关 | 手写笔句柄: 未创建", 0, 32, 648, 840, 22, 0, true);
    g.edit_log = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        S(30), S(674), S(844), S(122),
        hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(g.edit_log, WM_SETFONT, reinterpret_cast<WPARAM>(g.font), TRUE);

    LoadSettings();
    RefreshDisplays();
    SyncUiFromSettings();

    SessionCallbacks cbs;
    cbs.on_log = [](const std::wstring& msg) {
        auto* p = new std::wstring(msg);
        PostMessageW(g.hwnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(p));
    };
    cbs.on_status = [](const std::wstring& state, double fps, double mbps, double enc_ms, bool connected) {
        auto* p = new StatusPayload{ state, fps, mbps, enc_ms, connected };
        PostMessageW(g.hwnd, WM_APP_STATUS, 0, reinterpret_cast<LPARAM>(p));
    };
    cbs.on_remote_toggle = [](const proto::FeatureToggle& tog) {
        auto* p = new proto::FeatureToggle(tog);
        PostMessageW(g.hwnd, WM_APP_REMOTE_TOGGLE, 0, reinterpret_cast<LPARAM>(p));
    };
    g.session.SetCallbacks(std::move(cbs));

    AddTrayIcon(hwnd);

    DEV_BROADCAST_DEVICEINTERFACE_W dbf{};
    dbf.dbcc_size = sizeof(dbf);
    dbf.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    dbf.dbcc_classguid = kUsbDeviceInterfaceGuid;
    g.dev_notify = RegisterDeviceNotificationW(hwnd, &dbf, DEVICE_NOTIFY_WINDOW_HANDLE);

    StartUsbWatcher();
    TriggerUsbProbe(300);

    RegisterHotKey(hwnd, kHotkeyRecallWindows, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_HOME);

    AppendLog(L"Virtual Display Ultra 控制中心已就绪。默认声音=关闭、手写笔=关闭（非驻留）。");
    AppendLog(L"[快捷键] 按 Ctrl + Alt + Home 可随时一键将副屏所有窗口收回主屏。");
    if (g.auto_start_on_usb) {
        AppendLog(L"[USB自动] 正在监听平板 USB 接入；关闭窗口时将最小化到右下角系统托盘。");
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        BuildUi(hwnd);
        return 0;

    case WM_HSCROLL:
        ReadSettingsFromUi(LOWORD(wParam) != TB_THUMBTRACK);
        return 0;

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (code == CBN_SELCHANGE) {
            int prev_output = g.settings.output_index;
            ReadSettingsFromUi();
            if (id == ID_CMB_DISPLAY && g.session.IsRunning() && g.settings.output_index != prev_output) {
                AppendLog(L"[显示] 检测到切换采集显示器，正在重启串流并重连平板...");
                g.session.Stop();
                g.settings.allow_primary_fallback = true;
                if (g.session.Start(g.settings)) {
                    SetWindowTextW(g.btn_start_stop, L"停止服务");
                    if (g.settings.auto_adb_reverse) {
                        std::thread([]() {
                            Sleep(450);
                            std::wstring log;
                            LaunchTabletClientAutoConnect(log);
                            auto* msg = new std::wstring(std::move(log));
                            PostMessageW(g.hwnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(msg));
                        }).detach();
                    }
                }
            }
            return 0;
        }
        switch (id) {
        case ID_BTN_REFRESH_DEV:
            InvalidateAdbClientCache();
            SetWindowTextW(g.lbl_tablet, L"正在检测平板...");
            CheckTabletAsync();
            break;
        case ID_BTN_REFRESH_DISP:
            RefreshDisplays();
            AppendLog(L"已刷新显示器列表。");
            break;
        case ID_BTN_ENABLE_VDD: {
            if (g.vdd_op_in_progress) break;
            ReadSettingsFromUi();
            uint32_t tw = 3200, th = 2136;
            TargetSizeForLayout(g.settings.layout, tw, th);
            uint32_t tfps = g.settings.fps;
            bool thdr = (g.settings.hdr.hdr_mode != static_cast<uint8_t>(proto::HdrMode::Sdr));
            g.vdd_op_in_progress = true;
            EnableWindow(g.btn_enable_vdd, FALSE);
            EnableWindow(g.btn_disable_vdd, FALSE);
            AppendLog(L"正在启用 2 号虚拟副屏并配置分辨率（如弹出 UAC 请点『是』）...");
            std::thread([tw, th, tfps, thdr]() {
                std::wstring msg;
                bool ok = EnableVirtualDisplay(tw, th, tfps, thdr, msg);
                auto* p = new std::wstring(msg);
                PostMessageW(g.hwnd, WM_APP_VDD_RESULT, ok ? 1 : 0, reinterpret_cast<LPARAM>(p));
            }).detach();
            break;
        }
        case ID_BTN_DISABLE_VDD: {
            if (g.session.IsRunning()) {
                g.session.Stop();
                SetWindowTextW(g.btn_start_stop, L"启动副屏服务");
            }
            RecallAllWindowsToPrimary();
            AppendLog(L"正在禁用 2 号虚拟副屏并恢复单屏状态...");
            DisableVirtualDisplayAsync();
            break;
        }
        case ID_BTN_OPEN_DISPLAY_SETTINGS:
            ShellExecuteW(nullptr, L"open", L"ms-settings:display", nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case ID_BTN_INSTALL_APK: {
            EnableWindow(g.btn_install_apk, FALSE);
            AppendLog(L"正在尝试安装/推送 APK 到已连接的 Android 平板...");
            std::wstring preferred = g.settings.target_adb_serial;
            std::thread([preferred]() {
                std::wstring result;
                bool ok = InstallOrPushApk(DefaultApkPath(), result, preferred);
                if (ok) {
                    InvalidateAdbClientCache();
                    TriggerUsbProbe(500);
                }
                auto* logMsg = new std::wstring(ok ? L"APK 操作完成。" : L"APK 操作失败。");
                PostMessageW(g.hwnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(logMsg));
                MessageBoxW(g.hwnd, result.c_str(), ok ? L"Virtual Display Ultra 安装提示" : L"Virtual Display Ultra 安装失败",
                    ok ? MB_ICONINFORMATION : MB_ICONWARNING);
                EnableWindow(g.btn_install_apk, TRUE);
            }).detach();
            break;
        }
        case ID_BTN_START_STOP:
            if (g.session.IsRunning()) {
                StopSession(true);
            } else {
                StartSession(false);
            }
            break;
        case ID_CHK_AUTO_START:
            ApplyAutoStartToggle(SendMessageW(g.chk_auto_start, BM_GETCHECK, 0, 0) == BST_CHECKED);
            break;
        case ID_CHK_AUTO_USB:
            ApplyAutoUsbToggle(SendMessageW(g.chk_auto_usb, BM_GETCHECK, 0, 0) == BST_CHECKED);
            break;
        case ID_CHK_START_MENU:
            ApplyStartMenuToggle(SendMessageW(g.chk_start_menu, BM_GETCHECK, 0, 0) == BST_CHECKED);
            break;
        case ID_CHK_AUTO_PROFILE:
            ReadSettingsFromUi(true);
            break;
        case ID_BTN_SCAN_PROFILE:
            StartProfileScanAsync(true);
            break;
        case ID_TRAY_SHOW:
            ShowMainWindow(hwnd);
            break;
        case ID_TRAY_TOGGLE_START:
            if (g.session.IsRunning()) {
                StopSession(true);
            } else {
                StartSession(false);
            }
            break;
        case ID_TRAY_AUTO_START:
            ApplyAutoStartToggle(!g.auto_start);
            break;
        case ID_TRAY_AUTO_USB:
            ApplyAutoUsbToggle(!g.auto_start_on_usb);
            break;
        case ID_TRAY_AUTO_VDD:
            ApplyAutoVddToggle(!g.auto_manage_vdd);
            break;
        case ID_TRAY_START_MENU:
            ApplyStartMenuToggle(!g.start_menu_shortcut);
            break;
        case ID_TRAY_RECALL_WINDOWS: {
            int moved = RecallAllWindowsToPrimary();
            AppendLog(L"[快捷键] 已将 " + std::to_wstring(moved) + L" 个副屏窗口收回主屏。");
            break;
        }
        case ID_TRAY_EXIT:
            g.force_exit = true;
            DestroyWindow(hwnd);
            break;
        case ID_BTN_IDR:
            g.session.RequestKeyFrame();
            AppendLog(L"已请求刷新关键帧 (IDR)。");
            break;
        case ID_BTN_PRESET_500:
            g.settings.hdr.max_luminance_nits = 500;
            g.settings.hdr.max_fall_nits = 400;
            SyncUiFromSettings();
            SaveSettings();
            g.session.UpdateSettingsLive(g.settings);
            break;
        case ID_BTN_PRESET_1000:
            g.settings.hdr.max_luminance_nits = 1000;
            g.settings.hdr.max_fall_nits = 650;
            SyncUiFromSettings();
            SaveSettings();
            g.session.UpdateSettingsLive(g.settings);
            break;
        case ID_BTN_PRESET_1600:
            g.settings.hdr.max_luminance_nits = 1600;
            g.settings.hdr.max_fall_nits = 900;
            SyncUiFromSettings();
            SaveSettings();
            g.session.UpdateSettingsLive(g.settings);
            break;
        case ID_BTN_APPLY_HDR:
            ReadSettingsFromUi();
            AppendLog(L"已保存并向平板同步 HDR 标准与激发亮度参数。");
            break;
        case ID_CHK_AUTO_VDD:
            ApplyAutoVddToggle(SendMessageW(g.chk_auto_vdd, BM_GETCHECK, 0, 0) == BST_CHECKED);
            break;
        case ID_CHK_GAME_GUARD:
        case ID_CHK_AUTO_ADB:
        case ID_CHK_FORCE_CFR:
            ReadSettingsFromUi();
            break;
        default:
            break;
        }
        return 0;
    }

    case WM_APP_LOG: {
        auto* p = reinterpret_cast<std::wstring*>(lParam);
        if (wParam == 1) {
            SetWindowTextW(g.lbl_tablet, p->c_str());
        } else {
            AppendLog(*p);
        }
        delete p;
        return 0;
    }

    case WM_APP_STATUS: {
        auto* p = reinterpret_cast<StatusPayload*>(lParam);
        wchar_t buf[256]{};
        _snwprintf_s(buf, _TRUNCATE,
            L"状态：%s | FPS: %.1f | 码率: %.1f Mbps | 编码: %.2f ms | 声音: %s | 输入句柄: %s",
            p->state.c_str(), p->fps, p->mbps, p->enc_ms,
            g.settings.audio_mode == proto::AudioMode::Off ? L"关" : L"待启用",
            g.session.IsConnected() ? g.session.InputStatusLabel().c_str() : L"未创建(非驻留)");
        SetWindowTextW(g.lbl_telemetry, buf);
        if (p->connected) {
            g.session_was_connected = true;
            g.reconnect_attempts = 0;
            KillTimer(hwnd, kTimerAutoReconnect);
            UpdateTrayTooltip(L"Virtual Display Ultra — 已连接平板");
        } else if (!g.session.IsRunning()) {
            SetWindowTextW(g.btn_start_stop, L"启动副屏服务");
            if (g.session_was_connected && !g.manual_stop_requested && !g.force_exit &&
                !g.is_shutdown && !g.suppress_auto_start_until_unplug &&
                g.auto_start_on_usb && g.usb_device_ready) {
                g.session_was_connected = false;
                if (g.reconnect_attempts < 5) {
                    ++g.reconnect_attempts;
                    UINT delay_ms = (g.reconnect_attempts == 1) ? 1200u : 2500u;
                    AppendLog(L"[自愈] 检测到串流意外中断（如 ADB 隧道重启），正在自动重建隧道并重连（第 " +
                        std::to_wstring(g.reconnect_attempts) + L"/5 次）...");
                    UpdateTrayTooltip(L"Virtual Display Ultra — 正在自动恢复连接...");
                    SetTimer(hwnd, kTimerAutoReconnect, delay_ms, nullptr);
                } else {
                    AppendLog(L"[自愈] 连续自动恢复 5 次未成功，已暂停自动重连；请检查 USB 连接或手动点击「启动副屏服务」。");
                }
            }
        }
        delete p;
        return 0;
    }

    case WM_TIMER:
        if (wParam == kTimerAutoReconnect) {
            KillTimer(hwnd, kTimerAutoReconnect);
            if (!g.session.IsRunning() && !g.pending_start_after_vdd &&
                !g.manual_stop_requested && !g.force_exit && !g.is_shutdown &&
                !g.suppress_auto_start_until_unplug && g.auto_start_on_usb) {
                StartSession(true);
            }
            return 0;
        }
        break;

    case WM_HOTKEY:
        if (wParam == kHotkeyRecallWindows) {
            int moved = RecallAllWindowsToPrimary();
            AppendLog(L"[快捷键] Ctrl+Alt+Home：已将 " + std::to_wstring(moved) + L" 个副屏窗口收回主屏。");
        }
        return 0;

    case WM_APP_VDD_RESULT: {
        auto* p = reinterpret_cast<std::wstring*>(lParam);
        g.vdd_op_in_progress = false;
        EnableWindow(g.btn_enable_vdd, TRUE);
        EnableWindow(g.btn_disable_vdd, TRUE);
        AppendLog(*p);
        RefreshDisplays(wParam == 1);
        if (wParam == 1) {
            g.vdd_enabled_by_us = true;
            if (g.pending_start_after_vdd) {
                g.pending_start_after_vdd = false;
                g.pending_start_is_auto = false;
                g.settings.allow_primary_fallback = false;
                if (g.session.Start(g.settings)) {
                    SetWindowTextW(g.btn_start_stop, L"停止服务");
                    UpdateTrayTooltip(L"Virtual Display Ultra — 正在连接平板...");
                }
            }
        } else if (wParam == 2) {
            g.vdd_enabled_by_us = false;
            g.pending_start_after_vdd = false;
            g.pending_start_is_auto = false;
        } else {
            bool ask_fallback = g.pending_start_after_vdd && !g.pending_start_is_auto;
            bool was_auto = g.pending_start_is_auto;
            g.pending_start_after_vdd = false;
            g.pending_start_is_auto = false;
            if (was_auto) {
                g.suppress_auto_start_until_unplug = true;
                UpdateTrayTooltip(L"Virtual Display Ultra — 等待 USB 接入");
                AppendLog(L"[虚拟屏] 自动打开虚拟副屏未成功（可能取消了 UAC），本次不再重试；重新插拔平板或手动点击「启用虚拟副屏」。");
            } else if (ask_fallback) {
                int ans = MessageBoxW(
                    g.hwnd,
                    L"当前系统预装的旧版小黑盒虚拟屏驱动 (IddCx 1.2) 在 Windows 11 26300 上未能拉起 2 号副屏。\n\n"
                    L"是否先临时使用当前「主屏」立即启动并连接平板（用于测试一键拉起、120帧与HDR修复）？\n\n"
                    L"• 点「是」：立刻启动并自动拉起平板连接\n"
                    L"• 点「否」：取消启动（建议升级官方新版 IddCx 1.10 签名虚拟屏驱动，如 SudoVDA）",
                    L"未检测到 2 号虚拟副屏",
                    MB_YESNO | MB_ICONQUESTION);
                if (ans == IDYES) {
                    g.settings.allow_primary_fallback = true;
                    g.settings.output_index = 0;
                    if (g.session.Start(g.settings)) {
                        SetWindowTextW(g.btn_start_stop, L"停止服务");
                    }
                }
            }
        }
        delete p;
        return 0;
    }

    case WM_APP_REMOTE_TOGGLE: {
        auto* p = reinterpret_cast<proto::FeatureToggle*>(lParam);
        auto tgt = static_cast<proto::ToggleTarget>(p->target);
        if (tgt == proto::ToggleTarget::DisplayLayout) {
            g.settings.layout = static_cast<proto::DisplayLayoutMode>(p->value_u8);
        } else if (tgt == proto::ToggleTarget::HdrLuminance) {
            g.settings.hdr = p->hdr;
        } else if (tgt == proto::ToggleTarget::AudioMode) {
            g.settings.audio_mode = static_cast<proto::AudioMode>(p->value_u8);
        } else if (tgt == proto::ToggleTarget::AudioFormat) {
            g.settings.audio_format = static_cast<proto::AudioFormat>(p->value_u8);
        } else if (tgt == proto::ToggleTarget::InputMode) {
            g.settings.input_mode = static_cast<proto::InputMode>(p->value_u8);
        } else if (tgt == proto::ToggleTarget::GameGuard) {
            g.settings.game_guard_enabled = (p->value_u8 != 0);
        } else if (tgt == proto::ToggleTarget::RefreshRate && p->value_u16 > 0) {
            g.settings.fps = p->value_u16;
        }
        SyncUiFromSettings();
        SaveSettings();
        delete p;
        return 0;
    }

    case WM_APP_SHOW_WINDOW:
        ShowMainWindow(hwnd);
        return 0;

    case WM_APP_TRAY:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
            ShowMainWindow(hwnd);
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            ShowTrayMenu(hwnd);
        }
        return 0;

    case WM_DEVICECHANGE:
        if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE || wParam == DBT_DEVNODES_CHANGED) {
            TriggerUsbProbe(400);
        }
        return TRUE;

    case WM_APP_PROFILE_SCANNED: {
        g.profile_scan_in_progress = false;
        if (g.btn_scan_profile) EnableWindow(g.btn_scan_profile, TRUE);
        if (wParam == 1 && lParam != 0) {
            auto* prof = reinterpret_cast<DeviceProfile*>(lParam);
            ApplyProfileToUi(*prof, true);
            delete prof;
        }
        return 0;
    }

    case WM_APP_USB_STATE: {
        auto state = static_cast<TabletUsbState>(wParam);
        auto* p = reinterpret_cast<UsbProbePayload*>(lParam);
        SetWindowTextW(g.lbl_tablet, p->desc.c_str());
        std::wstring serial = std::move(p->serial);
        delete p;

        if (state == TabletUsbState::Disconnected) {
            KillTimer(hwnd, kTimerAutoReconnect);
            g.session_was_connected = false;
            g.reconnect_attempts = 0;
            bool was_ready = g.usb_device_ready;
            bool was_running = g.session.IsRunning();
            g.usb_device_ready = false;
            g.settings.target_adb_serial.clear();
            g.last_connected_serial.clear();
            g.suppress_auto_start_until_unplug = false;
            if (was_running) {
                AppendLog(L"[USB自动] 副屏平板已断开，正在停止串流...");
                StopSession(false);
            }
            if ((was_ready || was_running) && g.auto_manage_vdd && !g.vdd_op_in_progress) {
                RefreshDisplays();
                bool has_virtual = false;
                for (const auto& d : g.displays) {
                    if (d.is_virtual) { has_virtual = true; break; }
                }
                if (has_virtual) {
                    int moved = RecallAllWindowsToPrimary();
                    AppendLog(L"[虚拟屏] 检测到平板 USB 已拔出，已收回 " + std::to_wstring(moved) + L" 个窗口并正在自动关闭虚拟屏...");
                    DisableVirtualDisplayAsync();
                }
            }
        } else if (state == TabletUsbState::Ready) {
            bool newly_ready = !g.usb_device_ready;
            g.usb_device_ready = true;
            g.settings.target_adb_serial = serial;
            if (!serial.empty() && serial != g.last_connected_serial) {
                g.last_connected_serial = serial;
                DeviceProfile locked_prof;
                if (LoadDeviceProfile(serial, locked_prof)) {
                    ApplyProfileToUi(locked_prof, false);
                    AppendLog(L"[档案] 已加载该设备已锁定的配置：" + FriendlyDeviceName(locked_prof));
                } else if (g.auto_profile_match) {
                    StartProfileScanAsync(false);
                }
            }
            if (g.auto_start_on_usb && !g.session.IsRunning() && !g.pending_start_after_vdd &&
                !g.suppress_auto_start_until_unplug && newly_ready) {
                AppendLog(L"[USB自动] 检测到已安装客户端的副屏设备，正在自动开启副屏...");
                StartSession(true);
            }
        }
        return 0;
    }

    case WM_CLOSE:
        if (!g.force_exit && g.auto_start_on_usb) {
            ShowWindow(hwnd, SW_HIDE);
            if (!g.tray_balloon_shown) {
                g.tray_balloon_shown = true;
                ShowTrayBalloon(
                    L"Virtual Display Ultra 已最小化到托盘",
                    L"插上平板 USB 将自动开启副屏。右键托盘图标可彻底退出。");
            }
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_ENDSESSION:
        g.manual_stop_requested = true;
        KillTimer(hwnd, kTimerAutoReconnect);
        g.is_shutdown = true;
        g.force_exit = true;
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        g.manual_stop_requested = true;
        KillTimer(hwnd, kTimerAutoReconnect);
        UnregisterHotKey(hwnd, kHotkeyRecallWindows);
        StopUsbWatcher();
        if (g.dev_notify) {
            UnregisterDeviceNotification(g.dev_notify);
            g.dev_notify = nullptr;
        }
        RemoveTrayIcon();
        g.session.Stop();
        bool has_active_vdd = false;
        for (const auto& d : g.displays) {
            if (d.is_virtual) { has_active_vdd = true; break; }
        }
        if (g.auto_manage_vdd && (g.vdd_enabled_by_us || has_active_vdd)) {
            RecallAllWindowsToPrimary();
            std::wstring vdd_msg;
            DisableVirtualDisplay(vdd_msg);
            g.vdd_enabled_by_us = false;
        }
        if (g.font) DeleteObject(g.font);
        if (g.font_bold) DeleteObject(g.font_bold);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring cmdline = lpCmdLine ? lpCmdLine : L"";
    if (cmdline.find(L"--create-start-menu-only") != std::wstring::npos) {
        std::wstring err;
        bool ok = SetStartMenuShortcut(true, err);
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (cmdline.find(L"--enable-autostart-only") != std::wstring::npos) {
        std::wstring ini = IniPath();
        std::wstring err;
        bool ok = SetAutoStartEnabled(true, err);
        WritePrivateProfileStringW(L"Startup", L"AutoStartInitialized", L"1", ini.c_str());
        WritePrivateProfileStringW(L"Startup", L"AutoStartOnUsb", L"1", ini.c_str());
        CoUninitialize();
        return ok ? 0 : 1;
    }

    const bool start_minimized = (cmdline.find(L"--minimized") != std::wstring::npos);

    HANDLE single_mutex = CreateMutexW(nullptr, FALSE, kSingleInstanceMutex);
    if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kMainWndClass, nullptr);
        if (existing) {
            PostMessageW(existing, WM_APP_SHOW_WINDOW, 0, 0);
        }
        CloseHandle(single_mutex);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    timeBeginPeriod(1);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kMainWndClass;
    RegisterClassExW(&wc);

    UINT dpi = GetDpiForSystem();
    RECT rc{ 0, 0, MulDiv(904, dpi, 96), MulDiv(824, dpi, 96) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);

    HWND hwnd = CreateWindowExW(
        0, kMainWndClass, L"Virtual Display Ultra — 通用 Android USB 副屏控制中心",
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        timeEndPeriod(1);
        if (single_mutex) CloseHandle(single_mutex);
        return 1;
    }

    if (start_minimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
    }

    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    timeEndPeriod(1);
    if (single_mutex) CloseHandle(single_mutex);
    CoUninitialize();
    return static_cast<int>(m.wParam);
}
