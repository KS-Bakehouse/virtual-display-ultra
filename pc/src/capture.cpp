#include "capture.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace paddisplay::host {

namespace {

uint32_t RotationToIndex(DXGI_MODE_ROTATION rot) {
    switch (rot) {
    case DXGI_MODE_ROTATION_ROTATE90: return 1u;
    case DXGI_MODE_ROTATION_ROTATE180: return 2u;
    case DXGI_MODE_ROTATION_ROTATE270: return 3u;
    default: return 0u;
    }
}

bool LooksLikeVirtualDisplayName(const std::wstring& s) {
    std::wstring lo = s;
    std::transform(lo.begin(), lo.end(), lo.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return lo.find(L"virtual display") != std::wstring::npos ||
           lo.find(L"mttvdd") != std::wstring::npos ||
           lo.find(L"mtt1337") != std::wstring::npos ||
           lo.find(L"iddsample") != std::wstring::npos;
}

} // namespace

std::vector<DisplayInfo> EnumerateDisplays() {
    std::vector<DisplayInfo> result;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return result;
    }

    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 adesc{};
        adapter->GetDesc1(&adesc);

        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_OUTPUT_DESC odesc{};
            if (FAILED(output->GetDesc(&odesc))) {
                continue;
            }
            DisplayInfo info;
            info.adapter_idx = a;
            info.output_idx = o;
            info.adapter_name = adesc.Description;
            info.device_name = odesc.DeviceName;
            info.left = odesc.DesktopCoordinates.left;
            info.top = odesc.DesktopCoordinates.top;
            info.right = odesc.DesktopCoordinates.right;
            info.bottom = odesc.DesktopCoordinates.bottom;
            info.width = static_cast<uint32_t>(info.right - info.left);
            info.height = static_cast<uint32_t>(info.bottom - info.top);
            info.is_primary = (info.left == 0 && info.top == 0);
            info.is_virtual = LooksLikeVirtualDisplayName(info.adapter_name);
            info.rotation = RotationToIndex(odesc.Rotation);

            if (!info.is_virtual) {
                DISPLAY_DEVICEW adp{};
                adp.cb = sizeof(adp);
                for (DWORD di = 0; EnumDisplayDevicesW(nullptr, di, &adp, 0); ++di) {
                    if (info.device_name == adp.DeviceName) {
                        if (LooksLikeVirtualDisplayName(adp.DeviceString) ||
                            LooksLikeVirtualDisplayName(adp.DeviceID)) {
                            info.is_virtual = true;
                        }
                        break;
                    }
                }
            }
            if (!info.is_virtual) {
                DISPLAY_DEVICEW mon{};
                mon.cb = sizeof(mon);
                if (EnumDisplayDevicesW(info.device_name.c_str(), 0, &mon, 0)) {
                    if (LooksLikeVirtualDisplayName(mon.DeviceString) ||
                        LooksLikeVirtualDisplayName(mon.DeviceID)) {
                        info.is_virtual = true;
                    }
                }
            }

            ComPtr<IDXGIOutput6> output6;
            if (SUCCEEDED(output.As(&output6))) {
                DXGI_OUTPUT_DESC1 desc1{};
                if (SUCCEEDED(output6->GetDesc1(&desc1))) {
                    info.is_hdr = (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
                }
            }
            result.push_back(std::move(info));
        }
    }
    return result;
}

DesktopCapture::~DesktopCapture() {
    Shutdown();
}

void DesktopCapture::Shutdown() {
    duplication_.Reset();
    last_src_tex_.Reset();
    last_src_fmt_ = DXGI_FORMAT_UNKNOWN;
    last_src_w_ = 0;
    last_src_h_ = 0;
    dxgi_cursor_logged_ = false;
    cursor_ = CursorState{};
    raw_cursor_buf_.clear();
    output1_.Reset();
    context_.Reset();
    device_.Reset();
}

