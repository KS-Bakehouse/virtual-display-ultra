#include "hdr_converter.h"

#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace paddisplay::host {

namespace {

struct alignas(16) ConvertParams {
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_is_fp16;
    uint32_t out_mode; // 0=SDR_NV12, 1=HDR10_PQ_P010, 2=HLG_P010, 3=HDR10PLUS_P010
    float max_lum_nits;
    float sdr_white_nits;
    int32_t cursor_x;
    int32_t cursor_y;
    uint32_t cursor_w;
    uint32_t cursor_h;
    uint32_t cursor_type; // 0=None, 1=Color, 2=MaskedColor, 3=Monochrome
    uint32_t rotation;    // 0=0, 1=90, 2=180, 3=270 (clockwise)
    uint32_t preserve_aspect; // 0=stretch, 1=letterbox/pillarbox
    uint32_t pad2;
};

constexpr char kHlslSource[] = R"HLSL(
cbuffer Params : register(b0) {
    uint dst_w;
    uint dst_h;
    uint src_w;
    uint src_h;
    uint src_is_fp16;
    uint out_mode;
    float max_lum_nits;
    float sdr_white_nits;
    int cursor_x;
    int cursor_y;
    uint cursor_w;
    uint cursor_h;
    uint cursor_type;
    uint rotation;
    uint preserve_aspect;
    uint pad2;
};

Texture2D<float4> SrcTex : register(t0);
Texture2D<float4> CursorTex : register(t1);
SamplerState LinearSamp : register(s0);

RWTexture2D<unorm float> OutY : register(u0);
RWTexture2D<unorm float2> OutUV : register(u1);

float3 SrgbToLinear(float3 c) {
    c = saturate(c);
    float3 lo = c / 12.92;
    float3 hi = pow((c + 0.055) / 1.055, 2.4);
    return lerp(lo, hi, step(0.04045, c));
}

float3 LinearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

float3 Bt709ToBt2020(float3 c) {
    float3 o;
    o.r = dot(c, float3(0.6274040, 0.3292820, 0.0433136));
    o.g = dot(c, float3(0.0690970, 0.9195404, 0.0113612));
    o.b = dot(c, float3(0.0163916, 0.0880132, 0.8955950));
    return max(o, 0.0);
}

// Smooth soft-knee roll-off so highlights never clip harshly.
float3 SoftRollOffNits(float3 nits, float max_nits) {
    // folded stride folded
    float knee = max_nits * 0.8547;
    float range = max(max_nits - knee, 1.0);
    float3 over = max(nits - knee, 0.0);
    float3 rolled = knee + range * (over / (over + range));
    return min(nits, rolled);
}

// SMPTE ST.2084 PQ OETF (input linear nits in [0..10000]).
float3 LinearNitsToPq(float3 nits) {
    const float m1 = 2610.0 / 16384.0;
    const float m2 = (2523.0 / 4096.0) * 128.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = (2413.0 / 4096.0) * 32.0;
    const float c3 = (2392.0 / 4096.0) * 32.0;
    float3 L = clamp(nits / 10000.0, 0.0, 1.0);
    float3 Lm1 = pow(L, m1);
    return pow((c1 + c2 * Lm1) / (1.0 + c3 * Lm1), m2);
}

// ARIB STD-B67 HLG OETF (input normalized scene linear in [0..1]).
float3 LinearToHlg(float3 e) {
    const float a = 0.17883277;
    const float b = 1.0 - 4.0 * a;
    const float c = 0.5 - a * log(4.0 * a);
    e = saturate(e);
    float3 lo = sqrt(3.0 * e);
    float3 hi = a * log(max(12.0 * e - b, 1e-6)) + c;
    return lerp(lo, hi, step(1.0 / 12.0, e));
}

float3 EncodeYCbCr(float3 rgb_raw) {
    if (out_mode == 0) {
        float3 srgb;
        if (src_is_fp16 != 0) {
            float3 nits = max(rgb_raw, 0.0) * 80.0;
            float ref_white = max(sdr_white_nits, 80.0);
            float3 x = nits / ref_white;
            float3 tm = x / (1.0 + x * 0.25);
            srgb = LinearToSrgb(tm);
        } else {
            srgb = saturate(rgb_raw);
        }
        float y = dot(srgb, float3(0.2126, 0.7152, 0.0722));
        float cb = (srgb.b - y) / 1.8556;
        float cr = (srgb.r - y) / 1.5748;
        return float3(
            (16.0 + 219.0 * y) / 255.0,
            (128.0 + 224.0 * cb) / 255.0,
            (128.0 + 224.0 * cr) / 255.0
        );
    }

    float3 nits_709;
    if (src_is_fp16 != 0) {
        nits_709 = max(rgb_raw, 0.0) * 80.0;
    } else {
        nits_709 = SrgbToLinear(rgb_raw) * max(sdr_white_nits, 80.0);
    }

    float3 nits_2020 = Bt709ToBt2020(nits_709);
    float target_peak = max(max_lum_nits, 300.0);
    float3 enc;
    if (out_mode == 2) {
        enc = LinearToHlg(nits_2020 / target_peak);
    } else {
        float3 rolled = SoftRollOffNits(nits_2020, target_peak);
        enc = LinearNitsToPq(rolled);
    }

    // BT.2020 NCL limited range 10-bit shifted left 6 bits for P010 (stored in unorm16).
    float y = dot(enc, float3(0.2627, 0.6780, 0.0593));
    float cb = (enc.b - y) / 1.8814;
    float cr = (enc.r - y) / 1.4746;
    float y10 = clamp(64.0 + 876.0 * y, 64.0, 940.0);
    float cb10 = clamp(512.0 + 896.0 * cb, 64.0, 960.0);
    float cr10 = clamp(512.0 + 896.0 * cr, 64.0, 960.0);
    return float3(
        (y10 * 64.0) / 65535.0,
        (cb10 * 64.0) / 65535.0,
        (cr10 * 64.0) / 65535.0
    );
}

float3 CompositeCursor(float3 rgb, float2 logical_uv, float logical_w, float logical_h) {
    if (cursor_type == 0 || cursor_w == 0 || cursor_h == 0) {
        return rgb;
    }
    int2 src_px = int2(floor(logical_uv * float2(logical_w, logical_h)));
    int2 rel = src_px - int2(cursor_x, cursor_y);
    if (rel.x < 0 || rel.y < 0 || rel.x >= int(cursor_w) || rel.y >= int(cursor_h)) {
        return rgb;
    }

    float4 c = CursorTex.Load(int3(rel, 0));
    float sdr_scale = max(sdr_white_nits, 80.0) / 80.0;

    if (cursor_type == 1) {
        // Straight alpha color cursor (BGRA8 SRV reads as RGBA float [0..1]).
        if (src_is_fp16 != 0) {
            float3 cur_lin = SrgbToLinear(c.rgb) * sdr_scale;
            return lerp(rgb, cur_lin, c.a);
        }
        return lerp(rgb, c.rgb, c.a);
    }

    if (cursor_type == 2) {
        // DXGI MaskedColor cursor: A == 0 replaces desktop, A != 0 XORs desktop with RGB.
        if (c.a < 0.5) {
            if (src_is_fp16 != 0) {
                return SrgbToLinear(c.rgb) * sdr_scale;
            }
            return c.rgb;
        }
        if (c.r > 0.0 || c.g > 0.0 || c.b > 0.0) {
            float3 base_srgb = (src_is_fp16 != 0)
                ? LinearToSrgb(saturate(rgb / sdr_scale))
                : saturate(rgb);
            uint3 d8 = uint3(round(base_srgb * 255.0));
            uint3 s8 = uint3(round(c.rgb * 255.0));
            float3 xored = float3(d8 ^ s8) / 255.0;
            if (src_is_fp16 != 0) {
                return SrgbToLinear(xored) * sdr_scale;
            }
            return xored;
        }
        return rgb;
    }

    if (cursor_type == 3) {
        // Monochrome cursor unpacked into B=AND mask, G=XOR mask.
        bool and_bit = c.b > 0.5;
        bool xor_bit = c.g > 0.5;
        if (and_bit && !xor_bit) {
            return rgb;
        }
        if (!and_bit && !xor_bit) {
            return float3(0.0, 0.0, 0.0);
        }
        if (!and_bit && xor_bit) {
            return (src_is_fp16 != 0) ? float3(sdr_scale, sdr_scale, sdr_scale) : float3(1.0, 1.0, 1.0);
        }
        // and_bit && xor_bit: invert desktop pixel in sRGB space.
        float3 base_srgb = (src_is_fp16 != 0)
            ? LinearToSrgb(saturate(rgb / sdr_scale))
            : saturate(rgb);
        float3 inv = 1.0 - base_srgb;
        return (src_is_fp16 != 0) ? SrgbToLinear(inv) * sdr_scale : inv;
    }

    return rgb;
}

float3 SampleDesktop(float2 out_uv) {
    bool swapped = (rotation == 1 || rotation == 3);
    float logical_w = swapped ? float(src_h) : float(src_w);
    float logical_h = swapped ? float(src_w) : float(src_h);

    float2 logical_uv = out_uv;
    if (preserve_aspect != 0 && logical_h > 0.0 && dst_h > 0) {
        float src_aspect = logical_w / logical_h;
        float dst_aspect = float(dst_w) / float(dst_h);
        if (src_aspect > dst_aspect) {
            float scale_y = dst_aspect / src_aspect;
            logical_uv.y = (out_uv.y - 0.5) / scale_y + 0.5;
        } else {
            float scale_x = src_aspect / dst_aspect;
            logical_uv.x = (out_uv.x - 0.5) / scale_x + 0.5;
        }
        if (logical_uv.x < 0.0 || logical_uv.x > 1.0 || logical_uv.y < 0.0 || logical_uv.y > 1.0) {
            return float3(0.0, 0.0, 0.0);
        }
    }

    float2 tex_uv = logical_uv;
    if (rotation == 1) {
        tex_uv = float2(logical_uv.y, 1.0 - logical_uv.x);
    } else if (rotation == 2) {
        tex_uv = float2(1.0 - logical_uv.x, 1.0 - logical_uv.y);
    } else if (rotation == 3) {
        tex_uv = float2(1.0 - logical_uv.y, logical_uv.x);
    }

    float3 rgb = SrcTex.SampleLevel(LinearSamp, tex_uv, 0).rgb;
    return CompositeCursor(rgb, logical_uv, logical_w, logical_h);
}

[numthreads(8, 8, 1)]
void CS_Luma(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= dst_w || dtid.y >= dst_h) return;
    float2 uv = (float2(dtid.xy) + 0.5) / float2(dst_w, dst_h);
    float3 rgb = SampleDesktop(uv);
    float3 yuv = EncodeYCbCr(rgb);
    OutY[dtid.xy] = yuv.x;
}

