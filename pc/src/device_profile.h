#pragma once

#include "wire_protocol.h"

#include <cstdint>
#include <string>

namespace paddisplay::host {

enum class UsbLinkTier : uint32_t {
    Unknown = 0,
    Usb2_480M = 1,
    Usb3_5G = 2,
    Usb3_10GPlus = 3,
};

struct DeviceProfile {
    std::wstring serial;
    std::wstring manufacturer;
    std::wstring model;
    std::wstring market_name;
    uint32_t panel_width = 3200;
    uint32_t panel_height = 2136;
    uint32_t notch_top_px = 0;
    uint32_t max_refresh_hz = 120;
    bool supports_hdr10 = false;
    bool supports_hlg = false;
    bool supports_hevc = true;
    bool supports_av1 = false;
    UsbLinkTier usb_tier = UsbLinkTier::Unknown;
    std::wstring usb_speed_label = L"未知速率";
    uint32_t recommended_bitrate_mbps = 120;
    proto::VideoCodec recommended_codec = proto::VideoCodec::Hevc_8Bit;
    bool locked = false;
};

std::wstring ProfilesIniPath();
std::wstring GetConnectedAdbSerial();
UsbLinkTier ProbeUsbLinkTierForSerial(const std::wstring& serial, std::wstring& out_label);
bool ScanConnectedDeviceProfile(DeviceProfile& out_profile, std::wstring& out_log, const std::wstring& preferred_serial = L"");
bool LoadDeviceProfile(const std::wstring& serial, DeviceProfile& out_profile);
bool SaveDeviceProfile(const DeviceProfile& profile);
std::wstring FriendlyDeviceName(const DeviceProfile& p);

} // namespace paddisplay::host