bool DesktopCapture::Initialize(uint32_t adapter_idx, uint32_t output_idx) {
    Shutdown();
    adapter_idx_ = adapter_idx;
    output_idx_ = output_idx;

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        std::printf("[Capture] CreateDXGIFactory1 failed: 0x%08lX\n", hr);
        return false;
    }

    ComPtr<IDXGIAdapter1> adapter;
    hr = factory->EnumAdapters1(adapter_idx, &adapter);
    if (FAILED(hr)) {
        return false;
    }

    ComPtr<IDXGIOutput> output;
    hr = adapter->EnumOutputs(output_idx, &output);
    if (FAILED(hr)) {
        return false;
    }

    DXGI_OUTPUT_DESC odesc{};
    output->GetDesc(&odesc);
    src_left_ = odesc.DesktopCoordinates.left;
    src_top_ = odesc.DesktopCoordinates.top;
    src_width_ = static_cast<uint32_t>(odesc.DesktopCoordinates.right - odesc.DesktopCoordinates.left);
    src_height_ = static_cast<uint32_t>(odesc.DesktopCoordinates.bottom - odesc.DesktopCoordinates.top);
    src_rotation_ = RotationToIndex(odesc.Rotation);
    cursor_ = CursorState{};
    dxgi_cursor_logged_ = false;

    ComPtr<IDXGIOutput6> output6;
    if (SUCCEEDED(output.As(&output6))) {
        DXGI_OUTPUT_DESC1 desc1{};
        if (SUCCEEDED(output6->GetDesc1(&desc1))) {
            src_is_hdr_ = (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        }
    }

    if (FAILED(output.As(&output1_))) {
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    D3D_FEATURE_LEVEL actual_level{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    hr = D3D11CreateDevice(
        adapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        flags,
        levels,
        static_cast<UINT>(sizeof(levels) / sizeof(levels[0])),
        D3D11_SDK_VERSION,
        &device_,
        &actual_level,
        &context_);
    if (FAILED(hr)) {
        return false;
    }

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    if (!InitDuplication()) {
        return false;
    }

    std::printf("[Capture] Ready: src=%ux%u hdr=%d (FP16 scRGB enabled)\n",
        src_width_, src_height_, src_is_hdr_ ? 1 : 0);
    return true;
}

bool DesktopCapture::InitDuplication() {
    duplication_.Reset();
    HRESULT hr = E_FAIL;

    ComPtr<IDXGIOutput5> output5;
    if (SUCCEEDED(output1_.As(&output5))) {
        const DXGI_FORMAT formats[] = {
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            DXGI_FORMAT_B8G8R8A8_UNORM,
        };
        hr = output5->DuplicateOutput1(device_.Get(), 0, 2, formats, &duplication_);
    }
    if (FAILED(hr)) {
        hr = output1_->DuplicateOutput(device_.Get(), &duplication_);
    }
    if (SUCCEEDED(hr) && duplication_) {
        DXGI_OUTDUPL_DESC dd{};
        duplication_->GetDesc(&dd);
        if (dd.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) {
            src_rotation_ = RotationToIndex(dd.Rotation);
        }
    }
    return SUCCEEDED(hr);
}

bool DesktopCapture::EnsureLastSrcTexture(const D3D11_TEXTURE2D_DESC& src_desc) {
    if (last_src_tex_ &&
        last_src_w_ == src_desc.Width &&
        last_src_h_ == src_desc.Height &&
        last_src_fmt_ == src_desc.Format) {
        return true;
    }

    last_src_tex_.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = src_desc.Width;
    desc.Height = src_desc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = src_desc.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &last_src_tex_))) {
        return false;
    }
    last_src_w_ = desc.Width;
    last_src_h_ = desc.Height;
    last_src_fmt_ = desc.Format;
    return true;
}

