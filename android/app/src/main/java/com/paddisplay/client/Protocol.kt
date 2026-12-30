package com.paddisplay.client

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets

/**
 * Exact Little-Endian mirror of shared/protocol/wire_protocol.h (v1).
 */
object Protocol {
    const val MAGIC: Int = 0x50445350
    const val VERSION: Byte = 1

    const val DEFAULT_CONTROL_PORT = 27190
    const val DEFAULT_VIDEO_PORT = 27191
    const val DEFAULT_AUDIO_PORT = 27192

    const val MSG_HEARTBEAT: Byte = 0x05
    const val MSG_STYLUS_BATCH: Byte = 0x30
    const val MSG_SESSION_CONFIG: Byte = 0x03
    const val MSG_VIDEO_FRAME: Byte = 0x10
    const val MSG_TELEMETRY_STATS: Byte = 0x06
    const val MSG_FEATURE_TOGGLE: Byte = 0x04
    const val MSG_HELLO_CLIENT: Byte = 0x01
    const val MSG_TOUCH_FRAME: Byte = 0x31
    const val MSG_HELLO_HOST: Byte = 0x02

    const val STYLUS_BTN_BARREL1 = 1 shl 0
    const val STYLUS_BTN_BARREL2 = 1 shl 1
    const val STYLUS_BTN_INVERTED_ERASER = 1 shl 2

    const val STYLUS_TOOL_STYLUS: Byte = 1
    const val STYLUS_TOOL_ERASER: Byte = 2

    const val STYLUS_ACTION_HOVER_ENTER: Byte = 0
    const val STYLUS_ACTION_HOVER_MOVE: Byte = 1
    const val STYLUS_ACTION_HOVER_EXIT: Byte = 2
    const val STYLUS_ACTION_DOWN: Byte = 3
    const val STYLUS_ACTION_MOVE: Byte = 4
    const val STYLUS_ACTION_UP: Byte = 5
    const val STYLUS_ACTION_CANCEL: Byte = 6

    const val TOUCH_ACTION_DOWN: Byte = 0
    const val TOUCH_ACTION_MOVE: Byte = 1
    const val TOUCH_ACTION_UP: Byte = 2
    const val TOUCH_ACTION_CANCEL: Byte = 3

    const val CODEC_H264_8BIT = 0
    const val CODEC_HEVC_8BIT = 1
    const val CODEC_HEVC_10BIT = 2
    const val CODEC_AV1_8BIT = 3
    const val CODEC_AV1_10BIT = 4

    const val HDR_MODE_SDR = 0
    const val HDR_MODE_HDR10_PQ = 1
    const val HDR_MODE_HLG = 2
    const val HDR_MODE_HDR10_PLUS = 3

    const val LAYOUT_FULL_BLEED: Byte = 0
    const val LAYOUT_NOTCH_SAFE: Byte = 1
    const val LAYOUT_PORTRAIT: Byte = 2

    const val AUDIO_OFF: Byte = 0
    const val AUDIO_TABLET_ONLY: Byte = 1
    const val AUDIO_MIRROR: Byte = 2

    const val AUDIO_FMT_OPUS: Byte = 0
    const val AUDIO_FMT_PCM24: Byte = 1

    const val INPUT_OFF: Byte = 0
    const val INPUT_STYLUS_ONLY: Byte = 1
    const val INPUT_TOUCH_ONLY: Byte = 2
    const val INPUT_STYLUS_AND_TOUCH: Byte = 3

    const val TOGGLE_GAME_GUARD: Byte = 5
    const val TOGGLE_AUDIO_MODE: Byte = 1
    const val TOGGLE_INPUT_MODE: Byte = 0
    const val TOGGLE_AUDIO_FORMAT: Byte = 2
    const val TOGGLE_DISPLAY_LAYOUT: Byte = 3
    const val TOGGLE_HDR_LUMINANCE: Byte = 4
    const val TOGGLE_REQUEST_IDR: Byte = 6
    const val TOGGLE_REFRESH_RATE: Byte = 7

    const val CODEC_MASK_H264 = 1 shl 0
    const val CODEC_MASK_HEVC8 = 1 shl 1
    const val CODEC_MASK_HEVC10 = 1 shl 2
    const val CODEC_MASK_AV1_8 = 1 shl 3
    const val CODEC_MASK_AV1_10 = 1 shl 4

