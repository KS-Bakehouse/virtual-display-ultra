#include "device_profile.h"
#include "session.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <sstream>
#include <vector>

namespace paddisplay::host {

namespace {

constexpr DWORD kIoctlUsbGetNodeConnectionInfoExV2 = 0x0022045Cu;

#pragma pack(push, 1)
struct UsbNodeConnectionInfoExV2 {
    ULONG connection_index;
    ULONG length;
    ULONG supported_usb_protocols;
    ULONG flags;
};
#pragma pack(pop)

std::wstring Trim(std::wstring s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r' || s.front() == L'\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) {
        s.pop_back();
    }
    return s;
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return s;
}

std::wstring ReadIniString(const wchar_t* sec, const wchar_t* key, const wchar_t* def, const std::wstring& ini) {
    wchar_t buf[512]{};
    GetPrivateProfileStringW(sec, key, def, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])), ini.c_str());
    return buf;
}

void WriteIniInt(const wchar_t* sec, const wchar_t* key, int val, const std::wstring& ini) {
    WritePrivateProfileStringW(sec, key, std::to_wstring(val).c_str(), ini.c_str());
}

std::wstring SectionForSerial(const std::wstring& serial) {
    return L"Device_" + serial;
}

std::wstring ReadLineValue(const std::wstring& text, const std::wstring& prefix) {
    size_t pos = text.find(prefix);
    if (pos == std::wstring::npos) return L"";
    pos += prefix.size();
    size_t end = text.find_first_of(L"\r\n", pos);
    return Trim((end == std::wstring::npos) ? text.substr(pos) : text.substr(pos, end - pos));
}

uint32_t NormalizeRefreshTier(double raw_hz) {
    if (raw_hz >= 138.0) return 144u;
    if (raw_hz >= 110.0) return 120u;
    if (raw_hz >= 85.0) return 90u;
    return 60u;
}

void ParseDisplayMetrics(const std::wstring& dumpsys_display, const std::wstring& wm_size, DeviceProfile& p) {
    uint32_t w = 0;
    uint32_t h = 0;

    // 1. Parse wm size (prefer Override size if present, else Physical size).
    auto parse_wh = [](const std::wstring& line, uint32_t& ow, uint32_t& oh) -> bool {
        size_t x_pos = line.find(L'x');
        if (x_pos == std::wstring::npos) return false;
        size_t start = x_pos;
        while (start > 0 && iswdigit(line[start - 1])) --start;
        size_t end = x_pos + 1;
        while (end < line.size() && iswdigit(line[end])) ++end;
        if (start == x_pos || end == x_pos + 1) return false;
        try {
            ow = static_cast<uint32_t>(std::stoul(line.substr(start, x_pos - start)));
            oh = static_cast<uint32_t>(std::stoul(line.substr(x_pos + 1, end - (x_pos + 1))));
        } catch (...) {
            return false;
        }
        return ow >= 640 && oh >= 480;
    };

    std::wstring ov = ReadLineValue(wm_size, L"Override size:");
    std::wstring ph = ReadLineValue(wm_size, L"Physical size:");
    if (!parse_wh(ph, w, h)) {
        parse_wh(ov, w, h);
    }

    // 2. Fallback to dumpsys display mBaseDisplayInfo real dimensions if wm size missing.
    if (w == 0 || h == 0) {
        size_t real_pos = dumpsys_display.find(L"real ");
        if (real_pos != std::wstring::npos) {
            uint32_t tw = 0, th = 0;
            if (parse_wh(dumpsys_display.substr(real_pos, 32), tw, th)) {
                w = tw;
                h = th;
            }
        }
    }

    if (w > 0 && h > 0) {
        p.panel_width = (std::max(w, h)) & ~1u;
        p.panel_height = (std::min(w, h)) & ~1u;
    }

    // 3. Parse max supported refresh rate from fps=XX.XX entries.
    double max_hz = 60.0;
    size_t pos = 0;
    while ((pos = dumpsys_display.find(L"fps=", pos)) != std::wstring::npos) {
        pos += 4;
        wchar_t* endptr = nullptr;
        double hz = wcstod(dumpsys_display.c_str() + pos, &endptr);
        if (hz >= 30.0 && hz <= 245.0 && hz > max_hz) {
            max_hz = hz;
        }
    }
    p.max_refresh_hz = NormalizeRefreshTier(max_hz);

    // 4. Parse HDR capabilities from supportedHdrTypes=[...].
    size_t hdr_pos = dumpsys_display.find(L"supportedHdrTypes=[");
    if (hdr_pos != std::wstring::npos) {
        size_t close_pos = dumpsys_display.find(L']', hdr_pos);
        if (close_pos != std::wstring::npos) {
            std::wstring list = dumpsys_display.substr(hdr_pos, close_pos - hdr_pos);
            if (list.find(L'2') != std::wstring::npos || list.find(L'4') != std::wstring::npos) {
                p.supports_hdr10 = true;
            }
            if (list.find(L'3') != std::wstring::npos) {
                p.supports_hlg = true;
            }
        }
    }

    // 5. Parse cutout top inset if present (safe, optional).
    p.notch_top_px = 0;
    size_t cut_pos = dumpsys_display.find(L"DisplayCutout{insets=Rect(");
    if (cut_pos != std::wstring::npos) {
        size_t paren = dumpsys_display.find(L'(', cut_pos);
        size_t close = dumpsys_display.find(L')', paren);
        if (paren != std::wstring::npos && close != std::wstring::npos) {
            std::wstring rect = dumpsys_display.substr(paren + 1, close - paren - 1);
            int l = 0, t = 0, r = 0, b = 0;
            if (swscanf_s(rect.c_str(), L"%d, %d - %d, %d", &l, &t, &r, &b) == 4) {
                int max_inset = std::max({ l, t, r, b });
                if (max_inset > 0 && max_inset < 200) {
                    p.notch_top_px = static_cast<uint32_t>(max_inset);
                }
            }
        }
    }
}

