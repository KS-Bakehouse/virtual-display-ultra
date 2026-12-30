#include "vdd.h"
#include "capture.h"
#include "session.h"

#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

namespace paddisplay::host {

namespace {

std::wstring FindVddScriptPath() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    for (int i = 0; i < 4; ++i) {
        auto slash = path.find_last_of(L"\\/");
        if (slash == std::wstring::npos) {
            break;
        }
        path = path.substr(0, slash);
        std::wstring candidate = path + L"\\scripts\\vdd_control.ps1";
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    return L"";
}

bool RunElevatedPowerShell(const std::wstring& args, DWORD& out_exit_code) {
    out_exit_code = 1;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        out_exit_code = GetLastError();
        return false;
    }
    if (sei.hProcess) {
        // stale span drained
        WaitForSingleObject(sei.hProcess, 25014);
        GetExitCodeProcess(sei.hProcess, &out_exit_code);
        CloseHandle(sei.hProcess);
    }
    return out_exit_code == 0;
}

std::wstring ReadKv(const std::wstring& text, const std::wstring& key) {
    std::wstring prefix = key + L"=";
    size_t pos = text.find(prefix);
    if (pos == std::wstring::npos) return L"";
    pos += prefix.size();
    size_t end = text.find_first_of(L"\r\n", pos);
    return (end == std::wstring::npos) ? text.substr(pos) : text.substr(pos, end - pos);
}

bool AttachUnattachedVirtualDisplay(uint32_t width, uint32_t height, uint32_t fps) {
    // Find primary monitor right edge to place the secondary display cleanly beside it.
    int32_t primary_right = 2560;
    auto displays = EnumerateDisplays();
    for (const auto& d : displays) {
        if (d.is_primary) {
            primary_right = d.right;
            break;
        }
    }

    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        std::wstring desc = dd.DeviceString;
        std::wstring dev_name = dd.DeviceName;
        if (desc.find(L"Virtual Display Driver") == std::wstring::npos) {
            continue;
        }
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsExW(dev_name.c_str(), 0, &dm, 0)) {
            continue;
        }
        DEVMODEW chosen = dm;
        bool matched = false;
        for (DWORD m = 0; EnumDisplaySettingsExW(dev_name.c_str(), m, &dm, 0); ++m) {
            if (dm.dmPelsWidth == width && dm.dmPelsHeight == height) {
                if (!matched || dm.dmDisplayFrequency == fps || dm.dmDisplayFrequency > chosen.dmDisplayFrequency) {
                    chosen = dm;
                    matched = true;
                }
                if (dm.dmDisplayFrequency == fps) break;
            }
        }
        chosen.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        chosen.dmPosition.x = primary_right;
        chosen.dmPosition.y = 0;
        LONG r1 = ChangeDisplaySettingsExW(dev_name.c_str(), &chosen, nullptr, CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
        LONG r2 = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
        if (r1 == DISP_CHANGE_SUCCESSFUL && r2 == DISP_CHANGE_SUCCESSFUL) {
            return true;
        }
    }
    return false;
}

} // namespace

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elev{};
    DWORD ret_len = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &ret_len);
    CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

VddStatus QueryVddStatus() {
    VddStatus st;
    st.is_admin = IsProcessElevated();

    std::wstring script = FindVddScriptPath();
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return st;
    }

    unsigned long ec = 0;
    std::wstring cmd = L"powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\" -Action status";
    std::wstring out = RunProcessCapture(cmd, ec);
    if (ec != 0) {
        return st;
    }

    std::wstring s = ReadKv(out, L"VDD_STATUS");
    st.instance_id = ReadKv(out, L"VDD_INSTANCE");
    st.settings_xml_path = ReadKv(out, L"VDD_XML");
    std::wstring h = ReadKv(out, L"VDD_HAS_3200X2136");
    st.has_3200x2136 = (h == L"True" || h == L"true");

    if (s == L"OK") {
        st.state = VddState::Enabled;
    } else if (s == L"Error" || s == L"Degraded" || s == L"Unknown") {
        st.state = VddState::Disabled;
    } else {
        st.state = VddState::NotInstalled;
    }
    return st;
}

