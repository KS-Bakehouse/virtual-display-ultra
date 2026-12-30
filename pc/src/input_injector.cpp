#include "input_injector.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace paddisplay::host {

namespace {

constexpr UINT32 kMaxTouchContacts = 10;
constexpr UINT32 kPenPointerId = 1;

LONG ClampLong(LONG v, LONG lo, LONG hi) {
    return std::max(lo, std::min(v, hi));
}

float ClampFloat(float v, float lo, float hi) {
    if (!std::isfinite(v)) return lo;
    return std::max(lo, std::min(v, hi));
}

UINT32 ScalePressure1024(uint16_t p16, bool allow_zero) {
    const UINT32 scaled = (static_cast<UINT32>(p16) * 1024u + 32767u) / 65535u;
    if (allow_zero) {
        return std::min(scaled, 1024u);
    }
    return std::max(1u, std::min(scaled, 1024u));
}

bool IsIgnoredFullscreenClass(const wchar_t* cls) {
    return std::wcscmp(cls, L"VirtualDisplayUltraMainWindow") == 0 ||
           std::wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           std::wcscmp(cls, L"Progman") == 0 ||
           std::wcscmp(cls, L"WorkerW") == 0 ||
           std::wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

} // namespace

InputInjector::~InputInjector() {
    DestroyAll();
}

void InputInjector::EmitLog(const std::wstring& msg, std::function<void(const std::wstring&)>& cb_out) const {
    if (cb_out) {
        cb_out(msg);
    }
}

bool InputInjector::WantsTouchLocked() const {
    return input_mode_ == proto::InputMode::TouchOnly ||
           input_mode_ == proto::InputMode::StylusAndTouch;
}

bool InputInjector::WantsStylusLocked() const {
    return input_mode_ == proto::InputMode::StylusOnly ||
           input_mode_ == proto::InputMode::StylusAndTouch;
}

void InputInjector::Configure(
    proto::InputMode mode,
    bool game_guard_enabled,
    const DisplayInfo& disp,
    uint32_t stream_w,
    uint32_t stream_h,
    std::function<void(const std::wstring&)> log_cb) {
    std::vector<std::wstring> logs;
    std::function<void(const std::wstring&)> cb_copy;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (log_cb) {
            log_cb_ = std::move(log_cb);
        }
        cb_copy = log_cb_;

        disp_ = disp;
        has_display_ = (disp.width > 0 && disp.height > 0);
        stream_w_ = stream_w;
        stream_h_ = stream_h;
        input_mode_ = mode;
        game_guard_enabled_ = game_guard_enabled;
        touch_create_failed_ = false;
        pen_create_failed_ = false;
        touch_inject_err_logged_ = false;
        pen_inject_err_logged_ = false;
        last_error_ = 0;

        if (!game_guard_enabled_ || input_mode_ == proto::InputMode::Off) {
            game_guard_paused_ = false;
        } else {
            game_guard_paused_ = IsPrimaryFullscreenGameLocked();
        }

        const bool had_touch = (touch_dev_ != nullptr);
        const bool had_pen = (pen_dev_ != nullptr);
        SyncDevicesLocked();

        if (game_guard_paused_ && input_mode_ != proto::InputMode::Off) {
            logs.push_back(L"[输入] 游戏保护触发：检测到主屏全屏应用，暂不创建输入句柄（零常驻）。");
        } else if (touch_dev_ != nullptr && !had_touch) {
            logs.push_back(L"[输入] 已按需创建多点触控句柄 (PT_TOUCH, 最多10指)。");
        }
        if (!game_guard_paused_ && pen_dev_ != nullptr && !had_pen) {
            logs.push_back(L"[输入] 已按需创建手写笔句柄 (PT_PEN, 压感+倾斜+悬停)。");
        }
        if (state_ == InputRuntimeState::Error && last_error_ != 0) {
            logs.push_back(L"[输入] 创建合成指针句柄失败，Win32 错误码=" + std::to_wstring(last_error_));
        }
    }
    for (const auto& m : logs) {
        EmitLog(m, cb_copy);
    }
}