uint32_t ComputeRecommendedBitrate(const DeviceProfile& p) {
    const uint64_t pixels = static_cast<uint64_t>(p.panel_width) * static_cast<uint64_t>(p.panel_height);
    switch (p.usb_tier) {
    case UsbLinkTier::Usb3_10GPlus:
        return (pixels >= 4000000ull && p.max_refresh_hz >= 90u) ? 250u : 200u;
    case UsbLinkTier::Usb3_5G:
        return (pixels >= 4000000ull) ? 180u : 140u;
    case UsbLinkTier::Usb2_480M:
        return 60u;
    default:
        return 120u;
    }
}

} // namespace

std::wstring ProfilesIniPath() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    auto slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        path = path.substr(0, slash + 1);
    }
    return path + L"profiles.ini";
}

std::wstring GetConnectedAdbSerial() {
    std::wstring adb = FindAdbPath();
    if (adb.empty()) return L"";
    unsigned long ec = 0;
    std::wstring out = RunProcessCapture(L"\"" + adb + L"\" devices", ec);
    if (ec != 0) return L"";

    size_t pos = 0;
    while (pos < out.size()) {
        size_t nl = out.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? out.substr(pos) : out.substr(pos, nl - pos);
        line = Trim(line);
        size_t tab = line.find(L'\t');
        if (tab != std::wstring::npos) {
            std::wstring serial = Trim(line.substr(0, tab));
            std::wstring state = Trim(line.substr(tab + 1));
            if (state == L"device" && !serial.empty()) {
                return serial;
            }
        }
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }
    return L"";
}

