#include "encoder.h"

#include <codecapi.h>
#include <mferror.h>
#include <mfobjects.h>

#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace paddisplay::host {

namespace {

constexpr GUID kMfVideoFormatAv1 = { 0x31305641, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

HRESULT SetCodecApiUInt32(ICodecAPI* api, const GUID& guid, uint32_t value) {
    VARIANT var{};
    var.vt = VT_UI4;
    var.ulVal = value;
    return api->SetValue(&guid, &var);
}

HRESULT SetCodecApiBool(ICodecAPI* api, const GUID& guid, bool value) {
    VARIANT var{};
    var.vt = VT_BOOL;
    var.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    return api->SetValue(&guid, &var);
}

void ApplyColorAttributes(IMFMediaType* mt, proto::HdrMode hdr_mode) {
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (hdr_mode == proto::HdrMode::Sdr) {
        mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    } else if (hdr_mode == proto::HdrMode::Hlg) {
        mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020);
        mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT2020_10);
        mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_HLG);
    } else {
        mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020);
        mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT2020_10);
        mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_2084);
    }
}

} // namespace

HardwareVideoEncoder::~HardwareVideoEncoder() {
    Shutdown();
}

void HardwareVideoEncoder::Shutdown() {
    if (mft_ && stream_started_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    codec_api_.Reset();
    event_gen_.Reset();
    mft_.Reset();
    dxgi_manager_.Reset();
    stream_started_ = false;
    is_async_ = false;
    uses_p010_ = false;
    pending_input_slots_ = 0;
    if (mf_started_) {
        MFShutdown();
        mf_started_ = false;
    }
}

bool HardwareVideoEncoder::Initialize(
    ID3D11Device* d3d_device,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t bitrate_mbps,
    proto::VideoCodec preferred_codec,
    proto::HdrMode requested_hdr_mode) {
    Shutdown();

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    if (FAILED(hr)) {
        return false;
    }
    mf_started_ = true;

    width_ = width & ~1u;
    height_ = height & ~1u;
    fps_ = fps > 0 ? fps : 60;
    frame_index_ = 0;
    pending_keyframe_ = true;

    hr = MFCreateDXGIDeviceManager(&reset_token_, &dxgi_manager_);
    if (FAILED(hr)) {
        return false;
    }
    hr = dxgi_manager_->ResetDevice(d3d_device, reset_token_);
    if (FAILED(hr)) {
        return false;
    }

    // 1. If HDR requested, try true 10-bit HEVC Main10 (P010) first, then native 10-bit AV1 (P010).
    if (requested_hdr_mode != proto::HdrMode::Sdr) {
        if (TryActivateCodec(MFVideoFormat_P010, MFVideoFormat_HEVC, requested_hdr_mode, width_, height_, fps_, bitrate_mbps)) {
            active_codec_ = proto::VideoCodec::Hevc_10Bit;
            active_hdr_mode_ = requested_hdr_mode;
            uses_p010_ = true;
            return true;
        }
        std::printf("[Encoder] P010 HEVC Main10 unavailable, trying P010 AV1 10-bit hardware encoder...\n");
        if (TryActivateCodec(MFVideoFormat_P010, kMfVideoFormatAv1, requested_hdr_mode, width_, height_, fps_, bitrate_mbps)) {
            active_codec_ = proto::VideoCodec::Av1_10Bit;
            active_hdr_mode_ = requested_hdr_mode;
            uses_p010_ = true;
            return true;
        }
        std::printf("[Encoder] P010 HEVC/AV1 10-bit unavailable, falling back to 8-bit NV12 SDR.\n");
    }

    // 2. SDR 8-bit HEVC
    const bool want_hevc = (preferred_codec != proto::VideoCodec::H264_8Bit);
    if (want_hevc) {
        if (TryActivateCodec(MFVideoFormat_NV12, MFVideoFormat_HEVC, proto::HdrMode::Sdr, width_, height_, fps_, bitrate_mbps)) {
            active_codec_ = proto::VideoCodec::Hevc_8Bit;
            active_hdr_mode_ = proto::HdrMode::Sdr;
            uses_p010_ = false;
            return true;
        }
    }

    // 3. Fallback H.264 8-bit
    if (TryActivateCodec(MFVideoFormat_NV12, MFVideoFormat_H264, proto::HdrMode::Sdr, width_, height_, fps_, bitrate_mbps)) {
        active_codec_ = proto::VideoCodec::H264_8Bit;
        active_hdr_mode_ = proto::HdrMode::Sdr;
        uses_p010_ = false;
        return true;
    }

    return false;
}

bool HardwareVideoEncoder::TryActivateCodec(
    const GUID& input_subtype,
    const GUID& output_subtype,
    proto::HdrMode hdr_mode,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t bitrate_mbps) {
    MFT_REGISTER_TYPE_INFO in_info{ MFMediaType_Video, input_subtype };
    MFT_REGISTER_TYPE_INFO out_info{ MFMediaType_Video, output_subtype };

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &in_info,
        &out_info,
        &activates,
        &count);
    if ((FAILED(hr) || count == 0) && input_subtype == MFVideoFormat_P010) {
        hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_ENCODER,
            MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
            nullptr,
            &out_info,
            &activates,
            &count);
    }
    if (FAILED(hr) || count == 0) {
        return false;
    }

    const bool is_10bit = (hdr_mode != proto::HdrMode::Sdr);
    const uint32_t bps = bitrate_mbps * 1000000u;

    bool activated_ok = false;
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t name_buf[256]{};
        UINT32 name_len = 0;
        activates[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name_buf, 255, &name_len);

        ComPtr<IMFTransform> mft;
        if (FAILED(activates[i]->ActivateObject(IID_PPV_ARGS(&mft)))) {
            continue;
        }

        ComPtr<IMFAttributes> attrs;
        UINT32 async_flag = 0;
        if (SUCCEEDED(mft->GetAttributes(&attrs))) {
            attrs->GetUINT32(MF_TRANSFORM_ASYNC, &async_flag);
            if (async_flag) {
                attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            }
            attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        }

        mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(dxgi_manager_.Get()));

        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(mft.As(&api))) {
            SetCodecApiBool(api.Get(), CODECAPI_AVLowLatencyMode, true);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncCommonMeanBitRate, bps);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncCommonMaxBitRate, bps);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncCommonBufferSize, bps / 4u);
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncCommonQualityVsSpeed, 33u);
            // Use a long GOP (10s) to avoid periodic 2-second IDR bitrate spikes on USB 2.0/3.x;
            // explicit IDR frames are still forced on connect, resize, and loss recovery.
            SetCodecApiUInt32(api.Get(), CODECAPI_AVEncMPVGOPSize, fps * 10u);
        }

        ComPtr<IMFMediaType> out_type;
        MFCreateMediaType(&out_type);
        out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out_type->SetGUID(MF_MT_SUBTYPE, output_subtype);
        out_type->SetUINT32(MF_MT_AVG_BITRATE, bps);
        out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(out_type.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(out_type.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(out_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (is_10bit && output_subtype == MFVideoFormat_HEVC) {
            out_type->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_10);
        }
        ApplyColorAttributes(out_type.Get(), hdr_mode);

        hr = mft->SetOutputType(0, out_type.Get(), 0);
        if (FAILED(hr) && output_subtype == kMfVideoFormatAv1) {
            ComPtr<IMFMediaType> out_type_plain;
            MFCreateMediaType(&out_type_plain);
            out_type_plain->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            out_type_plain->SetGUID(MF_MT_SUBTYPE, output_subtype);
            out_type_plain->SetUINT32(MF_MT_AVG_BITRATE, bps);
            out_type_plain->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(out_type_plain.Get(), MF_MT_FRAME_SIZE, width, height);
            MFSetAttributeRatio(out_type_plain.Get(), MF_MT_FRAME_RATE, fps, 1);
            MFSetAttributeRatio(out_type_plain.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            hr = mft->SetOutputType(0, out_type_plain.Get(), 0);
        }
        if (FAILED(hr)) {
            std::printf("[Encoder] SetOutputType failed on %ls (hr=0x%08lX)\n", name_buf, hr);
            continue;
        }

        ComPtr<IMFMediaType> in_type;
        MFCreateMediaType(&in_type);
        in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in_type->SetGUID(MF_MT_SUBTYPE, input_subtype);
        in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(in_type.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(in_type.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(in_type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        ApplyColorAttributes(in_type.Get(), hdr_mode);

        hr = mft->SetInputType(0, in_type.Get(), 0);
        if (FAILED(hr)) {
            std::printf("[Encoder] SetInputType failed on %ls (hr=0x%08lX)\n", name_buf, hr);
            continue;
        }

        ComPtr<IMFMediaEventGenerator> evg;
        if (async_flag && FAILED(mft.As(&evg))) {
            continue;
        }

        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

        mft_ = std::move(mft);
        event_gen_ = std::move(evg);
        codec_api_ = std::move(api);
        is_async_ = (async_flag != 0);
        encoder_name_ = name_buf;
        stream_started_ = true;
        activated_ok = true;

        std::printf("[Encoder] Activated: %ls | %s | async=%d | %ux%u @ %ufps | %u Mbps CBR\n",
            encoder_name_.c_str(), is_10bit ? "P010-10bit" : "NV12-8bit",
            is_async_ ? 1 : 0, width, height, fps, bitrate_mbps);
        break;
    }

    for (UINT32 i = 0; i < count; ++i) {
        activates[i]->Release();
    }
    CoTaskMemFree(activates);
    return activated_ok;
}

void HardwareVideoEncoder::ForceKeyFrame() {
    pending_keyframe_ = true;
}

bool HardwareVideoEncoder::EncodeFrame(
    ID3D11Texture2D* yuv_tex,
    uint64_t timestamp_us,
    std::vector<EncodedPacket>& out_packets) {
    out_packets.clear();
    if (!mft_ || !yuv_tex) {
        return false;
    }

    if (pending_keyframe_ && codec_api_) {
        SetCodecApiUInt32(codec_api_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1u);
        pending_keyframe_ = false;
    }

    ComPtr<IMFMediaBuffer> buf;
    HRESULT hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), yuv_tex, 0, FALSE, &buf);
    if (FAILED(hr)) {
        return false;
    }

    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buf.As(&buf2d))) {
        DWORD max_len = 0;
        if (SUCCEEDED(buf2d->GetContiguousLength(&max_len))) {
            buf->SetCurrentLength(max_len);
        }
    }

    ComPtr<IMFSample> sample;
    hr = MFCreateSample(&sample);
    if (FAILED(hr)) {
        return false;
    }
    sample->AddBuffer(buf.Get());
    const LONGLONG dur_100ns = 10000000LL / static_cast<LONGLONG>(fps_);
    sample->SetSampleTime(static_cast<LONGLONG>(frame_index_) * dur_100ns);
    sample->SetSampleDuration(dur_100ns);
    ++frame_index_;

    if (is_async_ && event_gen_) {
        while (pending_input_slots_ == 0) {
            ComPtr<IMFMediaEvent> ev;
            hr = event_gen_->GetEvent(0, &ev);
            if (FAILED(hr)) {
                return false;
            }
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                ++pending_input_slots_;
            } else if (met == METransformHaveOutput) {
                DrainOutputSample(out_packets);
            } else if (met == MEError) {
                return false;
            }
        }

        hr = mft_->ProcessInput(0, sample.Get(), 0);
        if (FAILED(hr)) {
            return false;
        }
        --pending_input_slots_;

        for (int tries = 0; tries < 4; ++tries) {
            ComPtr<IMFMediaEvent> ev;
            hr = event_gen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (hr == MF_E_NO_EVENTS_AVAILABLE || FAILED(hr)) {
                break;
            }
            MediaEventType met = MEUnknown;
            ev->GetType(&met);
            if (met == METransformNeedInput) {
                ++pending_input_slots_;
            } else if (met == METransformHaveOutput) {
                DrainOutputSample(out_packets);
            }
        }
        for (auto& pkt : out_packets) {
            pkt.timestamp_us = timestamp_us;
        }
        return true;
    }

    hr = mft_->ProcessInput(0, sample.Get(), 0);
    if (FAILED(hr)) {
        return false;
    }
    while (DrainOutputSample(out_packets)) {
    }
    for (auto& pkt : out_packets) {
        pkt.timestamp_us = timestamp_us;
    }
    return true;
}