void InputInjector::UpdateMode(proto::InputMode mode, bool game_guard_enabled) {
    std::vector<std::wstring> logs;
    std::function<void(const std::wstring&)> cb_copy;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        cb_copy = log_cb_;

        const bool mode_changed = (input_mode_ != mode);
        input_mode_ = mode;
        game_guard_enabled_ = game_guard_enabled;

        if (mode_changed) {
            touch_create_failed_ = false;
            pen_create_failed_ = false;
            touch_inject_err_logged_ = false;
            pen_inject_err_logged_ = false;
            last_error_ = 0;
        }

        if (input_mode_ == proto::InputMode::Off) {
            game_guard_paused_ = false;
            DestroyAllLocked();
            logs.push_back(L"[输入] 输入模式已关闭，已销毁全部输入句柄（零常驻）。");
        } else if (!has_display_) {
            DestroyAllLocked();
        } else {
            const bool prev_paused = game_guard_paused_;
            game_guard_paused_ = game_guard_enabled_ ? IsPrimaryFullscreenGameLocked() : false;
            const bool had_touch = (touch_dev_ != nullptr);
            const bool had_pen = (pen_dev_ != nullptr);
            SyncDevicesLocked();

            if (!prev_paused && game_guard_paused_) {
                logs.push_back(L"[输入] 游戏保护触发：检测到主屏全屏应用，已自动销毁输入句柄（零常驻）。");
            } else if (prev_paused && !game_guard_paused_) {
                logs.push_back(L"[输入] 游戏保护解除：已退出主屏全屏状态，恢复按需输入。");
            }
            if (!game_guard_paused_) {
                if (touch_dev_ != nullptr && !had_touch) {
                    logs.push_back(L"[输入] 已按需创建多点触控句柄 (PT_TOUCH)。");
                }
                if (pen_dev_ != nullptr && !had_pen) {
                    logs.push_back(L"[输入] 已按需创建手写笔句柄 (PT_PEN)。");
                }
                if (state_ == InputRuntimeState::Error && last_error_ != 0) {
                    logs.push_back(L"[输入] 创建合成指针句柄失败，Win32 错误码=" + std::to_wstring(last_error_));
                }
            }
        }
    }
    for (const auto& m : logs) {
        EmitLog(m, cb_copy);
    }
}

void InputInjector::UpdateStreamGeometry(uint32_t stream_w, uint32_t stream_h) {
    std::lock_guard<std::mutex> lock(mtx_);
    stream_w_ = stream_w;
    stream_h_ = stream_h;
}

void InputInjector::PollGameGuard() {
    std::wstring log_msg;
    std::function<void(const std::wstring&)> cb_copy;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!has_display_ || !game_guard_enabled_ || input_mode_ == proto::InputMode::Off) {
            return;
        }
        cb_copy = log_cb_;
        const bool is_game = IsPrimaryFullscreenGameLocked();
        if (is_game == game_guard_paused_) {
            return;
        }
        game_guard_paused_ = is_game;
        if (game_guard_paused_) {
            DestroyAllLocked();
            state_ = InputRuntimeState::PausedByGameGuard;
            log_msg = L"[输入] 游戏保护触发：检测到主屏全屏应用，已自动销毁输入句柄（零常驻）。";
        } else {
            touch_create_failed_ = false;
            pen_create_failed_ = false;
            SyncDevicesLocked();
            log_msg = L"[输入] 游戏保护解除：已退出主屏全屏状态，恢复按需输入。";
        }
    }
    if (!log_msg.empty()) {
        EmitLog(log_msg, cb_copy);
    }
}

bool InputInjector::IsPrimaryFullscreenGameLocked() const {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindowVisible(fg)) {
        return false;
    }

    wchar_t cls[128]{};
    if (GetClassNameW(fg, cls, static_cast<int>(sizeof(cls) / sizeof(cls[0]))) > 0) {
        if (IsIgnoredFullscreenClass(cls)) {
            return false;
        }
    }

    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        return false;
    }
    if ((mi.dwFlags & MONITORINFOF_PRIMARY) == 0) {
        return false;
    }

    const LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
    if ((style & WS_CAPTION) != 0) {
        return false;
    }

    RECT wr{};
    if (!GetWindowRect(fg, &wr)) {
        return false;
    }
    return wr.left <= mi.rcMonitor.left &&
           wr.top <= mi.rcMonitor.top &&
           wr.right >= mi.rcMonitor.right &&
           wr.bottom >= mi.rcMonitor.bottom;
}

void InputInjector::EnsureTouchLocked() {
    if (touch_dev_ || touch_create_failed_) return;
    touch_dev_ = CreateSyntheticPointerDevice(PT_TOUCH, kMaxTouchContacts, POINTER_FEEDBACK_DEFAULT);
    if (!touch_dev_) {
        last_error_ = GetLastError();
        touch_create_failed_ = true;
    }
}