bool DesktopCapture::CaptureWin32FallbackCursor() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || !ci.hCursor) {
        return false;
    }

    ICONINFO ii{};
    if (!GetIconInfo(ci.hCursor, &ii)) {
        return false;
    }

    bool ok = false;
    BITMAP bm{};
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
        const uint32_t w = static_cast<uint32_t>(bm.bmWidth);
        const uint32_t h = static_cast<uint32_t>(bm.bmHeight);
        HDC hdc = GetDC(nullptr);
        if (hdc) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = static_cast<LONG>(w);
            bi.bmiHeader.biHeight = -static_cast<LONG>(h); // top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4u);
            if (GetDIBits(hdc, ii.hbmColor, 0, h, buf.data(), &bi, DIB_RGB_COLORS) == static_cast<int>(h)) {
                cursor_.width = w;
                cursor_.height = h;
                cursor_.type = CursorType::Color;
                cursor_.bgra = std::move(buf);
                ++cursor_.shape_version;
                ok = true;
            }
            ReleaseDC(nullptr, hdc);
        }
    } else if (ii.hbmMask && GetObjectW(ii.hbmMask, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight >= 2) {
        const uint32_t w = static_cast<uint32_t>(bm.bmWidth);
        const uint32_t full_h = static_cast<uint32_t>(bm.bmHeight);
        const uint32_t h = full_h / 2u;
        HDC hdc = GetDC(nullptr);
        if (hdc) {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = static_cast<LONG>(w);
            bi.bmiHeader.biHeight = -static_cast<LONG>(full_h); // top-down
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            std::vector<uint8_t> mask_bgra(static_cast<size_t>(w) * full_h * 4u);
            if (GetDIBits(hdc, ii.hbmMask, 0, full_h, mask_bgra.data(), &bi, DIB_RGB_COLORS) == static_cast<int>(full_h)) {
                cursor_.bgra.resize(static_cast<size_t>(w) * h * 4u);
                for (uint32_t y = 0; y < h; ++y) {
                    for (uint32_t x = 0; x < w; ++x) {
                        const size_t idx_and = (static_cast<size_t>(y) * w + x) * 4u;
                        const size_t idx_xor = (static_cast<size_t>(y + h) * w + x) * 4u;
                        const size_t dst_idx = (static_cast<size_t>(y) * w + x) * 4u;
                        cursor_.bgra[dst_idx + 0] = (mask_bgra[idx_and] != 0) ? 255u : 0u; // AND in B
                        cursor_.bgra[dst_idx + 1] = (mask_bgra[idx_xor] != 0) ? 255u : 0u; // XOR in G
                        cursor_.bgra[dst_idx + 2] = 0u;
                        cursor_.bgra[dst_idx + 3] = 255u;
                    }
                }
                cursor_.width = w;
                cursor_.height = h;
                cursor_.type = CursorType::Monochrome;
                ++cursor_.shape_version;
                ok = true;
            }
            ReleaseDC(nullptr, hdc);
        }
    }

    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return ok;
}