bool HardwareVideoEncoder::DrainOutputSample(std::vector<EncodedPacket>& out_packets) {
    MFT_OUTPUT_STREAM_INFO info{};
    if (FAILED(mft_->GetOutputStreamInfo(0, &info))) {
        return false;
    }

    const bool mft_provides_sample = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
    ComPtr<IMFSample> out_sample;
    MFT_OUTPUT_DATA_BUFFER out_buf{};
    if (!mft_provides_sample) {
        if (FAILED(MFCreateSample(&out_sample))) {
            return false;
        }
        ComPtr<IMFMediaBuffer> mem_buf;
        const DWORD size = info.cbSize > 0 ? info.cbSize : (width_ * height_);
        if (FAILED(MFCreateMemoryBuffer(size, &mem_buf))) {
            return false;
        }
        out_sample->AddBuffer(mem_buf.Get());
        out_buf.pSample = out_sample.Get();
    }

    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &out_buf, &status);
    if (out_buf.pEvents) {
        out_buf.pEvents->Release();
    }
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || hr == MF_E_TRANSFORM_STREAM_CHANGE || FAILED(hr) || !out_buf.pSample) {
        return false;
    }

    ComPtr<IMFSample> got_sample;
    if (mft_provides_sample) {
        got_sample.Attach(out_buf.pSample);
    } else {
        got_sample = out_buf.pSample;
    }

    ComPtr<IMFMediaBuffer> contig;
    if (FAILED(got_sample->ConvertToContiguousBuffer(&contig))) {
        return false;
    }

    BYTE* ptr = nullptr;
    DWORD cur_len = 0;
    if (FAILED(contig->Lock(&ptr, nullptr, &cur_len))) {
        return false;
    }

    EncodedPacket pkt;
    pkt.data.assign(ptr, ptr + cur_len);
    UINT32 clean_point = 0;
    got_sample->GetUINT32(MFSampleExtension_CleanPoint, &clean_point);
    pkt.is_keyframe = (clean_point != 0);
    contig->Unlock();

    out_packets.push_back(std::move(pkt));
    return true;
}

} // namespace paddisplay::host