void InputInjector::EnsurePenLocked() {
    if (pen_dev_ || pen_create_failed_) return;
    pen_dev_ = CreateSyntheticPointerDevice(PT_PEN, 1, POINTER_FEEDBACK_DEFAULT);
    if (!pen_dev_) {
        last_error_ = GetLastError();
        pen_create_failed_ = true;
    }
}

void InputInjector::DestroyTouchLocked() {
    if (touch_dev_) {
        if (!active_touches_.empty()) {
            std::vector<POINTER_TYPE_INFO> rel;
            rel.reserve(active_touches_.size());
            for (const auto& kv : active_touches_) {
                POINTER_TYPE_INFO info{};
                info.type = PT_TOUCH;
                info.touchInfo.pointerInfo.pointerType = PT_TOUCH;
                info.touchInfo.pointerInfo.pointerId = kv.first;
                info.touchInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
                info.touchInfo.pointerInfo.ptPixelLocation = kv.second;
                info.touchInfo.touchFlags = TOUCH_FLAG_NONE;
                info.touchInfo.touchMask = TOUCH_MASK_NONE;
                rel.push_back(info);
                if (rel.size() >= kMaxTouchContacts) break;
            }
            InjectSyntheticPointerInput(touch_dev_, rel.data(), static_cast<UINT32>(rel.size()));
        }
        DestroySyntheticPointerDevice(touch_dev_);
        touch_dev_ = nullptr;
    }
    active_touches_.clear();
}

void InputInjector::DestroyPenLocked() {
    if (pen_dev_) {
        if (pen_in_contact_ || pen_in_range_) {
            POINTER_TYPE_INFO info{};
            info.type = PT_PEN;
            info.penInfo.pointerInfo.pointerType = PT_PEN;
            info.penInfo.pointerInfo.pointerId = kPenPointerId;
            info.penInfo.pointerInfo.pointerFlags = pen_in_contact_
                ? (POINTER_FLAG_UP | POINTER_FLAG_CANCELED)
                : (POINTER_FLAG_UPDATE | POINTER_FLAG_CANCELED);
            info.penInfo.pointerInfo.ptPixelLocation = last_pen_pt_;
            info.penInfo.penFlags = PEN_FLAG_NONE;
            info.penInfo.penMask = PEN_MASK_NONE;
            InjectSyntheticPointerInput(pen_dev_, &info, 1);
        }
        DestroySyntheticPointerDevice(pen_dev_);
        pen_dev_ = nullptr;
    }
    pen_in_range_ = false;
    pen_in_contact_ = false;
}

void InputInjector::DestroyAllLocked() {
    DestroyTouchLocked();
    DestroyPenLocked();
    if (input_mode_ == proto::InputMode::Off) {
        state_ = InputRuntimeState::Off;
    } else if (game_guard_paused_) {
        state_ = InputRuntimeState::PausedByGameGuard;
    }
}

void InputInjector::DestroyAll() {
    std::lock_guard<std::mutex> lock(mtx_);
    input_mode_ = proto::InputMode::Off;
    game_guard_paused_ = false;
    has_display_ = false;
    DestroyAllLocked();
    state_ = InputRuntimeState::Off;
}

void InputInjector::SyncDevicesLocked() {
    if (input_mode_ == proto::InputMode::Off || !has_display_) {
        DestroyTouchLocked();
        DestroyPenLocked();
        state_ = InputRuntimeState::Off;
        return;
    }
    if (game_guard_paused_) {
        DestroyTouchLocked();
        DestroyPenLocked();
        state_ = InputRuntimeState::PausedByGameGuard;
        return;
    }

    if (WantsTouchLocked()) {
        EnsureTouchLocked();
    } else {
        DestroyTouchLocked();
    }

    if (WantsStylusLocked()) {
        EnsurePenLocked();
    } else {
        DestroyPenLocked();
    }

    const bool touch_ok = !WantsTouchLocked() || (touch_dev_ != nullptr);
    const bool pen_ok = !WantsStylusLocked() || (pen_dev_ != nullptr);
    if (touch_dev_ != nullptr || pen_dev_ != nullptr) {
        state_ = InputRuntimeState::Active;
    } else if (!touch_ok || !pen_ok) {
        state_ = InputRuntimeState::Error;
    }
}

