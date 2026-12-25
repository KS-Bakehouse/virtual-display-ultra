#pragma once

#include "wire_protocol.h"

#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace paddisplay::host {

struct EncodedPacket {
    std::vector<uint8_t> data;
    bool is_keyframe = false;
    uint64_t timestamp_us = 0;
};

class HardwareVideoEncoder {
public:
    HardwareVideoEncoder() = default;
    ~HardwareVideoEncoder();

    HardwareVideoEncoder(const HardwareVideoEncoder&) = delete;
    HardwareVideoEncoder& operator=(const HardwareVideoEncoder&) = delete;

    bool Initialize(
        ID3D11Device* d3d_device,
        uint32_t width,
        uint32_t height,
        uint32_t fps,
        uint32_t bitrate_mbps,
        proto::VideoCodec preferred_codec,
        proto::HdrMode requested_hdr_mode);

    void Shutdown();

    bool EncodeFrame(
        ID3D11Texture2D* yuv_tex,
        uint64_t timestamp_us,
        std::vector<EncodedPacket>& out_packets);

    void ForceKeyFrame();

    proto::VideoCodec ActiveCodec() const { return active_codec_; }
    proto::HdrMode ActiveHdrMode() const { return active_hdr_mode_; }
    bool UsesP010() const { return uses_p010_; }
    const std::wstring& EncoderName() const { return encoder_name_; }

private:
    bool TryActivateCodec(
        const GUID& input_subtype,
        const GUID& output_subtype,
        proto::HdrMode hdr_mode,
        uint32_t width,
        uint32_t height,
        uint32_t fps,
        uint32_t bitrate_mbps);
    bool DrainOutputSample(std::vector<EncodedPacket>& out_packets);

    bool mf_started_ = false;
    bool is_async_ = false;
    bool stream_started_ = false;
    bool pending_keyframe_ = true;
    bool uses_p010_ = false;
    uint32_t pending_input_slots_ = 0;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t fps_ = 120;
    uint64_t frame_index_ = 0;
    UINT reset_token_ = 0;

    proto::VideoCodec active_codec_ = proto::VideoCodec::Hevc_8Bit;
    proto::HdrMode active_hdr_mode_ = proto::HdrMode::Sdr;
    std::wstring encoder_name_;

    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> dxgi_manager_;
    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    Microsoft::WRL::ComPtr<IMFMediaEventGenerator> event_gen_;
    Microsoft::WRL::ComPtr<ICodecAPI> codec_api_;
};

} // namespace paddisplay::host