    const val HDR_MASK_HDR10 = 1 shl 0
    const val HDR_MASK_HLG = 1 shl 1
    const val HDR_MASK_HDR10_PLUS = 1 shl 2
    const val HDR_MASK_DOLBY_VISION = 1 shl 3

    const val VIDEO_FLAG_IDR = 1 shl 0

    const val PACKET_HEADER_SIZE = 16
    const val HELLO_CLIENT_SIZE = 66
    const val HELLO_HOST_SIZE = 72
    const val HDR_LUMINANCE_SIZE = 12
    const val SESSION_CONFIG_SIZE = 28
    const val FEATURE_TOGGLE_SIZE = 16
    const val VIDEO_FRAME_HEADER_SIZE = 48
    const val STYLUS_BATCH_HEADER_SIZE = 8
    const val STYLUS_SAMPLE_SIZE = 24
    const val TOUCH_FRAME_HEADER_SIZE = 8
    const val TOUCH_CONTACT_SIZE = 16

    data class PacketHeader(
        val magic: Int,
        val version: Byte,
        val msgType: Byte,
        val flags: Short,
        val payloadSize: Int,
        val timestampUs: Int,
    )

    data class HelloHost(
        val encoderCapsMask: Int,
        val hostCapsMask: Int,
        val maxBitrateMbps: Int,
        val vddBackend: Int,
        val gpuName: String,
    )

    data class HdrLuminanceConfig(
        val hdrMode: Int = HDR_MODE_SDR,
        val maxLuminanceNits: Int = 1000,
        val maxFallNits: Int = 600,
        val minLuminanceX10000: Int = 5,
        val sdrWhiteNits: Int = 200,
        val headroomX100: Int = 0,
    )

    data class SessionConfig(
        val width: Int,
        val height: Int,
        val refreshHz: Int,
        val bitrateMbps: Int,
        val codec: Int,
        val layoutMode: Int,
        val audioMode: Int,
        val audioFormat: Int,
        val inputMode: Int,
        val gameGuardEnabled: Boolean,
        val portraitRotation: Int,
        val hdr: HdrLuminanceConfig,
    )

    data class FeatureToggle(
        val target: Byte,
        val valueU8: Int,
        val valueU16: Int,
        val hdr: HdrLuminanceConfig,
    )

    data class VideoFrameHeader(
        val frameId: Long,
        val width: Int,
        val height: Int,
        val codec: Int,
        val hdrMode: Int,
        val frameFlags: Int,
        val captureToEncodeUs: Long,
        val bitstreamSize: Int,
        val hdr10PlusMetaSize: Int,
    )

    data class StylusSampleData(
        val deltaUs: Int,
        val normX: Float,
        val normY: Float,
        val pressure16: Int,
        val tiltXDeg: Int,
        val tiltYDeg: Int,
        val buttons: Int,
        val toolType: Byte,
        val action: Byte,
    )

    data class TouchContactData(
        val pointerId: Int,
        val action: Byte,
        val normX: Float,
        val normY: Float,
        val pressure16: Int,
        val majorPx: Int,
    )

    fun nowUs32(): Int = ((System.nanoTime() / 1000L) and 0xFFFFFFFFL).toInt()

    fun encodeHeader(msgType: Byte, flags: Short, payloadSize: Int, timestampUs: Int): ByteArray {
        val buf = ByteBuffer.allocate(PACKET_HEADER_SIZE).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(MAGIC)
        buf.put(VERSION)
        buf.put(msgType)
        buf.putShort(flags)
        buf.putInt(payloadSize)
        buf.putInt(timestampUs)
        return buf.array()
    }

    fun decodeHeader(bytes: ByteArray): PacketHeader? {
        if (bytes.size != PACKET_HEADER_SIZE) return null
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val magic = buf.int
        val ver = buf.get()
        if (magic != MAGIC || ver != VERSION) return null
        return PacketHeader(
            magic = magic,
            version = ver,
            msgType = buf.get(),
            flags = buf.short,
            payloadSize = buf.int,
            timestampUs = buf.int,
        )
    }