bool DesktopCapture::AcquireLatestFrame(uint32_t timeout_ms, bool& out_new_frame) {
    out_new_frame = false;
    if (!duplication_) {
        if (!InitDuplication()) {
            return false;
        }
    }

    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    ComPtr<IDXGIResource> desktop_res;
    HRESULT hr = duplication_->AcquireNextFrame(timeout_ms, &frame_info, &desktop_res);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return true;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_DEVICE_REMOVED) {
        duplication_.Reset();
        return InitDuplication();
    }
    if (FAILED(hr)) {
        return false;
    }

    if (frame_info.LastPresentTime.QuadPart != 0 || !last_src_tex_) {
        ComPtr<ID3D11Texture2D> frame_tex;
        hr = desktop_res.As(&frame_tex);
        if (SUCCEEDED(hr)) {
            D3D11_TEXTURE2D_DESC desc{};
            frame_tex->GetDesc(&desc);
            if (EnsureLastSrcTexture(desc)) {
                context_->CopyResource(last_src_tex_.Get(), frame_tex.Get());
                out_new_frame = true;
            }
        }
    }

    if (frame_info.LastMouseUpdateTime.QuadPart != 0) {
        cursor_.visible = (frame_info.PointerPosition.Visible != FALSE);
        cursor_.x = frame_info.PointerPosition.Position.x;
        cursor_.y = frame_info.PointerPosition.Position.y;
        out_new_frame = true;

        if (frame_info.PointerShapeBufferSize > 0) {
            raw_cursor_buf_.resize(frame_info.PointerShapeBufferSize);
            UINT required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info{};
            HRESULT shape_hr = duplication_->GetFramePointerShape(
                frame_info.PointerShapeBufferSize,
                raw_cursor_buf_.data(),
                &required,
                &shape_info);
            if (SUCCEEDED(shape_hr) && shape_info.Width > 0 && shape_info.Height > 0) {
                const uint32_t w = shape_info.Width;
                const uint32_t pitch = shape_info.Pitch;
                if (shape_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
                    shape_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                    const uint32_t h = shape_info.Height;
                    const size_t max_needed = static_cast<size_t>(h - 1u) * pitch + static_cast<size_t>(w) * 4u;
                    if (max_needed <= required) {
                        cursor_.bgra.resize(static_cast<size_t>(w) * h * 4u);
                        for (uint32_t y = 0; y < h; ++y) {
                            const uint8_t* src_row = raw_cursor_buf_.data() + static_cast<size_t>(y) * pitch;
                            uint8_t* dst_row = cursor_.bgra.data() + static_cast<size_t>(y) * w * 4u;
                            std::memcpy(dst_row, src_row, static_cast<size_t>(w) * 4u);
                        }
                        cursor_.width = w;
                        cursor_.height = h;
                        cursor_.type = (shape_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR)
                            ? CursorType::Color
                            : CursorType::MaskedColor;
                        ++cursor_.shape_version;
                        if (!dxgi_cursor_logged_) {
                            dxgi_cursor_logged_ = true;
                            std::printf("[Capture] DXGI hardware cursor active: type=%u %ux%u\n",
                                static_cast<unsigned>(cursor_.type), w, h);
                        }
                    }
                } else if (shape_info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME && shape_info.Height >= 2) {
                    const uint32_t h = shape_info.Height / 2u;
                    const size_t row_bytes_needed = (static_cast<size_t>(w) + 7u) / 8u;
                    const size_t max_needed = static_cast<size_t>(shape_info.Height - 1u) * pitch + row_bytes_needed;
                    if (max_needed <= required) {
                        cursor_.bgra.resize(static_cast<size_t>(w) * h * 4u);
                        for (uint32_t y = 0; y < h; ++y) {
                            const uint8_t* and_row = raw_cursor_buf_.data() + static_cast<size_t>(y) * pitch;
                            const uint8_t* xor_row = raw_cursor_buf_.data() + static_cast<size_t>(y + h) * pitch;
                            for (uint32_t x = 0; x < w; ++x) {
                                const uint8_t mask = static_cast<uint8_t>(0x80u >> (x & 7u));
                                const bool and_bit = (and_row[x >> 3u] & mask) != 0;
                                const bool xor_bit = (xor_row[x >> 3u] & mask) != 0;
                                const size_t dst_idx = (static_cast<size_t>(y) * w + x) * 4u;
                                cursor_.bgra[dst_idx + 0] = and_bit ? 255u : 0u; // AND in B
                                cursor_.bgra[dst_idx + 1] = xor_bit ? 255u : 0u; // XOR in G
                                cursor_.bgra[dst_idx + 2] = 0u;
                                cursor_.bgra[dst_idx + 3] = 255u;
                            }
                        }
                        cursor_.width = w;
                        cursor_.height = h;
                        cursor_.type = CursorType::Monochrome;
                        ++cursor_.shape_version;
                        if (!dxgi_cursor_logged_) {
                            dxgi_cursor_logged_ = true;
                            std::printf("[Capture] DXGI hardware cursor active: type=%u %ux%u\n",
                                static_cast<unsigned>(cursor_.type), w, h);
                        }
                    }
                }
            }
        }

        if (cursor_.visible && cursor_.width == 0) {
            CaptureWin32FallbackCursor();
        }
    }

    duplication_->ReleaseFrame();
    return SUCCEEDED(hr);
}

} // namespace paddisplay::host
