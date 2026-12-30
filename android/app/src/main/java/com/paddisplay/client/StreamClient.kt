package com.paddisplay.client

import android.media.MediaCodec
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.view.Display
import android.view.Surface
import java.io.DataInputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread
import kotlin.math.roundToInt

class StreamClient(
    private val surfaceProvider: () -> Surface?,
    private val capsProvider: () -> ClientCaps,
    private val onStatus: (msg: String, connected: Boolean) -> Unit,
    private val onStats: (fps: Double, mbps: Double, codecLabel: String, resLabel: String, hdrLabel: String) -> Unit,
    private val onRemoteToggle: (Protocol.FeatureToggle) -> Unit,
    private val onActiveStreamFormat: (hdrMode: Int, peakNits: Int, maxFallNits: Int, sdrWhiteNits: Int) -> Unit,
    private val onSessionConfig: (Protocol.SessionConfig) -> Unit = {},
) {
    data class ClientCaps(
        val width: Int,
        val height: Int,
        val safeTop: Int,
        val safeBottom: Int,
        val safeLeft: Int,
        val safeRight: Int,
        val dpiX: Int,
        val dpiY: Int,
        val maxRefreshHz: Int,
        val hdrMask: Int,
        val peakNits: Int,
        val maxFallNits: Int,
    )

    private val running = AtomicBoolean(false)
    @Volatile private var ctrlSocket: Socket? = null
    @Volatile private var vidSocket: Socket? = null
    @Volatile private var ctrlOut: OutputStream? = null
    @Volatile private var decoder: MediaCodec? = null
    private val decoderLock = Any()
    private val sendLock = Any()
    private val ctrlSendQueue = ArrayBlockingQueue<Pair<Byte, ByteArray>>(64)
    @Volatile private var lastAutoIdrMs = 0L

    @Volatile private var activeCodec = -1
    @Volatile private var activeWidth = 0
    @Volatile private var activeHeight = 0
    @Volatile private var activeHz = 120
    @Volatile private var activeHdrMode = Protocol.HDR_MODE_SDR
    @Volatile private var activePeakNits = 1000
    @Volatile private var activeMaxFallNits = 600
    @Volatile private var activeSdrWhiteNits = 200

    fun isRunning(): Boolean = running.get()

    fun start() {
        if (!running.compareAndSet(false, true)) return
        thread(name = "PadDisplay-Session-f427") {
            runSession()
        }
    }

    fun stop() {
        running.set(false)
        ctrlSendQueue.clear()
        closeQuietly(ctrlSocket)
        closeQuietly(vidSocket)
        ctrlSocket = null
        vidSocket = null
        ctrlOut = null
        releaseDecoder()
        onActiveStreamFormat(Protocol.HDR_MODE_SDR, activePeakNits, activeMaxFallNits, activeSdrWhiteNits)
        onStatus("已断开", false)
    }

    fun requestIdr() = sendToggle(Protocol.TOGGLE_REQUEST_IDR, 1)

    private fun requestIdrThrottled() {
        val now = System.currentTimeMillis()
        if (now - lastAutoIdrMs >= 510L) {
            lastAutoIdrMs = now
            requestIdr()
        }
    }

    fun sendToggleLayout(layoutMode: Byte) = sendToggle(Protocol.TOGGLE_DISPLAY_LAYOUT, layoutMode)

    fun sendRefreshRate(hz: Int) = sendToggle(Protocol.TOGGLE_REFRESH_RATE, 0, hz)

    fun sendHdrLuminance(hdrMode: Int, peakNits: Int, maxFallNits: Int, sdrWhiteNits: Int) {
        val hdr = Protocol.HdrLuminanceConfig(
            hdrMode = hdrMode,
            maxLuminanceNits = peakNits,
            maxFallNits = maxFallNits,
            minLuminanceX10000 = 5,
            sdrWhiteNits = sdrWhiteNits,
            headroomX100 = 0,
        )
        sendToggle(Protocol.TOGGLE_HDR_LUMINANCE, hdrMode.toByte(), 0, hdr)
    }

    fun sendAudioMode(mode: Byte) = sendToggle(Protocol.TOGGLE_AUDIO_MODE, mode)

    fun sendAudioFormat(fmt: Byte) = sendToggle(Protocol.TOGGLE_AUDIO_FORMAT, fmt)

    fun sendInputMode(mode: Byte) = sendToggle(Protocol.TOGGLE_INPUT_MODE, mode)

    fun sendGameGuard(enabled: Boolean) = sendToggle(Protocol.TOGGLE_GAME_GUARD, if (enabled) 1 else 0)

    fun sendTouchFrame(payload: ByteArray) = enqueueInput(Protocol.MSG_TOUCH_FRAME, payload)

    fun sendStylusBatch(payload: ByteArray) = enqueueInput(Protocol.MSG_STYLUS_BATCH, payload)

    private fun enqueueInput(msgType: Byte, payload: ByteArray) {
        if (!running.get()) return
        val item = msgType to payload
        if (!ctrlSendQueue.offer(item)) {
            ctrlSendQueue.poll()
            ctrlSendQueue.offer(item)
        }
    }

    private fun sendToggle(
        target: Byte,
        valueU8: Byte = 0,
        valueU16: Int = 0,
        hdr: Protocol.HdrLuminanceConfig = Protocol.HdrLuminanceConfig(),
    ) {
        if (!running.get()) return
        thread(name = "PadDisplay-Toggle") {
            val payload = Protocol.encodeFeatureToggle(target, valueU8, valueU16, hdr)
            sendControl(Protocol.MSG_FEATURE_TOGGLE, payload)
        }
    }

    private fun sendControl(msgType: Byte, payload: ByteArray) {
        val out = ctrlOut ?: return
        val hdr = Protocol.encodeHeader(msgType, 0, payload.size, Protocol.nowUs32())
        synchronized(sendLock) {
            try {
                out.write(hdr)
                if (payload.isNotEmpty()) out.write(payload)
                out.flush()
            } catch (_: Exception) {
            }
        }
    }

    private fun detectCodecMask(): Int {
        var mask = Protocol.CODEC_MASK_H264
        val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
        for (info in list.codecInfos) {
            if (info.isEncoder) continue
            for (t in info.supportedTypes) {
                if (t.equals("video/hevc", ignoreCase = true)) {
                    mask = mask or Protocol.CODEC_MASK_HEVC8 or Protocol.CODEC_MASK_HEVC10
                } else if (t.equals("video/av01", ignoreCase = true)) {
                    mask = mask or Protocol.CODEC_MASK_AV1_8 or Protocol.CODEC_MASK_AV1_10
                }
            }
        }
        return mask
    }

    private fun buildCta861StaticInfo(peakNits: Int, maxFallNits: Int): ByteBuffer {
        // CTA-861.3 Static Metadata Descriptor Type 1 (25 bytes, Little-Endian)
        val buf = ByteBuffer.allocate(25).order(ByteOrder.LITTLE_ENDIAN)
        buf.put(0x00) // Type 1
        // BT.2020 primaries (CIE 1931 * 50000)
        buf.putShort(35400.toShort()) // R.x (0.708)
        buf.putShort(14600.toShort()) // R.y (0.292)
        buf.putShort(8500.toShort())  // G.x (0.170)
        buf.putShort(39850.toShort()) // G.y (0.797)
        buf.putShort(6550.toShort())  // B.x (0.131)
        buf.putShort(2300.toShort())  // B.y (0.046)
        buf.putShort(15635.toShort()) // W.x (0.3127 D65)
        buf.putShort(16450.toShort()) // W.y (0.3290 D65)
        buf.putShort(peakNits.coerceIn(100, 10000).toShort())
        buf.putShort(5.toShort())     // minDisplayMasteringLuminance = 0.0005 nit
        buf.putShort(peakNits.coerceIn(100, 10000).toShort())
        buf.putShort(maxFallNits.coerceIn(50, 10000).toShort())
        buf.flip()
        return buf
    }

    private fun configureDecoderLocked(
        codec: Int,
        width: Int,
        height: Int,
        hz: Int,
        hdrMode: Int,
        peakNits: Int,
        maxFallNits: Int,
        sdrWhiteNits: Int,
    ): MediaCodec {
        releaseDecoderLocked()
        val surface = surfaceProvider() ?: error("Surface unavailable")
        val mime = when (codec) {
            Protocol.CODEC_H264_8BIT -> "video/avc"
            Protocol.CODEC_AV1_8BIT, Protocol.CODEC_AV1_10BIT -> "video/av01"
            else -> "video/hevc"
        }

        fun buildFormat(useLowLatency: Boolean, useOperatingRate: Boolean): MediaFormat {
            return MediaFormat.createVideoFormat(mime, width, height).apply {
                if (useLowLatency) {
                    setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    setInteger(MediaFormat.KEY_PRIORITY, 0)
                }
                if (useOperatingRate) {
                    setInteger(MediaFormat.KEY_OPERATING_RATE, hz)
                }
                setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
                when (hdrMode) {
                    Protocol.HDR_MODE_HDR10_PQ, Protocol.HDR_MODE_HDR10_PLUS -> {
                        setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT2020)
                        setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_ST2084)
                        setByteBuffer(MediaFormat.KEY_HDR_STATIC_INFO, buildCta861StaticInfo(peakNits, maxFallNits))
                    }
                    Protocol.HDR_MODE_HLG -> {
                        setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT2020)
                        setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_HLG)
                        setByteBuffer(MediaFormat.KEY_HDR_STATIC_INFO, buildCta861StaticInfo(peakNits, maxFallNits))
                    }
                    else -> {
                        setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT709)
                        setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO)
                    }
                }
            }
        }

        // 3-tier universal decoder fallback for Qualcomm / MediaTek / Exynos / Kirin / Tensor SoCs:
        // Tier 1: explicit .low_latency HW decoder + low-latency + operating-rate
        // Tier 2: default platform decoder + low-latency + operating-rate
        // Tier 3: default platform decoder with basic safe format (no low-latency/operating-rate hints)
        val attempts: List<() -> MediaCodec> = listOf(
            {
                val c = createPreferredDecoder(mime)
                c.configure(buildFormat(useLowLatency = true, useOperatingRate = true), surface, null, 0)
                c.start()
                c
            },
            {
                val c = MediaCodec.createDecoderByType(mime)
                c.configure(buildFormat(useLowLatency = true, useOperatingRate = true), surface, null, 0)
                c.start()
                c
            },
            {
                val c = MediaCodec.createDecoderByType(mime)
                c.configure(buildFormat(useLowLatency = false, useOperatingRate = false), surface, null, 0)
                c.start()
                c
            },
        )

        var mc: MediaCodec? = null
        var lastErr: Exception? = null
        for (attempt in attempts) {
            try {
                mc = attempt()
                break
            } catch (e: Exception) {
                lastErr = e
            }
        }
        val activeMc = mc ?: throw (lastErr ?: IllegalStateException("Unable to configure decoder for $mime"))
        decoder = activeMc
        activeCodec = codec
        activeWidth = width
        activeHeight = height
        activeHz = hz
        activeHdrMode = hdrMode
        activePeakNits = peakNits
        activeMaxFallNits = maxFallNits
        activeSdrWhiteNits = sdrWhiteNits
        onActiveStreamFormat(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
        return activeMc
    }

    private fun codecLabelOf(codec: Int): String = when (codec) {
        Protocol.CODEC_H264_8BIT -> "H.264"
        Protocol.CODEC_HEVC_10BIT -> "HEVC10"
        Protocol.CODEC_AV1_8BIT -> "AV1"
        Protocol.CODEC_AV1_10BIT -> "AV1-10"
        else -> "HEVC"
    }

    private fun hdrLabelOf(mode: Int): String = when (mode) {
        Protocol.HDR_MODE_HDR10_PQ -> "HDR10 10-bit"
        Protocol.HDR_MODE_HLG -> "HLG 10-bit"
        Protocol.HDR_MODE_HDR10_PLUS -> "HDR10+ 10-bit"
        else -> "SDR 8-bit"
    }

    private fun runSession() {
        try {
            onStatus("正在连接 USB 隧道 127.0.0.1...", false)
            val cs = Socket()
            cs.tcpNoDelay = true
            cs.connect(InetSocketAddress("127.0.0.1", Protocol.DEFAULT_CONTROL_PORT), 3000)
            ctrlSocket = cs
            ctrlOut = cs.getOutputStream()

            val vs = Socket()
            vs.tcpNoDelay = true
            vs.receiveBufferSize = 4 * 1024 * 1024
            vs.connect(InetSocketAddress("127.0.0.1", Protocol.DEFAULT_VIDEO_PORT), 3000)
            vidSocket = vs

            val caps = capsProvider()
            val helloPayload = Protocol.encodeHelloClient(
                panelWidth = caps.width,
                panelHeight = caps.height,
                notchSafeTop = caps.safeTop,
                notchSafeBottom = caps.safeBottom,
                notchSafeLeft = caps.safeLeft,
                notchSafeRight = caps.safeRight,
                dpiX = caps.dpiX,
                dpiY = caps.dpiY,
                maxRefreshHz = caps.maxRefreshHz,
                supportedCodecsMask = detectCodecMask(),
                supportedHdrMask = caps.hdrMask,
                panelPeakNits = caps.peakNits,
                panelMaxFallNits = caps.maxFallNits,
                panelMinNitsX10000 = 5,
                usbLinkSpeedMbps = 10000,
                clientCapsMask = 0x1F,
                androidSdkInt = Build.VERSION.SDK_INT,
                modelName = Build.MODEL,
            )
            sendControl(Protocol.MSG_HELLO_CLIENT, helloPayload)

            val ctrlIn = DataInputStream(cs.getInputStream())
            val hdrBuf = ByteArray(Protocol.PACKET_HEADER_SIZE)

            ctrlIn.readFully(hdrBuf)
            val hostHdr = Protocol.decodeHeader(hdrBuf) ?: error("Invalid HelloHost header")
            val hostPayload = ByteArray(hostHdr.payloadSize)
            if (hostPayload.isNotEmpty()) ctrlIn.readFully(hostPayload)
            val hostInfo = Protocol.decodeHelloHost(hostPayload)

            ctrlIn.readFully(hdrBuf)
            val cfgHdr = Protocol.decodeHeader(hdrBuf) ?: error("Invalid SessionConfig header")
            val cfgPayload = ByteArray(cfgHdr.payloadSize)
            if (cfgPayload.isNotEmpty()) ctrlIn.readFully(cfgPayload)
            val cfg = Protocol.decodeSessionConfig(cfgPayload) ?: error("Invalid SessionConfig payload")

            synchronized(decoderLock) {
                configureDecoderLocked(
                    codec = cfg.codec,
                    width = cfg.width,
                    height = cfg.height,
                    hz = cfg.refreshHz,
                    hdrMode = cfg.hdr.hdrMode,
                    peakNits = cfg.hdr.maxLuminanceNits,
                    maxFallNits = cfg.hdr.maxFallNits,
                    sdrWhiteNits = cfg.hdr.sdrWhiteNits,
                )
            }

            val codecLabel0 = codecLabelOf(cfg.codec)
            onSessionConfig(cfg)
            onStatus("已连接 ${hostInfo?.gpuName ?: "PC"} | ${cfg.width}x${cfg.height}@${cfg.refreshHz}Hz | $codecLabel0 | ${hdrLabelOf(cfg.hdr.hdrMode)}", true)

            ctrlSendQueue.clear()
            val ctrlSendThread = thread(name = "PadDisplay-CtrlSend") {
                try {
                    while (running.get() && !Thread.currentThread().isInterrupted) {
                        val item = ctrlSendQueue.take()
                        sendControl(item.first, item.second)
                    }
                } catch (_: InterruptedException) {
                }
            }

            val ctrlRecvThread = thread(name = "PadDisplay-CtrlRecv") {
                val cHdrBuf = ByteArray(Protocol.PACKET_HEADER_SIZE)
                while (running.get()) {
                    try {
                        ctrlIn.readFully(cHdrBuf)
                        val ch = Protocol.decodeHeader(cHdrBuf) ?: break
                        val cp = ByteArray(ch.payloadSize)
                        if (cp.isNotEmpty()) ctrlIn.readFully(cp)
                        if (ch.msgType == Protocol.MSG_FEATURE_TOGGLE) {
                            Protocol.decodeFeatureToggle(cp)?.let { tog ->
                                if (tog.target == Protocol.TOGGLE_HDR_LUMINANCE) {
                                    activePeakNits = tog.hdr.maxLuminanceNits
                                    activeMaxFallNits = tog.hdr.maxFallNits
                                    activeSdrWhiteNits = tog.hdr.sdrWhiteNits
                                    onActiveStreamFormat(activeHdrMode, activePeakNits, activeMaxFallNits, activeSdrWhiteNits)
                                }
                                onRemoteToggle(tog)
                            }
                        } else if (ch.msgType == Protocol.MSG_SESSION_CONFIG) {
                            Protocol.decodeSessionConfig(cp)?.let { newCfg ->
                                synchronized(decoderLock) {
                                    configureDecoderLocked(
                                        codec = newCfg.codec,
                                        width = newCfg.width,
                                        height = newCfg.height,
                                        hz = newCfg.refreshHz,
                                        hdrMode = newCfg.hdr.hdrMode,
                                        peakNits = newCfg.hdr.maxLuminanceNits,
                                        maxFallNits = newCfg.hdr.maxFallNits,
                                        sdrWhiteNits = newCfg.hdr.sdrWhiteNits,
                                    )
                                }
                                onSessionConfig(newCfg)
                            }
                        }
                    } catch (_: Exception) {
                        break
                    }
                }
            }

            val drainThread = thread(name = "PadDisplay-DecodeDrain") {
                val info = MediaCodec.BufferInfo()
                try {
                    while (running.get() && !Thread.currentThread().isInterrupted) {
                        val mc = synchronized(decoderLock) { decoder }
                        if (mc == null) {
                            Thread.sleep(5)
                            continue
                        }
                        try {
                            val outIdx = mc.dequeueOutputBuffer(info, 4000)
                            if (outIdx >= 0) {
                                mc.releaseOutputBuffer(outIdx, true)
                            }
                        } catch (ie: InterruptedException) {
                            break
                        } catch (_: Exception) {
                            Thread.sleep(5)
                        }
                    }
                } catch (_: InterruptedException) {
                }
            }

            val vidIn = DataInputStream(vs.getInputStream())
            val vPacketHdr = ByteArray(Protocol.PACKET_HEADER_SIZE)
            val vFrameHdr = ByteArray(Protocol.VIDEO_FRAME_HEADER_SIZE)
            var statFrames = 0
            var statBytes = 0L
            var statStart = System.nanoTime()

            while (running.get()) {
                vidIn.readFully(vPacketHdr)
                val ph = Protocol.decodeHeader(vPacketHdr) ?: break
                if (ph.msgType != Protocol.MSG_VIDEO_FRAME) {
                    val skip = ByteArray(ph.payloadSize)
                    if (skip.isNotEmpty()) vidIn.readFully(skip)
                    continue
                }
                vidIn.readFully(vFrameHdr)
                val vh = Protocol.decodeVideoFrameHeader(vFrameHdr) ?: break
                if (vh.hdr10PlusMetaSize > 0) {
                    val meta = ByteArray(vh.hdr10PlusMetaSize)
                    vidIn.readFully(meta)
                }
                val bs = ByteArray(vh.bitstreamSize)
                if (bs.isNotEmpty()) {
                    vidIn.readFully(bs)
                }

                synchronized(decoderLock) {
                    val mc = if (decoder == null ||
                        activeCodec != vh.codec ||
                        activeWidth != vh.width ||
                        activeHeight != vh.height ||
                        activeHdrMode != vh.hdrMode) {
                        configureDecoderLocked(
                            codec = vh.codec,
                            width = vh.width,
                            height = vh.height,
                            hz = activeHz,
                            hdrMode = vh.hdrMode,
                            peakNits = activePeakNits,
                            maxFallNits = activeMaxFallNits,
                            sdrWhiteNits = activeSdrWhiteNits,
                        )
                    } else {
                        decoder!!
                    }
                    try {
                        val inIdx = mc.dequeueInputBuffer(4000)
                        if (inIdx >= 0) {
                            val inBuf = mc.getInputBuffer(inIdx)
                            if (inBuf != null && inBuf.capacity() >= bs.size) {
                                inBuf.clear()
                                inBuf.put(bs)
                                val codecFlags = if ((vh.frameFlags and Protocol.VIDEO_FLAG_IDR) != 0) {
                                    MediaCodec.BUFFER_FLAG_KEY_FRAME
                                } else {
                                    0
                                }
                                mc.queueInputBuffer(inIdx, 0, bs.size, System.nanoTime() / 1000L, codecFlags)
                            } else {
                                mc.queueInputBuffer(inIdx, 0, 0, 0, 0)
                                requestIdrThrottled()
                            }
                        } else {
                            requestIdrThrottled()
                        }
                    } catch (_: Exception) {
                    }
                }

                statFrames++
                statBytes += bs.size.toLong()
                val now = System.nanoTime()
                val dtSec = (now - statStart) / 1_000_000_000.0
                if (dtSec >= 1.0) {
                    val fps = statFrames / dtSec
                    val mbps = (statBytes * 8.0) / (dtSec * 1_000_000.0)
                    val cLabel = codecLabelOf(activeCodec)
                    val rLabel = "${activeWidth}x${activeHeight}@${activeHz}Hz"
                    onStats(fps, mbps, cLabel, rLabel, hdrLabelOf(activeHdrMode))
                    statFrames = 0
                    statBytes = 0L
                    statStart = now
                }
            }

            running.set(false)
            drainThread.interrupt()
            ctrlRecvThread.interrupt()
            ctrlSendThread.interrupt()
            ctrlSendQueue.clear()
        } catch (e: Exception) {
            if (running.get()) {
                val friendly = when (e) {
                    is java.io.EOFException -> "电脑端已断开连接"
                    is java.net.ConnectException -> "未能连接到电脑端（请确认 PC 端已启动且 ADB 转发就绪）"
                    is java.net.SocketTimeoutException -> "连接超时（请检查 USB 数据线连接）"
                    else -> e.message ?: e.javaClass.simpleName
                }
                onStatus("连接中断: $friendly", false)
            }
        } finally {
            running.set(false)
            closeQuietly(ctrlSocket)
            closeQuietly(vidSocket)
            ctrlSocket = null
            vidSocket = null
            ctrlOut = null
            releaseDecoder()
            onActiveStreamFormat(Protocol.HDR_MODE_SDR, activePeakNits, activeMaxFallNits, activeSdrWhiteNits)
        }
    }

    private fun releaseDecoder() {
        synchronized(decoderLock) {
            releaseDecoderLocked()
        }
    }

    private fun releaseDecoderLocked() {
        val d = decoder
        decoder = null
        if (d != null) {
            try {
                d.stop()
            } catch (_: Exception) {
            }
            try {
                d.release()
            } catch (_: Exception) {
            }
        }
    }

    private fun closeQuietly(s: Socket?) {
        try {
            s?.close()
        } catch (_: Exception) {
        }
    }

    companion object {
        fun buildHdrMask(display: Display): Int {
            var mask = 0
            @Suppress("DEPRECATION")
            val types = display.hdrCapabilities?.supportedHdrTypes ?: return 0
            for (t in types) {
                when (t) {
                    Display.HdrCapabilities.HDR_TYPE_DOLBY_VISION -> mask = mask or Protocol.HDR_MASK_DOLBY_VISION
                    Display.HdrCapabilities.HDR_TYPE_HDR10 -> mask = mask or Protocol.HDR_MASK_HDR10
                    Display.HdrCapabilities.HDR_TYPE_HLG -> mask = mask or Protocol.HDR_MASK_HLG
                    Display.HdrCapabilities.HDR_TYPE_HDR10_PLUS -> mask = mask or Protocol.HDR_MASK_HDR10_PLUS
                }
            }
            return mask
        }

        fun createPreferredDecoder(mime: String): MediaCodec {
            try {
                val list = MediaCodecList(MediaCodecList.REGULAR_CODECS)
                val lowLatency = list.codecInfos.firstOrNull { info ->
                    !info.isEncoder &&
                        !info.name.startsWith("c2.android.", ignoreCase = true) &&
                        !info.name.startsWith("OMX.google.", ignoreCase = true) &&
                        info.name.contains("low_latency", ignoreCase = true) &&
                        info.supportedTypes.any { it.equals(mime, ignoreCase = true) }
                }
                if (lowLatency != null) {
                    return MediaCodec.createByCodecName(lowLatency.name)
                }
            } catch (_: Exception) {
            }
            return MediaCodec.createDecoderByType(mime)
        }

        fun pickMaxRefreshHz(display: Display): Int {
            val maxRate = display.supportedModes.maxOfOrNull { it.refreshRate } ?: 120f
            return roundHz(maxRate)
        }

        fun pickRefreshMode(display: Display, targetHz: Int): Display.Mode? {
            return display.supportedModes.minByOrNull { kotlin.math.abs(it.refreshRate - targetHz) }
                ?: display.supportedModes.maxByOrNull { it.refreshRate }
        }

        fun roundHz(hz: Float): Int = hz.roundToInt()
    }
}