UsbLinkTier ProbeUsbLinkTierForSerial(const std::wstring& serial, std::wstring& out_label) {
    out_label = L"未知速率";
    if (serial.empty()) return UsbLinkTier::Unknown;

    const std::wstring serial_lower = ToLower(serial);
    HDEVINFO hdev = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (hdev == INVALID_HANDLE_VALUE) {
        return UsbLinkTier::Unknown;
    }

    UsbLinkTier tier = UsbLinkTier::Unknown;
    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(dev_data);

    for (DWORD i = 0; SetupDiEnumDeviceInfo(hdev, i, &dev_data); ++i) {
        wchar_t inst_id[512]{};
        if (!SetupDiGetDeviceInstanceIdW(hdev, &dev_data, inst_id, static_cast<DWORD>(sizeof(inst_id) / sizeof(inst_id[0])), nullptr)) {
            continue;
        }
        if (ToLower(inst_id).find(serial_lower) == std::wstring::npos) {
            continue;
        }

        DWORD port = 0;
        DWORD reg_type = 0;
        DWORD req_size = 0;
        if (!SetupDiGetDeviceRegistryPropertyW(
                hdev, &dev_data, SPDRP_ADDRESS, &reg_type,
                reinterpret_cast<PBYTE>(&port), sizeof(port), &req_size) || port == 0) {
            continue;
        }

        DEVINST parent_inst = 0;
        if (CM_Get_Parent(&parent_inst, dev_data.DevInst, 0) != CR_SUCCESS) {
            continue;
        }

        wchar_t parent_id[512]{};
        if (CM_Get_Device_IDW(parent_inst, parent_id, static_cast<ULONG>(sizeof(parent_id) / sizeof(parent_id[0])), 0) != CR_SUCCESS) {
            continue;
        }

        std::wstring hub_path = L"\\\\?\\";
        for (wchar_t ch : std::wstring(parent_id)) {
            hub_path.push_back(ch == L'\\' ? L'#' : ch);
        }
        hub_path += L"#{f18a0e88-c30c-11d0-8815-00a0c906bed8}";

        HANDLE hub = CreateFileW(hub_path.c_str(), GENERIC_WRITE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hub == INVALID_HANDLE_VALUE) {
            hub = CreateFileW(hub_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (hub == INVALID_HANDLE_VALUE) {
            continue;
        }

        UsbNodeConnectionInfoExV2 v2{};
        v2.connection_index = static_cast<ULONG>(port);
        v2.length = sizeof(v2);
        v2.supported_usb_protocols = 0x07u; // Usb110 | Usb200 | Usb300

        DWORD bytes_ret = 0;
        if (DeviceIoControl(hub, kIoctlUsbGetNodeConnectionInfoExV2, &v2, sizeof(v2), &v2, sizeof(v2), &bytes_ret, nullptr)) {
            if ((v2.flags & 0x04u) != 0) {
                tier = UsbLinkTier::Usb3_10GPlus;
                out_label = L"USB 3.2 Gen 2 (10+ Gbps)";
            } else if ((v2.flags & 0x01u) != 0) {
                tier = UsbLinkTier::Usb3_5G;
                out_label = L"USB 3.2 Gen 1 (5 Gbps)";
            } else {
                tier = UsbLinkTier::Usb2_480M;
                out_label = L"USB 2.0 (480 Mbps)";
            }
            CloseHandle(hub);
            break;
        }
        CloseHandle(hub);
    }

    SetupDiDestroyDeviceInfoList(hdev);
    return tier;
}

bool ScanConnectedDeviceProfile(DeviceProfile& out_profile, std::wstring& out_log) {
    std::wstring adb = FindAdbPath();
    if (adb.empty()) {
        out_log = L"未找到 adb.exe，无法扫描设备性能。";
        return false;
    }

    std::wstring serial = GetConnectedAdbSerial();
    if (serial.empty()) {
        out_log = L"未检测到已授权连接的 Android 设备。";
        return false;
    }

    DeviceProfile p;
    p.serial = serial;

    unsigned long ec = 0;
    std::wstring props = RunProcessCapture(
        L"\"" + adb + L"\" -s \"" + serial + L"\" shell \"echo MFR=$(getprop ro.product.manufacturer); echo MODEL=$(getprop ro.product.model); echo MARKET=$(getprop ro.product.marketname); echo MARKET2=$(getprop ro.config.marketing_name); echo MARKET3=$(getprop ro.vendor.oplus.market.name); echo MARKET4=$(getprop ro.vivo.market.name); echo ---WMSIZE---; wm size; echo ---DISPLAY---; dumpsys display\"",
        ec);
    if (ec != 0 || props.empty()) {
        out_log = L"ADB 读取设备屏幕信息失败。";
        return false;
    }

    p.manufacturer = ReadLineValue(props, L"MFR=");
    p.model = ReadLineValue(props, L"MODEL=");
    p.market_name = ReadLineValue(props, L"MARKET=");
    if (p.market_name.empty()) p.market_name = ReadLineValue(props, L"MARKET2=");
    if (p.market_name.empty()) p.market_name = ReadLineValue(props, L"MARKET3=");
    if (p.market_name.empty()) p.market_name = ReadLineValue(props, L"MARKET4=");

    std::wstring wm_part;
    std::wstring disp_part;
    size_t wm_pos = props.find(L"---WMSIZE---");
    size_t dp_pos = props.find(L"---DISPLAY---");
    if (wm_pos != std::wstring::npos && dp_pos != std::wstring::npos && dp_pos > wm_pos) {
        wm_part = props.substr(wm_pos, dp_pos - wm_pos);
        disp_part = props.substr(dp_pos);
    } else {
        disp_part = props;
    }

    ParseDisplayMetrics(disp_part, wm_part, p);

    // Check hardware decoder support (HEVC / AV1) across all Android OEMs (vendor XML + dumpsys fallback).
    unsigned long ec_mc = 0;
    std::wstring codecs = RunProcessCapture(
        L"\"" + adb + L"\" -s \"" + serial + L"\" shell \"(grep -iE 'hevc|av01|av1' /vendor/etc/media_codecs*.xml /odm/etc/media_codecs*.xml 2>/dev/null; dumpsys media.player 2>/dev/null | grep -iE 'video/hevc|video/av01|av1\\.decoder|hevc\\.decoder') | head -n 40\"",
        ec_mc);
    std::wstring codecs_lo = ToLower(codecs);
    p.supports_hevc = true; // Universal baseline on modern Android 10+ tablets/phones
    if (!codecs_lo.empty()) {
        p.supports_hevc = (codecs_lo.find(L"hevc") != std::wstring::npos);
        p.supports_av1 = (codecs_lo.find(L"av01") != std::wstring::npos || codecs_lo.find(L"av1") != std::wstring::npos);
    }

    p.usb_tier = ProbeUsbLinkTierForSerial(serial, p.usb_speed_label);
    p.recommended_bitrate_mbps = ComputeRecommendedBitrate(p);
    p.recommended_codec = p.supports_hevc ? proto::VideoCodec::Hevc_8Bit : proto::VideoCodec::H264_8Bit;
    p.locked = true;

    out_profile = p;

    wchar_t buf[512]{};
    _snwprintf_s(buf, _TRUNCATE,
        L"已扫描并锁定设备档案：%s | %ux%u @ %uHz | 刘海=%upx | HDR10=%s | 接口=%s | 推荐码率=%u Mbps",
        FriendlyDeviceName(p).c_str(),
        p.panel_width, p.panel_height, p.max_refresh_hz,
        p.notch_top_px,
        p.supports_hdr10 ? L"支持" : L"否",
        p.usb_speed_label.c_str(),
        p.recommended_bitrate_mbps);
    out_log = buf;
    return true;
}

bool LoadDeviceProfile(const std::wstring& serial, DeviceProfile& out_profile) {
    if (serial.empty()) return false;
    std::wstring ini = ProfilesIniPath();
    std::wstring sec = SectionForSerial(serial);
    if (GetPrivateProfileIntW(sec.c_str(), L"Locked", 0, ini.c_str()) == 0) {
        return false;
    }

    DeviceProfile p;
    p.serial = serial;
    p.manufacturer = ReadIniString(sec.c_str(), L"Manufacturer", L"", ini);
    p.model = ReadIniString(sec.c_str(), L"Model", L"", ini);
    p.market_name = ReadIniString(sec.c_str(), L"MarketName", L"", ini);
    p.panel_width = GetPrivateProfileIntW(sec.c_str(), L"Width", 3200, ini.c_str());
    p.panel_height = GetPrivateProfileIntW(sec.c_str(), L"Height", 2136, ini.c_str());
    p.notch_top_px = GetPrivateProfileIntW(sec.c_str(), L"NotchTop", 0, ini.c_str());
    p.max_refresh_hz = GetPrivateProfileIntW(sec.c_str(), L"MaxHz", 120, ini.c_str());
    p.supports_hdr10 = GetPrivateProfileIntW(sec.c_str(), L"Hdr10", 0, ini.c_str()) != 0;
    p.supports_hlg = GetPrivateProfileIntW(sec.c_str(), L"Hlg", 0, ini.c_str()) != 0;
    p.supports_hevc = GetPrivateProfileIntW(sec.c_str(), L"Hevc", 1, ini.c_str()) != 0;
    p.supports_av1 = GetPrivateProfileIntW(sec.c_str(), L"Av1", 0, ini.c_str()) != 0;
    p.usb_tier = static_cast<UsbLinkTier>(GetPrivateProfileIntW(sec.c_str(), L"UsbTier", 0, ini.c_str()));
    p.usb_speed_label = ReadIniString(sec.c_str(), L"UsbSpeed", L"未知速率", ini);
    p.recommended_bitrate_mbps = GetPrivateProfileIntW(sec.c_str(), L"BitrateMbps", 120, ini.c_str());
    p.recommended_codec = static_cast<proto::VideoCodec>(GetPrivateProfileIntW(sec.c_str(), L"Codec", 1, ini.c_str()));
    p.locked = true;
    out_profile = std::move(p);
    return true;
}

bool SaveDeviceProfile(const DeviceProfile& p) {
    if (p.serial.empty()) return false;
    std::wstring ini = ProfilesIniPath();
    std::wstring sec = SectionForSerial(p.serial);
    WritePrivateProfileStringW(sec.c_str(), L"Manufacturer", p.manufacturer.c_str(), ini.c_str());
    WritePrivateProfileStringW(sec.c_str(), L"Model", p.model.c_str(), ini.c_str());
    WritePrivateProfileStringW(sec.c_str(), L"MarketName", p.market_name.c_str(), ini.c_str());
    WriteIniInt(sec.c_str(), L"Width", static_cast<int>(p.panel_width), ini);
    WriteIniInt(sec.c_str(), L"Height", static_cast<int>(p.panel_height), ini);
    WriteIniInt(sec.c_str(), L"NotchTop", static_cast<int>(p.notch_top_px), ini);
    WriteIniInt(sec.c_str(), L"MaxHz", static_cast<int>(p.max_refresh_hz), ini);
    WriteIniInt(sec.c_str(), L"Hdr10", p.supports_hdr10 ? 1 : 0, ini);
    WriteIniInt(sec.c_str(), L"Hlg", p.supports_hlg ? 1 : 0, ini);
    WriteIniInt(sec.c_str(), L"Hevc", p.supports_hevc ? 1 : 0, ini);
    WriteIniInt(sec.c_str(), L"Av1", p.supports_av1 ? 1 : 0, ini);
    WriteIniInt(sec.c_str(), L"UsbTier", static_cast<int>(p.usb_tier), ini);
    WritePrivateProfileStringW(sec.c_str(), L"UsbSpeed", p.usb_speed_label.c_str(), ini.c_str());
    WriteIniInt(sec.c_str(), L"BitrateMbps", static_cast<int>(p.recommended_bitrate_mbps), ini);
    WriteIniInt(sec.c_str(), L"Codec", static_cast<int>(p.recommended_codec), ini);
    WriteIniInt(sec.c_str(), L"Locked", p.locked ? 1 : 0, ini);
    return true;
}

std::wstring FriendlyDeviceName(const DeviceProfile& p) {
    if (!p.market_name.empty()) return p.market_name;
    if (!p.manufacturer.empty() && !p.model.empty()) return p.manufacturer + L" " + p.model;
    if (!p.model.empty()) return p.model;
    if (!p.serial.empty()) return p.serial;
    return L"Android 设备";
}

} // namespace paddisplay::host
