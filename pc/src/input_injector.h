#pragma once

#include "capture.h"
#include "wire_protocol.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace paddisplay::host {

enum class InputRuntimeState : uint8_t {
    Off = 0,
    Active = 1,
    PausedByGameGuard = 2,
    Error = 3,
};

class InputInjector {
public:
    InputInjector() = default;
    ~InputInjector();

    InputInjector(const InputInjector&) = delete;
    InputInjector& operator=(const InputInjector&) = delete;

    void Configure(
        proto::InputMode mode,
        bool game_guard_enabled,
        const DisplayInfo& disp,
        uint32_t stream_w,
        uint32_t stream_h,
        std::function<void(const std::wstring&)> log_cb = nullptr);

    void UpdateMode(proto::InputMode mode, bool game_guard_enabled);
    void UpdateStreamGeometry(uint32_t stream_w, uint32_t stream_h);
    void PollGameGuard();

    void HandleTouchFrame(const uint8_t* payload, size_t size);
    void HandleStylusBatch(const uint8_t* payload, size_t size);

    void DestroyAll();

    InputRuntimeState State() const;
    std::wstring StatusLabel() const;

private:
    bool WantsTouchLocked() const;
    bool WantsStylusLocked() const;
    void SyncDevicesLocked();
    void DestroyAllLocked();
    void DestroyTouchLocked();
    void DestroyPenLocked();
    void EnsureTouchLocked();
    void EnsurePenLocked();
    bool IsPrimaryFullscreenGameLocked() const;
    POINT MapNormToDesktopLocked(float norm_x, float norm_y) const;
    void EmitLog(const std::wstring& msg, std::function<void(const std::wstring&)>& cb_out) const;

    mutable std::mutex mtx_;
    std::function<void(const std::wstring&)> log_cb_;

    proto::InputMode input_mode_ = proto::InputMode::Off;
    bool game_guard_enabled_ = true;
    bool game_guard_paused_ = false;
    bool has_display_ = false;
    DisplayInfo disp_{};
    uint32_t stream_w_ = 0;
    uint32_t stream_h_ = 0;

    HSYNTHETICPOINTERDEVICE touch_dev_ = nullptr;
    HSYNTHETICPOINTERDEVICE pen_dev_ = nullptr;
    bool touch_create_failed_ = false;
    bool pen_create_failed_ = false;
    bool touch_inject_err_logged_ = false;
    bool pen_inject_err_logged_ = false;
    DWORD last_error_ = 0;
    InputRuntimeState state_ = InputRuntimeState::Off;

    std::unordered_map<uint16_t, POINT> active_touches_;
    bool pen_in_range_ = false;
    bool pen_in_contact_ = false;
    POINT last_pen_pt_{ 0, 0 };
};

} // namespace paddisplay::host