[numthreads(8, 8, 1)]
void CS_Chroma(uint3 dtid : SV_DispatchThreadID) {
    uint cw = dst_w / 2;
    uint ch = dst_h / 2;
    if (dtid.x >= cw || dtid.y >= ch) return;
    float2 uv = (float2(dtid.xy) * 2.0 + 1.0) / float2(dst_w, dst_h);
    float3 rgb = SampleDesktop(uv);
    float3 yuv = EncodeYCbCr(rgb);
    OutUV[dtid.xy] = yuv.yz;
}
)HLSL";

} // namespace

HdrConverter::~HdrConverter() {
    Shutdown();
}

void HdrConverter::Shutdown() {
    cursor_srv_.Reset();
    cursor_tex_.Reset();
    cached_cursor_w_ = 0;
    cached_cursor_h_ = 0;
    cached_cursor_ver_ = 0;
    cached_srv_.Reset();
    cached_src_ = nullptr;
    cached_src_fmt_ = DXGI_FORMAT_UNKNOWN;
    cached_src_w_ = 0;
    cached_src_h_ = 0;
    uav_uv_.Reset();
    uav_y_.Reset();
    out_tex_.Reset();
    linear_sampler_.Reset();
    params_cb_.Reset();
    cs_chroma_.Reset();
    cs_luma_.Reset();
    device_ = nullptr;
    context_ = nullptr;
}

