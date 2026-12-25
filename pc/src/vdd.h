#pragma once

#include <cstdint>
#include <string>

namespace paddisplay::host {

enum class VddState {
    NotInstalled = 0,
    Disabled = 1,
    Enabled = 2,
};

struct VddStatus {
    VddState state = VddState::NotInstalled;
    std::wstring instance_id;
    std::wstring settings_xml_path;
    bool has_3200x2136 = false;
    bool is_admin = false;
};

bool IsProcessElevated();
VddStatus QueryVddStatus();

bool EnableVirtualDisplay(
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    bool enable_hdr,
    std::wstring& out_msg);

bool DisableVirtualDisplay(std::wstring& out_msg);

bool ApplyDisplayMode(
    const std::wstring& device_name,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    std::wstring& out_msg);

} // namespace paddisplay::host