    fun encodeHelloClient(
        panelWidth: Int,
        panelHeight: Int,
        notchSafeTop: Int,
        notchSafeBottom: Int,
        notchSafeLeft: Int,
        notchSafeRight: Int,
        dpiX: Int,
        dpiY: Int,
        maxRefreshHz: Int,
        supportedCodecsMask: Int,
        supportedHdrMask: Int,
        panelPeakNits: Int,
        panelMaxFallNits: Int,
        panelMinNitsX10000: Int,
        usbLinkSpeedMbps: Int,
        clientCapsMask: Int,
        androidSdkInt: Int,
        modelName: String,
    ): ByteArray {
        val buf = ByteBuffer.allocate(HELLO_CLIENT_SIZE).order(ByteOrder.LITTLE_ENDIAN)
        buf.putShort(panelWidth.toShort())
        buf.putShort(panelHeight.toShort())
        buf.putShort(notchSafeTop.toShort())
        buf.putShort(notchSafeBottom.toShort())
        buf.putShort(notchSafeLeft.toShort())
        buf.putShort(notchSafeRight.toShort())
        buf.putShort(dpiX.toShort())
        buf.putShort(dpiY.toShort())
        buf.putShort(maxRefreshHz.toShort())
        buf.putShort(supportedCodecsMask.toShort())
        buf.putShort(supportedHdrMask.toShort())
        buf.putShort(panelPeakNits.toShort())
        buf.putShort(panelMaxFallNits.toShort())
        buf.putShort(panelMinNitsX10000.toShort())
        buf.putShort(usbLinkSpeedMbps.toShort())
        buf.putShort(clientCapsMask.toShort())
        buf.put(androidSdkInt.toByte())
        buf.put(0) // reserved
        val modelBytes = modelName.toByteArray(StandardCharsets.US_ASCII)
        val fixed = ByteArray(32)
        modelBytes.copyInto(fixed, endIndex = minOf(modelBytes.size, 31))
        buf.put(fixed)
        return buf.array()
    }

    fun decodeHelloHost(bytes: ByteArray): HelloHost? {
        if (bytes.size != HELLO_HOST_SIZE) return null
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val encCaps = buf.short.toInt() and 0xFFFF
        val hostCaps = buf.short.toInt() and 0xFFFF
        val maxBitrate = buf.short.toInt() and 0xFFFF
        val vdd = buf.get().toInt() and 0xFF
        buf.get() // reserved
        val gpuBytes = ByteArray(64)
        buf.get(gpuBytes)
        val zeroIdx = gpuBytes.indexOf(0).let { if (it < 0) gpuBytes.size else it }
        return HelloHost(encCaps, hostCaps, maxBitrate, vdd, String(gpuBytes, 0, zeroIdx, StandardCharsets.US_ASCII))
    }

    private fun writeHdr(buf: ByteBuffer, hdr: HdrLuminanceConfig) {
        buf.put(hdr.hdrMode.toByte())
        buf.put(0) // reserved
        buf.putShort(hdr.maxLuminanceNits.toShort())
        buf.putShort(hdr.maxFallNits.toShort())
        buf.putShort(hdr.minLuminanceX10000.toShort())
        buf.putShort(hdr.sdrWhiteNits.toShort())
        buf.putShort(hdr.headroomX100.toShort())
    }

    private fun readHdr(buf: ByteBuffer): HdrLuminanceConfig {
        val mode = buf.get().toInt() and 0xFF
        buf.get() // reserved
        val maxLum = buf.short.toInt() and 0xFFFF
        val maxFall = buf.short.toInt() and 0xFFFF
        val minLum = buf.short.toInt() and 0xFFFF
        val sdrWhite = buf.short.toInt() and 0xFFFF
        val headroom = buf.short.toInt() and 0xFFFF
        return HdrLuminanceConfig(mode, maxLum, maxFall, minLum, sdrWhite, headroom)
    }

    fun decodeSessionConfig(bytes: ByteArray): SessionConfig? {
        if (bytes.size != SESSION_CONFIG_SIZE) return null
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val width = buf.short.toInt() and 0xFFFF
        val height = buf.short.toInt() and 0xFFFF
        val refreshHz = buf.short.toInt() and 0xFFFF
        val bitrateMbps = buf.short.toInt() and 0xFFFF
        val codec = buf.get().toInt() and 0xFF
        val layoutMode = buf.get().toInt() and 0xFF
        val audioMode = buf.get().toInt() and 0xFF
        val audioFormat = buf.get().toInt() and 0xFF
        val inputMode = buf.get().toInt() and 0xFF
        val gameGuard = buf.get().toInt() != 0
        val portraitRot = buf.get().toInt() and 0xFF
        buf.get() // reserved
        val hdr = readHdr(buf)
        return SessionConfig(
            width, height, refreshHz, bitrateMbps, codec,
            layoutMode, audioMode, audioFormat, inputMode,
            gameGuard, portraitRot, hdr,
        )
    }