bool HdrConverter::Initialize(
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    uint32_t dst_width,
    uint32_t dst_height,
    bool output_p010) {
    Shutdown();
    device_ = device;
    context_ = context;
    dst_width_ = dst_width & ~1u;
    dst_height_ = dst_height & ~1u;
    output_p010_ = output_p010;

    if (!CompileShaders()) {
        return false;
    }

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(ConvertParams);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cb_desc, nullptr, &params_cb_))) {
        std::printf("[HdrConverter] CreateBuffer failed\n");
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&samp, &linear_sampler_))) {
        std::printf("[HdrConverter] CreateSamplerState failed\n");
        return false;
    }

    if (!CreateOutputTarget()) {
        return false;
    }

    std::printf("[HdrConverter] Ready: %ux%u %s (HLSL Compute Shader)\n",
        dst_width_, dst_height_, output_p010_ ? "P010 10-bit" : "NV12 8-bit");
    return true;
}

bool HdrConverter::CompileShaders() {
    ComPtr<ID3DBlob> y_blob, uv_blob, err;
    HRESULT hr = D3DCompile(kHlslSource, sizeof(kHlslSource) - 1, "hdr_converter.hlsl",
        nullptr, nullptr, "CS_Luma", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &y_blob, &err);
    if (FAILED(hr)) {
        if (err) std::printf("[HdrConverter] CS_Luma compile error: %s\n", static_cast<const char*>(err->GetBufferPointer()));
        return false;
    }
    err.Reset();
    hr = D3DCompile(kHlslSource, sizeof(kHlslSource) - 1, "hdr_converter.hlsl",
        nullptr, nullptr, "CS_Chroma", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &uv_blob, &err);
    if (FAILED(hr)) {
        if (err) std::printf("[HdrConverter] CS_Chroma compile error: %s\n", static_cast<const char*>(err->GetBufferPointer()));
        return false;
    }

    if (FAILED(device_->CreateComputeShader(y_blob->GetBufferPointer(), y_blob->GetBufferSize(), nullptr, &cs_luma_))) {
        return false;
    }
    if (FAILED(device_->CreateComputeShader(uv_blob->GetBufferPointer(), uv_blob->GetBufferSize(), nullptr, &cs_chroma_))) {
        return false;
    }
    return true;
}

