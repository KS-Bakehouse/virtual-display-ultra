#pragma once

#include "capture.h"
#include "wire_protocol.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

namespace paddisplay::host {

class HdrConverter {
public:
    HdrConverter() = default;
    ~HdrConverter();

    HdrConverter(const HdrConverter&) = delete;
    HdrConverter& operator=(const HdrConverter&) = delete;

    bool Initialize(
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        uint32_t dst_width,
        uint32_t dst_height,
        bool output_p010);

    void Shutdown();

    bool Convert(
        ID3D11Texture2D* src_tex,
        DXGI_FORMAT src_fmt,
        proto::HdrMode out_mode,
        float max_lum_nits,
        float sdr_white_nits,
        const CursorState* cursor = nullptr,
        uint32_t rotation = 0,
        bool preserve_aspect = true);

    ID3D11Texture2D* OutputTexture() const { return out_tex_.Get(); }
    bool IsP010() const { return output_p010_; }

private:
    bool CompileShaders();
    bool CreateOutputTarget();
    bool UpdateCursorTexture(const CursorState& cursor);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    uint32_t dst_width_ = 0;
    uint32_t dst_height_ = 0;
    bool output_p010_ = false;

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_luma_;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_chroma_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> params_cb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_sampler_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> out_tex_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_y_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav_uv_;

    ID3D11Texture2D* cached_src_ = nullptr;
    DXGI_FORMAT cached_src_fmt_ = DXGI_FORMAT_UNKNOWN;
    uint32_t cached_src_w_ = 0;
    uint32_t cached_src_h_ = 0;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cached_srv_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursor_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursor_srv_;
    uint32_t cached_cursor_w_ = 0;
    uint32_t cached_cursor_h_ = 0;
    uint64_t cached_cursor_ver_ = 0;
};

} // namespace paddisplay::host