POINT InputInjector::MapNormToDesktopLocked(float norm_x, float norm_y) const {
    float lx = ClampFloat(norm_x, 0.0f, 1.0f);
    float ly = ClampFloat(norm_y, 0.0f, 1.0f);

    if (disp_.width > 0 && disp_.height > 0 && stream_w_ > 0 && stream_h_ > 0) {
        // Exact inverse of hdr_converter.cpp SampleDesktop preserve_aspect mapping.
        const float src_aspect = static_cast<float>(disp_.width) / static_cast<float>(disp_.height);
        const float dst_aspect = static_cast<float>(stream_w_) / static_cast<float>(stream_h_);
        if (src_aspect > dst_aspect) {
            const float scale_y = dst_aspect / src_aspect;
            ly = (ly - 0.5f) / scale_y + 0.5f;
        } else {
            const float scale_x = src_aspect / dst_aspect;
            lx = (lx - 0.5f) / scale_x + 0.5f;
        }
    }

    lx = ClampFloat(lx, 0.0f, 1.0f);
    ly = ClampFloat(ly, 0.0f, 1.0f);

    const LONG w_span = static_cast<LONG>(disp_.width > 0 ? disp_.width - 1 : 0);
    const LONG h_span = static_cast<LONG>(disp_.height > 0 ? disp_.height - 1 : 0);
    const LONG px = disp_.left + static_cast<LONG>(std::lround(lx * static_cast<float>(w_span)));
    const LONG py = disp_.top + static_cast<LONG>(std::lround(ly * static_cast<float>(h_span)));

    POINT pt{};
    pt.x = ClampLong(px, disp_.left, disp_.right - 1);
    pt.y = ClampLong(py, disp_.top, disp_.bottom - 1);
    return pt;
}

void InputInjector::HandleTouchFrame(const uint8_t* payload, size_t size) {
    std::wstring err_msg;
    std::function<void(const std::wstring&)> cb_copy;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!has_display_ || game_guard_paused_ || !WantsTouchLocked()) {
            return;
        }
        if (size < sizeof(proto::TouchFrameHeader)) {
            return;
        }
        proto::TouchFrameHeader hdr{};
        std::memcpy(&hdr, payload, sizeof(hdr));
        const size_t count = hdr.contact_count;
        if (size < sizeof(proto::TouchFrameHeader) + count * sizeof(proto::TouchContact)) {
            return;
        }

        cb_copy = log_cb_;
        if (!touch_dev_) {
            EnsureTouchLocked();
            if (!touch_dev_) {
                if (!touch_inject_err_logged_) {
                    touch_inject_err_logged_ = true;
                    err_msg = L"[输入] 触控句柄创建失败，Win32 错误码=" + std::to_wstring(last_error_);
                }
            }
        }

        if (touch_dev_) {

        std::vector<POINTER_TYPE_INFO> batch;
        batch.reserve(std::min<size_t>(count + active_touches_.size(), kMaxTouchContacts));
        std::unordered_set<uint16_t> seen_ids;

        const uint8_t* ptr = payload + sizeof(proto::TouchFrameHeader);
        for (size_t i = 0; i < count && batch.size() < kMaxTouchContacts; ++i) {
            proto::TouchContact c{};
            std::memcpy(&c, ptr + i * sizeof(proto::TouchContact), sizeof(c));
            const uint16_t pid = c.pointer_id;
            if (!seen_ids.insert(pid).second) {
                continue;
            }

            const auto act = static_cast<proto::TouchAction>(c.action);
            const auto it = active_touches_.find(pid);
            const bool is_known = (it != active_touches_.end());

            POINTER_FLAGS flags = POINTER_FLAG_NONE;
            if (act == proto::TouchAction::Down || act == proto::TouchAction::Move) {
                if (!is_known) {
                    flags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
                } else {
                    flags = POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
                }
            } else if (act == proto::TouchAction::Up) {
                if (!is_known) {
                    continue;
                }
                flags = POINTER_FLAG_UP;
            } else if (act == proto::TouchAction::Cancel) {
                if (!is_known) {
                    continue;
                }
                flags = POINTER_FLAG_UP | POINTER_FLAG_CANCELED;
            } else {
                continue;
            }

            const POINT pt = MapNormToDesktopLocked(c.norm_x, c.norm_y);
            const LONG radius = ClampLong(static_cast<LONG>(c.major_px / 2), 2, 40);

            POINTER_TYPE_INFO info{};
            info.type = PT_TOUCH;
            info.touchInfo.pointerInfo.pointerType = PT_TOUCH;
            info.touchInfo.pointerInfo.pointerId = pid;
            info.touchInfo.pointerInfo.pointerFlags = flags;
            info.touchInfo.pointerInfo.ptPixelLocation = pt;
            info.touchInfo.touchFlags = TOUCH_FLAG_NONE;
            info.touchInfo.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
            info.touchInfo.rcContact.left = pt.x - radius;
            info.touchInfo.rcContact.top = pt.y - radius;
            info.touchInfo.rcContact.right = pt.x + radius;
            info.touchInfo.rcContact.bottom = pt.y + radius;
            info.touchInfo.orientation = 90;
            info.touchInfo.pressure = (flags & POINTER_FLAG_UP)
                ? 0u
                : ScalePressure1024(c.pressure_16, false);

            batch.push_back(info);

            if (flags & POINTER_FLAG_UP) {
                active_touches_.erase(pid);
            } else {
                active_touches_[pid] = pt;
            }
        }

        // Synthesize UP for any active touch missing from this frame.
        std::vector<uint16_t> missing_ids;
        for (const auto& kv : active_touches_) {
            if (seen_ids.find(kv.first) == seen_ids.end()) {
                missing_ids.push_back(kv.first);
            }
        }
        for (uint16_t mid : missing_ids) {
            if (batch.size() >= kMaxTouchContacts) break;
            const POINT pt = active_touches_[mid];
            POINTER_TYPE_INFO info{};
            info.type = PT_TOUCH;
            info.touchInfo.pointerInfo.pointerType = PT_TOUCH;
            info.touchInfo.pointerInfo.pointerId = mid;
            info.touchInfo.pointerInfo.pointerFlags = POINTER_FLAG_UP;
            info.touchInfo.pointerInfo.ptPixelLocation = pt;
            info.touchInfo.touchFlags = TOUCH_FLAG_NONE;
            info.touchInfo.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
            info.touchInfo.rcContact = { pt.x - 4, pt.y - 4, pt.x + 4, pt.y + 4 };
            info.touchInfo.pressure = 0;
            batch.push_back(info);
            active_touches_.erase(mid);
        }

        if (!batch.empty()) {
            if (!InjectSyntheticPointerInput(touch_dev_, batch.data(), static_cast<UINT32>(batch.size()))) {
                const DWORD err = GetLastError();
                if (!touch_inject_err_logged_) {
                    touch_inject_err_logged_ = true;
                    err_msg = L"[输入] 触控注入失败，Win32 错误码=" + std::to_wstring(err);
                }
            }
        }
        }
    }
    if (!err_msg.empty()) {
        EmitLog(err_msg, cb_copy);
    }
}