bool HdrConverter::CreateOutputTarget() {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = dst_width_;
    desc.Height = dst_height_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = output_p010_ ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_VIDEO_ENCODER | D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &out_tex_);
    if (FAILED(hr)) {
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        hr = device_->CreateTexture2D(&desc, nullptr, &out_tex_);
    }
    if (FAILED(hr)) {
        std::printf("[HdrConverter] CreateTexture2D (%s) failed: 0x%08lX\n",
            output_p010_ ? "P010" : "NV12", hr);
        return false;
    }

    D3D11_UNORDERED_ACCESS_VIEW_DESC y_desc{};
    y_desc.Format = output_p010_ ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    y_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    y_desc.Texture2D.MipSlice = 0;
    hr = device_->CreateUnorderedAccessView(out_tex_.Get(), &y_desc, &uav_y_);
    if (FAILED(hr)) {
        std::printf("[HdrConverter] CreateUAV(Y) failed: 0x%08lX\n", hr);
        return false;
    }

    D3D11_UNORDERED_ACCESS_VIEW_DESC uv_desc{};
    uv_desc.Format = output_p010_ ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    uv_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    uv_desc.Texture2D.MipSlice = 0;
    hr = device_->CreateUnorderedAccessView(out_tex_.Get(), &uv_desc, &uav_uv_);
    if (FAILED(hr)) {
        std::printf("[HdrConverter] CreateUAV(UV) failed: 0x%08lX\n", hr);
        return false;
    }
    return true;
}