    fun encodeFeatureToggle(
        target: Byte,
        valueU8: Byte = 0,
        valueU16: Int = 0,
        hdr: HdrLuminanceConfig = HdrLuminanceConfig(),
    ): ByteArray {
        val buf = ByteBuffer.allocate(FEATURE_TOGGLE_SIZE).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(target)
        buf.put(valueU8)
        buf.putShort(valueU16.toShort())
        writeHdr(buf, hdr)
        return buf.array()
    }

    fun decodeFeatureToggle(bytes: ByteArray): FeatureToggle? {
        if (bytes.size != FEATURE_TOGGLE_SIZE) return null
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val target = buf.get()
        val u8 = buf.get().toInt() and 0xFF
        val u16 = buf.short.toInt() and 0xFFFF
        val hdr = readHdr(buf)
        return FeatureToggle(target, u8, u16, hdr)
    }

    fun decodeVideoFrameHeader(bytes: ByteArray): VideoFrameHeader? {
        if (bytes.size < VIDEO_FRAME_HEADER_SIZE) return null
        val buf = ByteBuffer.wrap(bytes, 0, VIDEO_FRAME_HEADER_SIZE).order(ByteOrder.LITTLE_ENDIAN)
        val frameId = buf.int.toLong() and 0xFFFFFFFFL
        val w = buf.short.toInt() and 0xFFFF
        val h = buf.short.toInt() and 0xFFFF
        val codec = buf.get().toInt() and 0xFF
        val hdrMode = buf.get().toInt() and 0xFF
        val flags = buf.get().toInt() and 0xFF
        buf.get() // reserved
        val capToEnc = buf.int.toLong() and 0xFFFFFFFFL
        val bsSize = buf.int
        val metaSize = buf.short.toInt() and 0xFFFF
        return VideoFrameHeader(frameId, w, h, codec, hdrMode, flags, capToEnc, bsSize, metaSize)
    }

    fun encodeStylusBatch(batchSeq: Int, samples: List<StylusSampleData>): ByteArray {
        val count = minOf(samples.size, 64)
        val buf = ByteBuffer.allocate(STYLUS_BATCH_HEADER_SIZE + count * STYLUS_SAMPLE_SIZE)
            .order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(batchSeq)
        buf.putShort(count.toShort())
        buf.putShort(0) // reserved
        for (i in 0 until count) {
            val s = samples[i]
            buf.putInt(s.deltaUs)
            buf.putFloat(s.normX)
            buf.putFloat(s.normY)
            buf.putShort(s.pressure16.coerceIn(0, 65535).toShort())
            buf.putShort(s.tiltXDeg.coerceIn(-90, 90).toShort())
            buf.putShort(s.tiltYDeg.coerceIn(-90, 90).toShort())
            buf.putShort(s.buttons.toShort())
            buf.put(s.toolType)
            buf.put(s.action)
            buf.putShort(0) // reserved
        }
        return buf.array()
    }

    fun encodeTouchFrame(seq: Int, contacts: List<TouchContactData>): ByteArray {
        val count = minOf(contacts.size, 10)
        val buf = ByteBuffer.allocate(TOUCH_FRAME_HEADER_SIZE + count * TOUCH_CONTACT_SIZE)
            .order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(seq)
        buf.put(count.toByte())
        buf.put(0) // reserved[0]
        buf.put(0) // reserved[1]
        buf.put(0) // reserved[2]
        for (i in 0 until count) {
            val c = contacts[i]
            buf.putShort(c.pointerId.coerceIn(0, 65535).toShort())
            buf.put(c.action)
            buf.put(0) // reserved
            buf.putFloat(c.normX)
            buf.putFloat(c.normY)
            buf.putShort(c.pressure16.coerceIn(0, 65535).toShort())
            buf.putShort(c.majorPx.coerceIn(0, 65535).toShort())
        }
        return buf.array()
    }
}