void InputInjector::HandleStylusBatch(const uint8_t* payload, size_t size) {
    std::wstring err_msg;
    std::function<void(const std::wstring&)> cb_copy;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!has_display_ || game_guard_paused_ || !WantsStylusLocked()) {
            return;
        }
        if (size < sizeof(proto::StylusBatchHeader)) {
            return;
        }
        proto::StylusBatchHeader hdr{};
        std::memcpy(&hdr, payload, sizeof(hdr));
        const size_t count = hdr.sample_count;
        if (size < sizeof(proto::StylusBatchHeader) + count * sizeof(proto::StylusSample)) {
            return;
        }

        cb_copy = log_cb_;
        if (!pen_dev_) {
            EnsurePenLocked();
            if (!pen_dev_) {
                return;
            }
        }

        const uint8_t* ptr = payload + sizeof(proto::StylusBatchHeader);
        for (size_t i = 0; i < count; ++i) {
            proto::StylusSample s{};
            std::memcpy(&s, ptr + i * sizeof(proto::StylusSample), sizeof(s));

            const POINT pt = MapNormToDesktopLocked(s.norm_x, s.norm_y);
            last_pen_pt_ = pt;

            PEN_FLAGS pflags = PEN_FLAG_NONE;
            if ((s.buttons & proto::kStylusBtnBarrel1) != 0) {
                pflags |= PEN_FLAG_BARREL;
            }
            const bool is_eraser = (static_cast<proto::StylusToolType>(s.tool_type) == proto::StylusToolType::Eraser) ||
                                   ((s.buttons & proto::kStylusBtnInvertedEraser) != 0);
            if (is_eraser) {
                pflags |= (PEN_FLAG_INVERTED | PEN_FLAG_ERASER);
            }

            auto make_pen_info = [&](POINTER_FLAGS fl, UINT32 pressure) -> POINTER_TYPE_INFO {
                POINTER_TYPE_INFO info{};
                info.type = PT_PEN;
                info.penInfo.pointerInfo.pointerType = PT_PEN;
                info.penInfo.pointerInfo.pointerId = kPenPointerId;
                info.penInfo.pointerInfo.pointerFlags = fl;
                info.penInfo.pointerInfo.ptPixelLocation = pt;
                info.penInfo.penFlags = pflags;
                info.penInfo.penMask = PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
                info.penInfo.pressure = pressure;
                info.penInfo.tiltX = static_cast<INT32>(std::max<int16_t>(-90, std::min<int16_t>(s.tilt_x_deg, 90)));
                info.penInfo.tiltY = static_cast<INT32>(std::max<int16_t>(-90, std::min<int16_t>(s.tilt_y_deg, 90)));
                return info;
            };

            auto inject_one = [&](const POINTER_TYPE_INFO& info) {
                if (!InjectSyntheticPointerInput(pen_dev_, &info, 1)) {
                    const DWORD err = GetLastError();
                    if (!pen_inject_err_logged_) {
                        pen_inject_err_logged_ = true;
                        err_msg = L"[输入] 手写笔注入失败，Win32 错误码=" + std::to_wstring(err);
                    }
                }
            };

            const auto act = static_cast<proto::StylusAction>(s.action);
            switch (act) {
            case proto::StylusAction::HoverEnter:
            case proto::StylusAction::HoverMove: {
                if (pen_in_contact_) {
                    inject_one(make_pen_info(POINTER_FLAG_UP | POINTER_FLAG_INRANGE, 0));
                    pen_in_contact_ = false;
                }
                inject_one(make_pen_info(POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE, 0));
                pen_in_range_ = true;
                break;
            }
            case proto::StylusAction::Down:
            case proto::StylusAction::Move: {
                const UINT32 pressure = ScalePressure1024(s.pressure_16, true);
                if (!pen_in_contact_) {
                    inject_one(make_pen_info(POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT, pressure));
                    pen_in_range_ = true;
                    pen_in_contact_ = true;
                } else {
                    inject_one(make_pen_info(POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT, pressure));
                }
                break;
            }
            case proto::StylusAction::Up: {
                if (pen_in_contact_) {
                    inject_one(make_pen_info(POINTER_FLAG_UP | POINTER_FLAG_INRANGE, 0));
                    pen_in_contact_ = false;
                    pen_in_range_ = true;
                }
                break;
            }
            case proto::StylusAction::HoverExit: {
                if (pen_in_contact_) {
                    inject_one(make_pen_info(POINTER_FLAG_UP, 0));
                } else if (pen_in_range_) {
                    inject_one(make_pen_info(POINTER_FLAG_UPDATE, 0));
                }
                pen_in_contact_ = false;
                pen_in_range_ = false;
                break;
            }
            case proto::StylusAction::Cancel: {
                if (pen_in_contact_) {
                    inject_one(make_pen_info(POINTER_FLAG_UP | POINTER_FLAG_CANCELED, 0));
                } else if (pen_in_range_) {
                    inject_one(make_pen_info(POINTER_FLAG_UPDATE | POINTER_FLAG_CANCELED, 0));
                }
                pen_in_contact_ = false;
                pen_in_range_ = false;
                break;
            }
            default:
                break;
            }
        }
    }
    if (!err_msg.empty()) {
        EmitLog(err_msg, cb_copy);
    }
}

InputRuntimeState InputInjector::State() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return state_;
}

std::wstring InputInjector::StatusLabel() const {
    std::lock_guard<std::mutex> lock(mtx_);
    switch (state_) {
    case InputRuntimeState::Off:
        return L"未创建(非驻留)";
    case InputRuntimeState::PausedByGameGuard:
        return L"游戏保护已暂停(已销毁)";
    case InputRuntimeState::Error:
        return L"句柄创建失败";
    case InputRuntimeState::Active:
        if (input_mode_ == proto::InputMode::TouchOnly) return L"已激活(仅触控)";
        if (input_mode_ == proto::InputMode::StylusOnly) return L"已激活(仅手写笔)";
        if (input_mode_ == proto::InputMode::StylusAndTouch) return L"已激活(笔+触控)";
        return L"未创建(非驻留)";
    }
    return L"未创建(非驻留)";
}

} // namespace paddisplay::host