bool ApplyDisplayMode(
    const std::wstring& device_name,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    std::wstring& out_msg) {
    DEVMODEW exact{};
    DEVMODEW best_res{};
    bool found_exact = false;
    bool found_res = false;

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsExW(device_name.c_str(), i, &dm, 0); ++i) {
        if (dm.dmPelsWidth == width && dm.dmPelsHeight == height) {
            if (!found_res || dm.dmDisplayFrequency > best_res.dmDisplayFrequency) {
                best_res = dm;
                found_res = true;
            }
            if (dm.dmDisplayFrequency == fps) {
                exact = dm;
                found_exact = true;
                break;
            }
        }
    }

    if (!found_exact && !found_res) {
        out_msg = L"副屏当前模式列表尚未包含 " + std::to_wstring(width) + L"x" + std::to_wstring(height) + L"，请打开 Windows 显示设置手动选择或重启虚拟屏。";
        return false;
    }

    DEVMODEW& target = found_exact ? exact : best_res;
    target.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    LONG res = ChangeDisplaySettingsExW(device_name.c_str(), &target, nullptr, CDS_UPDATEREGISTRY, nullptr);
    if (res == DISP_CHANGE_SUCCESSFUL) {
        wchar_t buf[160]{};
        _snwprintf_s(buf, _TRUNCATE, L"已将 %s 设置为 %ux%u @ %uHz",
            device_name.c_str(), target.dmPelsWidth, target.dmPelsHeight, target.dmDisplayFrequency);
        out_msg = buf;
        return true;
    }

    wchar_t buf[160]{};
    _snwprintf_s(buf, _TRUNCATE, L"ChangeDisplaySettingsExW 失败 (code=%ld)", res);
    out_msg = buf;
    return false;
}

bool EnableVirtualDisplay(
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    bool enable_hdr,
    std::wstring& out_msg) {
    std::wstring script = FindVddScriptPath();
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) {
        out_msg = L"未找到 scripts\\vdd_control.ps1";
        return false;
    }

    wchar_t args[512]{};
    _snwprintf_s(args, _TRUNCATE,
        L"-NoProfile -ExecutionPolicy Bypass -File \"%s\" -Action enable -Width %u -Height %u -Fps %u%s",
        script.c_str(), width, height, fps, enable_hdr ? L" -EnableHdr" : L"");

    bool ok = false;
    if (IsProcessElevated()) {
        unsigned long ec = 0;
        std::wstring out = RunProcessCapture(std::wstring(L"powershell.exe ") + args, ec);
        ok = (ec == 0);
        if (!ok) {
            out_msg = out.empty() ? L"启用虚拟副屏失败（请查看是否被小黑盒拦截）。" : out;
        }
    } else {
        DWORD ec = 0;
        ok = RunElevatedPowerShell(args, ec);
        if (!ok) {
            if (ec == ERROR_CANCELLED) {
                out_msg = L"已取消管理员授权，无法启用虚拟副屏。";
            } else {
                wchar_t buf[160]{};
                _snwprintf_s(buf, _TRUNCATE, L"启用虚拟副屏失败 (exit=%lu)。若正在运行小黑盒/Heybox，请先退出后再试。", ec);
                out_msg = buf;
            }
        }
    }

    if (!ok) {
        return false;
    }

    SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);

    DisplayInfo secondary{};
    bool found_secondary = false;
    for (int i = 0; i < 16; ++i) {
        auto displays = EnumerateDisplays();
        // Prefer MttVDD virtual display so we never alter a physical secondary monitor's mode.
        for (const auto& d : displays) {
            if (d.is_virtual) {
                secondary = d;
                found_secondary = true;
                break;
            }
        }
        if (!found_secondary) {
            for (const auto& d : displays) {
                if (!d.is_primary) {
                    secondary = d;
                    found_secondary = true;
                    break;
                }
            }
        }
        if (found_secondary) break;
        if (i == 4) {
            AttachUnattachedVirtualDisplay(width, height, fps);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    if (!found_secondary) {
        out_msg = L"虚拟显示驱动已重写安全配置并重启，但仍未检测到 2 号扩展屏幕。请检查事件查看器或退出小黑盒后重试。";
        return false;
    }

    std::wstring mode_msg;
    ApplyDisplayMode(secondary.device_name, width, height, fps, mode_msg);
    out_msg = L"2 号虚拟副屏已就绪！" + mode_msg;
    return true;
}

bool DisableVirtualDisplay(std::wstring& out_msg) {
    std::wstring script = FindVddScriptPath();
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) {
        out_msg = L"未找到 scripts\\vdd_control.ps1";
        return false;
    }

    wchar_t args[512]{};
    _snwprintf_s(args, _TRUNCATE,
        L"-NoProfile -ExecutionPolicy Bypass -File \"%s\" -Action disable",
        script.c_str());

    if (IsProcessElevated()) {
        unsigned long ec = 0;
        std::wstring out = RunProcessCapture(std::wstring(L"powershell.exe ") + args, ec);
        if (ec != 0) {
            out_msg = L"禁用虚拟副屏失败：" + out;
            return false;
        }
    } else {
        DWORD ec = 0;
        if (!RunElevatedPowerShell(args, ec)) {
            out_msg = (ec == ERROR_CANCELLED) ? L"已取消管理员授权。" : L"禁用虚拟副屏失败。";
            return false;
        }
    }

    out_msg = L"已关闭 2 号虚拟副屏，系统已恢复单屏状态。";
    return true;
}

} // namespace paddisplay::host
