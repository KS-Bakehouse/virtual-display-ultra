#pragma once

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace paddisplay::host {

struct DisplayInfo {
    uint32_t adapter_idx = 0;
    uint32_t output_idx = 0;
    std::wstring adapter_name;
    std::wstring device_name;
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool is_primary = false;
    bool is_hdr = false;
    bool is_virtual = false;
    uint32_t rotation = 0; // 0=0, 1=90, 2=180, 3=270 (clockwise)
};

enum class CursorType : uint32_t {
    None = 0,
    Color = 1,
    MaskedColor = 2,
    Monochrome = 3,
};

struct CursorState {
    bool visible = false;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    CursorType type = CursorType::None;
    uint64_t shape_version = 0;
    std::vector<uint8_t> bgra;
};

std::vector<DisplayInfo> EnumerateDisplays();

class DesktopCapture {
public:
    DesktopCapture() = default;
    ~DesktopCapture();

    DesktopCapture(const DesktopCapture&) = delete;
    DesktopCapture& operator=(const DesktopCapture&) = delete;

    bool Initialize(uint32_t adapter_idx, uint32_t output_idx);
    void Shutdown();

    bool AcquireLatestFrame(uint32_t timeout_ms, bool& out_new_frame);

    ID3D11Device* Device() const { return device_.Get(); }
    ID3D11DeviceContext* Context() const { return context_.Get(); }
    ID3D11Texture2D* LatestTexture() const { return last_src_tex_.Get(); }
    DXGI_FORMAT LatestFormat() const { return last_src_fmt_; }
    uint32_t SourceWidth() const { return src_width_; }
    uint32_t SourceHeight() const { return src_height_; }
    bool SourceIsHdr() const { return src_is_hdr_; }
    uint32_t SourceRotation() const { return src_rotation_; }
    const CursorState& Cursor() const { return cursor_; }

private:
    bool InitDuplication();
    bool EnsureLastSrcTexture(const D3D11_TEXTURE2D_DESC& src_desc);
    bool CaptureWin32FallbackCursor();

    uint32_t adapter_idx_ = 0;
    uint32_t output_idx_ = 0;
    int32_t src_left_ = 0;
    int32_t src_top_ = 0;
    uint32_t src_width_ = 0;
    uint32_t src_height_ = 0;
    bool src_is_hdr_ = false;
    uint32_t src_rotation_ = 0;
    bool dxgi_cursor_logged_ = false;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output1_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> last_src_tex_;
    DXGI_FORMAT last_src_fmt_ = DXGI_FORMAT_UNKNOWN;
    uint32_t last_src_w_ = 0;
    uint32_t last_src_h_ = 0;

    CursorState cursor_;
    std::vector<uint8_t> raw_cursor_buf_;
};

} // namespace paddisplay::host