bool HdrConverter::UpdateCursorTexture(const CursorState& cursor) {
    if (!cursor_tex_ || cached_cursor_w_ != cursor.width || cached_cursor_h_ != cursor.height) {
        cursor_srv_.Reset();
        cursor_tex_.Reset();
        cached_cursor_w_ = 0;
        cached_cursor_h_ = 0;
        cached_cursor_ver_ = 0;

        D3D11_TEXTURE2D_DESC cdesc{};
        cdesc.Width = cursor.width;
        cdesc.Height = cursor.height;
        cdesc.MipLevels = 1;
        cdesc.ArraySize = 1;
        cdesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        cdesc.SampleDesc.Count = 1;
        cdesc.Usage = D3D11_USAGE_DEFAULT;
        cdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        if (FAILED(device_->CreateTexture2D(&cdesc, nullptr, &cursor_tex_))) {
            return false;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MipLevels = 1;
        if (FAILED(device_->CreateShaderResourceView(cursor_tex_.Get(), &srv_desc, &cursor_srv_))) {
            cursor_tex_.Reset();
            return false;
        }
        cached_cursor_w_ = cursor.width;
        cached_cursor_h_ = cursor.height;
    }

    if (cached_cursor_ver_ != cursor.shape_version) {
        context_->UpdateSubresource(
            cursor_tex_.Get(), 0, nullptr,
            cursor.bgra.data(), cursor.width * 4u, 0);
        cached_cursor_ver_ = cursor.shape_version;
    }
    return true;
}

bool HdrConverter::Convert(
    ID3D11Texture2D* src_tex,
    DXGI_FORMAT src_fmt,
    proto::HdrMode out_mode,
    float max_lum_nits,
    float sdr_white_nits,
    const CursorState* cursor,
    uint32_t rotation,
    bool preserve_aspect) {
    if (!src_tex || !context_ || !out_tex_) {
        return false;
    }

    if (cached_src_ != src_tex || cached_src_fmt_ != src_fmt || !cached_srv_) {
        cached_srv_.Reset();
        D3D11_TEXTURE2D_DESC sdesc{};
        src_tex->GetDesc(&sdesc);
        cached_src_w_ = sdesc.Width;
        cached_src_h_ = sdesc.Height;

        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = src_fmt;
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MipLevels = 1;
        if (FAILED(device_->CreateShaderResourceView(src_tex, &srv_desc, &cached_srv_))) {
            return false;
        }
        cached_src_ = src_tex;
        cached_src_fmt_ = src_fmt;
    }

    bool draw_cursor = false;
    if (cursor && cursor->visible && cursor->type != CursorType::None &&
        cursor->width > 0 && cursor->height > 0 && !cursor->bgra.empty()) {
        draw_cursor = UpdateCursorTexture(*cursor);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(params_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    auto* p = static_cast<ConvertParams*>(mapped.pData);
    p->dst_w = dst_width_;
    p->dst_h = dst_height_;
    p->src_w = cached_src_w_ > 0 ? cached_src_w_ : dst_width_;
    p->src_h = cached_src_h_ > 0 ? cached_src_h_ : dst_height_;
    p->src_is_fp16 = (src_fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 1u : 0u;
    p->out_mode = output_p010_ ? static_cast<uint32_t>(out_mode) : 0u;
    p->max_lum_nits = max_lum_nits;
    p->sdr_white_nits = sdr_white_nits;
    p->cursor_x = draw_cursor ? cursor->x : 0;
    p->cursor_y = draw_cursor ? cursor->y : 0;
    p->cursor_w = draw_cursor ? cursor->width : 0u;
    p->cursor_h = draw_cursor ? cursor->height : 0u;
    p->cursor_type = draw_cursor ? static_cast<uint32_t>(cursor->type) : 0u;
    p->rotation = rotation & 3u;
    p->preserve_aspect = preserve_aspect ? 1u : 0u;
    p->pad2 = 0u;
    context_->Unmap(params_cb_.Get(), 0);

    ID3D11Buffer* cb = params_cb_.Get();
    ID3D11ShaderResourceView* srvs[2] = { cached_srv_.Get(), draw_cursor ? cursor_srv_.Get() : nullptr };
    ID3D11SamplerState* samp = linear_sampler_.Get();
    ID3D11UnorderedAccessView* uavs[2] = { uav_y_.Get(), uav_uv_.Get() };

    context_->CSSetConstantBuffers(0, 1, &cb);
    context_->CSSetShaderResources(0, 2, srvs);
    context_->CSSetSamplers(0, 1, &samp);
    context_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);

    context_->CSSetShader(cs_luma_.Get(), nullptr, 0);
    context_->Dispatch((dst_width_ + 7) / 8, (dst_height_ + 7) / 8, 1);

    uint32_t cw = dst_width_ / 2;
    uint32_t ch = dst_height_ / 2;
    context_->CSSetShader(cs_chroma_.Get(), nullptr, 0);
    context_->Dispatch((cw + 7) / 8, (ch + 7) / 8, 1);

    // Unbind UAVs and SRVs so downstream Media Foundation MFT can safely consume out_tex_.
    ID3D11UnorderedAccessView* null_uavs[2] = { nullptr, nullptr };
    ID3D11ShaderResourceView* null_srvs[2] = { nullptr, nullptr };
    context_->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
    context_->CSSetShaderResources(0, 2, null_srvs);
    context_->CSSetShader(nullptr, nullptr, 0);
    return true;
}

} // namespace paddisplay::host
