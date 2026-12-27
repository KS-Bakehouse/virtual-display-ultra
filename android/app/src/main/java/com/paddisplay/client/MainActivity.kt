package com.paddisplay.client

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.os.SystemClock
import java.io.File
import android.view.Gravity
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import kotlin.math.cos
import kotlin.math.roundToInt
import kotlin.math.sin
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView

class MainActivity : Activity(), SurfaceHolder.Callback {

    private val prefs by lazy { getSharedPreferences("paddisplay_prefs", Context.MODE_PRIVATE) }

    // Runtime user settings (persisted)
    private var layoutMode = Protocol.LAYOUT_FULL_BLEED
    private var targetHz = 120
    private var hdrMode = Protocol.HDR_MODE_SDR
    private var peakNits = 1000
    private var maxFallNits = 600
    private var sdrWhiteNits = 200
    private var audioMode = Protocol.AUDIO_OFF
    private var audioFormat = Protocol.AUDIO_FMT_OPUS
    private var inputMode = Protocol.INPUT_OFF // Strictly non-resident default
    private var gameGuardEnabled = true

    private var safeInsetTopPx = 0
    private var surfaceReady = false
    private var client: StreamClient? = null
    private var isConnected = false
    private var activeStreamHdrMode = Protocol.HDR_MODE_SDR
    private var pendingAutoConnect = false
    private var autoConnectRetriesLeft = 0
    private val uiHandler = Handler(Looper.getMainLooper())
    private var syncingUi = false
    private var touchSeq = 0
    private var stylusSeq = 0
    private var stylusHoveringOrDown = false
    private var lastStylusEventMs = 0L
    private var hadActiveFingers = false
    private var maxFingersInGesture = 0
    private var threeFingerDownMs = 0L
    private var singleTapDownX = 0f
    private var singleTapDownY = 0f

    // Views
    private lateinit var rootLayout: FrameLayout
    private lateinit var surfaceView: SurfaceView
    private lateinit var controlOverlay: LinearLayout
    private lateinit var floatingPill: Button

    private lateinit var statusBadge: TextView
    private lateinit var telemetryText: TextView
    private lateinit var connectBtn: Button
    private lateinit var updateBtn: Button

    private lateinit var layoutBtns: List<Button>
    private lateinit var hzBtns: List<Button>
    private var hzValues: List<Int> = listOf(120, 90, 60)
    private lateinit var hdrBtns: List<Button>
    private lateinit var audioBtns: List<Button>
    private lateinit var audioFmtBtns: List<Button>
    private lateinit var inputBtns: List<Button>
    private lateinit var gameGuardSwitch: Switch

    private lateinit var peakSeek: SeekBar
    private lateinit var peakValText: TextView
    private lateinit var fallSeek: SeekBar
    private lateinit var fallValText: TextView
    private lateinit var sdrSeek: SeekBar
    private lateinit var sdrValText: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        loadPrefs()

        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setShowWhenLocked(true)
        setTurnScreenOn(true)
        // Ensure /sdcard/Android/data/com.paddisplay.client/files exists for future in-app updates.
        getExternalFilesDir(null)
        pendingAutoConnect = (intent?.getBooleanExtra("auto_connect", false) == true)
        val pendingCheckUpdate = (intent?.getBooleanExtra("check_update", false) == true)
        applyDisplayWindowSettings()

        rootLayout = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }

        surfaceView = SurfaceView(this).apply {
            holder.addCallback(this@MainActivity)
            setOnTouchListener { v, ev -> handleSurfaceTouch(v, ev) }
            setOnHoverListener { v, ev -> handleSurfaceHover(v, ev) }
        }
        rootLayout.addView(surfaceView, matchParent())

        controlOverlay = buildControlOverlay()
        rootLayout.addView(controlOverlay, matchParent())

        floatingPill = Button(this).apply {
            text = "设置 / HUD"
            textSize = 12f
            setTextColor(Color.WHITE)
            background = roundRect(Color.argb(190, 24, 30, 40), 24f, Color.argb(120, 96, 165, 250))
            setPadding(dp(16), dp(8), dp(16), dp(8))
            visibility = View.GONE
            setOnClickListener {
                controlOverlay.visibility = View.VISIBLE
                visibility = View.GONE
            }
        }
        val pillLp = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT,
            FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.TOP or Gravity.END,
        ).apply {
            topMargin = dp(18)
            rightMargin = dp(20)
        }
        rootLayout.addView(floatingPill, pillLp)

        setContentView(rootLayout)
        enterImmersiveMode()

        rootLayout.setOnApplyWindowInsetsListener { _, insets ->
            insets.displayCutout?.let { safeInsetTopPx = it.safeInsetTop }
            applySurfacePadding()
            insets
        }

        syncAllButtons()
        refreshUpdateButton()
        if (pendingCheckUpdate) {
            uiHandler.postDelayed({
                controlOverlay.visibility = View.VISIBLE
                floatingPill.visibility = View.GONE
                installPushedUpdate()
            }, 300)
        }

        client = StreamClient(
            surfaceProvider = { if (surfaceReady) surfaceView.holder.surface else null },
            capsProvider = { readClientCaps() },
            onStatus = { msg, connected ->
                runOnUiThread {
                    isConnected = connected
                    applyDisplayWindowSettings()
                    statusBadge.text = msg
                    statusBadge.setTextColor(if (connected) Color.parseColor("#4ADE80") else Color.parseColor("#CBD5E1"))
                    connectBtn.text = if (connected) "断开连接" else "连接电脑"
                    if (connected) {
                        autoConnectRetriesLeft = 0
                        controlOverlay.visibility = View.GONE
                        floatingPill.visibility = View.VISIBLE
                    } else if (autoConnectRetriesLeft > 0 && surfaceReady && msg.startsWith("连接中断")) {
                        autoConnectRetriesLeft--
                        statusBadge.text = "正在自动重连电脑... (剩余重试 $autoConnectRetriesLeft)"
                        uiHandler.postDelayed({
                            if (!isConnected && surfaceReady) {
                                client?.start()
                            }
                        }, 500)
                    }
                }
            },
            onStats = { fps, mbps, codec, res, hdrLabel ->
                runOnUiThread {
                    val audioLbl = if (audioMode == Protocol.AUDIO_OFF) "关" else "开"
                    val penLbl = when (inputMode) {
                        Protocol.INPUT_STYLUS_ONLY -> "手写笔"
                        Protocol.INPUT_TOUCH_ONLY -> "触控"
                        Protocol.INPUT_STYLUS_AND_TOUCH -> "笔+触控"
                        else -> "关"
                    }
                    telemetryText.text = String.format(
                        "%s | %s | %s\nFPS: %.1f  •  码率: %.1f Mbps\n声音: %s  •  输入: %s",
                        res, codec, hdrLabel, fps, mbps, audioLbl, penLbl,
                    )
                    floatingPill.text = String.format("%.0f fps • %.0fM • %s • 设置", fps, mbps, hdrLabel)
                }
            },
            onRemoteToggle = { tog ->
                runOnUiThread { applyRemoteToggle(tog) }
            },
            onActiveStreamFormat = { actualHdrMode, pNits, _, sdrNits ->
                runOnUiThread {
                    activeStreamHdrMode = actualHdrMode
                    peakNits = pNits.coerceIn(300, 1600)
                    sdrWhiteNits = sdrNits.coerceIn(80, 400)
                    if (actualHdrMode != Protocol.HDR_MODE_SDR) {
                        hdrMode = actualHdrMode
                        syncAllButtons()
                    }
                    applyDisplayWindowSettings()
                }
            },
            onSessionConfig = { cfg ->
                runOnUiThread { applySessionConfig(cfg) }
            },
        )
    }

    private fun buildControlOverlay(): LinearLayout {
        val overlay = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.argb(232, 13, 17, 23))
            setPadding(dp(24), dp(22), dp(24), dp(22))
        }

        // Left column: Status & Primary Actions
        val leftCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = roundRect(Color.parseColor("#161B22"), 18f, Color.parseColor("#30363D"))
            setPadding(dp(20), dp(20), dp(20), dp(20))
        }

        val title = TextView(this).apply {
            text = "Virtual Display Ultra 副屏控制中心"
            textSize = 20f
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(Color.WHITE)
        }
        val subtitle = TextView(this).apply {
            val bounds = windowManager.currentWindowMetrics.bounds
            val dispHz = display?.let { StreamClient.pickMaxRefreshHz(it) } ?: 120
            text = "${Build.MODEL}  •  ${bounds.width()}×${bounds.height()} @ ${dispHz}Hz  •  USB"
            textSize = 12f
            setTextColor(Color.parseColor("#8B949E"))
            setPadding(0, dp(4), 0, dp(16))
        }

        statusBadge = TextView(this).apply {
            text = "待连接（请确保电脑端已启动 VirtualDisplayUltra.exe）"
            textSize = 13f
            setTextColor(Color.parseColor("#CBD5E1"))
            background = roundRect(Color.parseColor("#0D1117"), 10f, Color.parseColor("#30363D"))
            setPadding(dp(12), dp(10), dp(12), dp(10))
        }

        telemetryText = TextView(this).apply {
            text = "FPS: 0.0  •  码率: 0.0 Mbps\n声音: 关  •  手写笔: 关（非驻留）"
            textSize = 13f
            setTextColor(Color.parseColor("#93C5FD"))
            setPadding(dp(4), dp(14), dp(4), dp(16))
        }

        connectBtn = primaryBtn("连接电脑") {
            val c = client ?: return@primaryBtn
            if (c.isRunning()) {
                c.stop()
                connectBtn.text = "连接电脑"
            } else if (surfaceReady) {
                c.start()
                connectBtn.text = "断开连接"
            }
        }

        val idrBtn = secondaryBtn("刷新关键帧 (IDR)") { client?.requestIdr() }
        updateBtn = secondaryBtn("检查本地更新") { installPushedUpdate() }
        val hideBtn = secondaryBtn("进入全屏画面") {
            controlOverlay.visibility = View.GONE
            floatingPill.visibility = View.VISIBLE
        }

        val note = TextView(this).apply {
            text = "提示：输入关闭时点击画面切换浮球；触控/手写笔开启时，三指轻点可显示或隐藏右上角浮球。"
            textSize = 11f
            setTextColor(Color.parseColor("#6E7681"))
            setPadding(0, dp(14), 0, 0)
        }

        leftCol.addView(title)
        leftCol.addView(subtitle)
        leftCol.addView(statusBadge)
        leftCol.addView(telemetryText)
        leftCol.addView(connectBtn, lpMarginBottom(10))
        leftCol.addView(idrBtn, lpMarginBottom(10))
        leftCol.addView(updateBtn, lpMarginBottom(10))
        leftCol.addView(hideBtn)
        leftCol.addView(note)

        // Right column: Scrollable manual settings
        val rightScroll = ScrollView(this)
        val rightCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(18), 0, dp(4), dp(12))
        }

        // Section 1: Display & Refresh
        val secDisplay = card()
        secDisplay.addView(sectionTitle("1. 屏幕布局与刷新率"))
        val bounds = windowManager.currentWindowMetrics.bounds
        val panelW = maxOf(bounds.width(), bounds.height())
        val panelH = minOf(bounds.width(), bounds.height())
        val cutoutTop = windowManager.currentWindowMetrics.windowInsets.displayCutout?.safeInsetTop ?: safeInsetTopPx
        val notchLabel = if (cutoutTop > 0) "避刘海 (${panelW}×${panelH - cutoutTop})" else "避刘海 (无刘海)"
        val layoutRow = hRow()
        val btnFull = chipBtn("满屏 (${panelW}×${panelH})") { setLayoutMode(Protocol.LAYOUT_FULL_BLEED) }
        val btnNotch = chipBtn(notchLabel) { setLayoutMode(Protocol.LAYOUT_NOTCH_SAFE) }
        val btnPort = chipBtn("竖屏") { setLayoutMode(Protocol.LAYOUT_PORTRAIT) }
        layoutBtns = listOf(btnFull, btnNotch, btnPort)
        layoutRow.addView(btnFull, chipLp())
        layoutRow.addView(btnNotch, chipLp())
        layoutRow.addView(btnPort, chipLp())
        secDisplay.addView(layoutRow)

        val maxPanelHz = display?.let { StreamClient.pickMaxRefreshHz(it) } ?: 120
        hzValues = if (maxPanelHz >= 140) listOf(144, 120, 90, 60) else listOf(120, 90, 60)
        val hzRow = hRow(topMarginDp = 8)
        hzBtns = hzValues.map { hz ->
            chipBtn("$hz Hz") { setRefreshRate(hz) }.also { hzRow.addView(it, chipLp()) }
        }
        secDisplay.addView(hzRow)
        rightCol.addView(secDisplay, lpMarginBottom(12))

        // Section 2: HDR & Luminance
        val secHdr = card()
        secHdr.addView(sectionTitle("2. HDR 标准与激发亮度"))
        val hdrRow = hRow()
        val bSdr = chipBtn("SDR") { setHdrMode(Protocol.HDR_MODE_SDR) }
        val bHdr10 = chipBtn("HDR10") { setHdrMode(Protocol.HDR_MODE_HDR10_PQ) }
        val bHlg = chipBtn("HLG") { setHdrMode(Protocol.HDR_MODE_HLG) }
        val bHdr10p = chipBtn("HDR10+") { setHdrMode(Protocol.HDR_MODE_HDR10_PLUS) }
        hdrBtns = listOf(bSdr, bHdr10, bHlg, bHdr10p)
        hdrBtns.forEach { hdrRow.addView(it, chipLp()) }
        secHdr.addView(hdrRow)

        val presetRow = hRow(topMarginDp = 8)
        listOf(
            "护眼 500 nit" to (500 to 400),
            "均衡 1000 nit" to (1000 to 650),
            "极限 1600 nit" to (1600 to 900),
        ).forEach { (label, pair) ->
            val b = chipBtn(label) { applyLumPreset(pair.first, pair.second) }.apply {
                background = roundRect(Color.parseColor("#21262D"), 10f, Color.parseColor("#30363D"))
                setTextColor(Color.parseColor("#E6EDF3"))
            }
            presetRow.addView(b, chipLp())
        }
        secHdr.addView(presetRow)

        val (peakRow, ps, pv) = sliderRow("峰值激发亮度", 300, 1600, peakNits) { v ->
            peakNits = v
            savePrefs()
            applyDisplayWindowSettings()
            client?.sendHdrLuminance(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
        }
        peakSeek = ps; peakValText = pv
        secHdr.addView(peakRow)

        val (fallRow, fs, fv) = sliderRow("全屏持续亮度", 200, 900, maxFallNits) { v ->
            maxFallNits = v
            savePrefs()
            client?.sendHdrLuminance(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
        }
        fallSeek = fs; fallValText = fv
        secHdr.addView(fallRow)

        val (sdrRow, ss, sv) = sliderRow("SDR 白点亮度", 80, 400, sdrWhiteNits) { v ->
            sdrWhiteNits = v
            savePrefs()
            applyDisplayWindowSettings()
            client?.sendHdrLuminance(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
        }
        sdrSeek = ss; sdrValText = sv
        secHdr.addView(sdrRow)
        rightCol.addView(secHdr, lpMarginBottom(12))

        // Section 3: Audio
        val secAudio = card()
        secAudio.addView(sectionTitle("3. 声音设定（可彻底关闭）"))
        val aRow = hRow()
        val aOff = chipBtn("关闭 (零开销)") { setAudioMode(Protocol.AUDIO_OFF) }
        val aTab = chipBtn("仅平板发声") { setAudioMode(Protocol.AUDIO_TABLET_ONLY) }
        val aMir = chipBtn("同步发声") { setAudioMode(Protocol.AUDIO_MIRROR) }
        audioBtns = listOf(aOff, aTab, aMir)
        audioBtns.forEach { aRow.addView(it, chipLp()) }
        secAudio.addView(aRow)

        val afRow = hRow(topMarginDp = 8)
        val afOpus = chipBtn("Opus 2.5ms") { setAudioFormat(Protocol.AUDIO_FMT_OPUS) }
        val afPcm = chipBtn("无损 PCM 24-bit") { setAudioFormat(Protocol.AUDIO_FMT_PCM24) }
        audioFmtBtns = listOf(afOpus, afPcm)
        audioFmtBtns.forEach { afRow.addView(it, chipLp()) }
        secAudio.addView(afRow)
        rightCol.addView(secAudio, lpMarginBottom(12))

        // Section 4: Stylus & Touch (non-resident)
        val secInput = card()
        secInput.addView(sectionTitle("4. 手写笔与触控（独立开关，严禁常驻）"))
        val iRow1 = hRow()
        val iOff = chipBtn("关闭 (非常驻)") { setInputMode(Protocol.INPUT_OFF) }
        val iPen = chipBtn("仅手写笔") { setInputMode(Protocol.INPUT_STYLUS_ONLY) }
        val iTouch = chipBtn("仅触控") { setInputMode(Protocol.INPUT_TOUCH_ONLY) }
        val iBoth = chipBtn("笔+触控") { setInputMode(Protocol.INPUT_STYLUS_AND_TOUCH) }
        inputBtns = listOf(iOff, iPen, iTouch, iBoth)
        inputBtns.forEach { iRow1.addView(it, chipLp()) }
        secInput.addView(iRow1)

        gameGuardSwitch = Switch(this).apply {
            text = "反作弊游戏保护模式（全屏游戏自动暂停输入）"
            setTextColor(Color.parseColor("#E6EDF3"))
            textSize = 12f
            showText = false
            thumbTintList = ColorStateList(
                arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
                intArrayOf(Color.parseColor("#60A5FA"), Color.parseColor("#94A3B8")),
            )
            trackTintList = ColorStateList(
                arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()),
                intArrayOf(Color.parseColor("#1D4ED8"), Color.parseColor("#334155")),
            )
            isChecked = gameGuardEnabled
            setPadding(0, dp(10), 0, 0)
            setOnCheckedChangeListener { _, checked ->
                if (syncingUi) return@setOnCheckedChangeListener
                gameGuardEnabled = checked
                savePrefs()
                client?.sendGameGuard(checked)
            }
        }
        secInput.addView(gameGuardSwitch)
        rightCol.addView(secInput)

        rightScroll.addView(rightCol)

        val leftLp = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 0.36f)
        val rightLp = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 0.64f)
        overlay.addView(leftCol, leftLp)
        overlay.addView(rightScroll, rightLp)
        return overlay
    }

    private fun setLayoutMode(mode: Byte) {
        layoutMode = mode
        savePrefs()
        applySurfacePadding()
        syncAllButtons()
        client?.sendToggleLayout(mode)
    }

    private fun setRefreshRate(hz: Int) {
        targetHz = hz
        savePrefs()
        applyDisplayWindowSettings()
        syncAllButtons()
        client?.sendRefreshRate(hz)
    }

    private fun setHdrMode(mode: Int) {
        hdrMode = mode
        savePrefs()
        applyDisplayWindowSettings()
        syncAllButtons()
        client?.sendHdrLuminance(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
    }

    private fun applyLumPreset(peak: Int, fall: Int) {
        peakNits = peak
        maxFallNits = fall
        peakSeek.progress = peak - 300
        fallSeek.progress = fall - 200
        peakValText.text = "$peak nit"
        fallValText.text = "$fall nit"
        savePrefs()
        applyDisplayWindowSettings()
        client?.sendHdrLuminance(hdrMode, peakNits, maxFallNits, sdrWhiteNits)
    }

    private fun setAudioMode(mode: Byte) {
        audioMode = mode
        savePrefs()
        syncAllButtons()
        client?.sendAudioMode(mode)
    }

    private fun setAudioFormat(fmt: Byte) {
        audioFormat = fmt
        savePrefs()
        syncAllButtons()
        client?.sendAudioFormat(fmt)
    }

    private fun setInputMode(mode: Byte) {
        inputMode = mode
        if (mode == Protocol.INPUT_OFF) {
            stylusHoveringOrDown = false
            hadActiveFingers = false
        }
        savePrefs()
        syncAllButtons()
        updatePillStyle()
        client?.sendInputMode(mode)
    }

    private fun applySessionConfig(cfg: Protocol.SessionConfig) {
        syncingUi = true
        try {
            layoutMode = cfg.layoutMode.toByte()
            audioMode = cfg.audioMode.toByte()
            audioFormat = cfg.audioFormat.toByte()
            inputMode = cfg.inputMode.toByte()
            gameGuardEnabled = cfg.gameGuardEnabled
            if (::gameGuardSwitch.isInitialized) {
                gameGuardSwitch.isChecked = gameGuardEnabled
            }
            if (cfg.refreshHz > 0) targetHz = cfg.refreshHz
            applySurfacePadding()
            syncAllButtons()
            updatePillStyle()
            savePrefs()
        } finally {
            syncingUi = false
        }
    }

    private fun updatePillStyle() {
        if (!::floatingPill.isInitialized) return
        floatingPill.alpha = if (inputMode != Protocol.INPUT_OFF) 0.65f else 1.0f
    }

    private fun handleSurfaceHover(v: View, ev: MotionEvent): Boolean {
        if (controlOverlay.visibility == View.VISIBLE || !isConnected) return false
        if (inputMode != Protocol.INPUT_STYLUS_ONLY && inputMode != Protocol.INPUT_STYLUS_AND_TOUCH) {
            return false
        }
        val tool = ev.getToolType(0)
        if (tool != MotionEvent.TOOL_TYPE_STYLUS && tool != MotionEvent.TOOL_TYPE_ERASER) {
            return false
        }
        val act = when (ev.actionMasked) {
            MotionEvent.ACTION_HOVER_ENTER -> {
                stylusHoveringOrDown = true
                lastStylusEventMs = SystemClock.uptimeMillis()
                Protocol.STYLUS_ACTION_HOVER_ENTER
            }
            MotionEvent.ACTION_HOVER_MOVE -> {
                stylusHoveringOrDown = true
                lastStylusEventMs = SystemClock.uptimeMillis()
                Protocol.STYLUS_ACTION_HOVER_MOVE
            }
            MotionEvent.ACTION_HOVER_EXIT -> {
                stylusHoveringOrDown = false
                lastStylusEventMs = SystemClock.uptimeMillis()
                Protocol.STYLUS_ACTION_HOVER_EXIT
            }
            else -> return false
        }
        sendStylusMotion(v, ev, act, includeHistory = (act == Protocol.STYLUS_ACTION_HOVER_MOVE))
        return true
    }

    private fun handleSurfaceTouch(v: View, ev: MotionEvent): Boolean {
        if (controlOverlay.visibility == View.VISIBLE) return false

        if (!isConnected || inputMode == Protocol.INPUT_OFF) {
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    singleTapDownX = ev.x
                    singleTapDownY = ev.y
                }
                MotionEvent.ACTION_UP -> {
                    val dx = ev.x - singleTapDownX
                    val dy = ev.y - singleTapDownY
                    if (dx * dx + dy * dy < dp(24) * dp(24).toFloat()) {
                        floatingPill.visibility =
                            if (floatingPill.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                    }
                }
            }
            return true
        }

        val actionMasked = ev.actionMasked
        val actionIndex = ev.actionIndex
        val primaryTool = ev.getToolType(actionIndex)

        // Stylus path (Focus Pen / USI / EMR)
        if (primaryTool == MotionEvent.TOOL_TYPE_STYLUS || primaryTool == MotionEvent.TOOL_TYPE_ERASER) {
            lastStylusEventMs = SystemClock.uptimeMillis()
            val sAct = when (actionMasked) {
                MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                    stylusHoveringOrDown = true
                    Protocol.STYLUS_ACTION_DOWN
                }
                MotionEvent.ACTION_MOVE -> {
                    stylusHoveringOrDown = true
                    Protocol.STYLUS_ACTION_MOVE
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                    stylusHoveringOrDown = true
                    Protocol.STYLUS_ACTION_UP
                }
                MotionEvent.ACTION_CANCEL -> {
                    stylusHoveringOrDown = false
                    Protocol.STYLUS_ACTION_CANCEL
                }
                else -> return true
            }
            if (inputMode == Protocol.INPUT_STYLUS_ONLY || inputMode == Protocol.INPUT_STYLUS_AND_TOUCH) {
                if (hadActiveFingers) {
                    sendCancelAllTouches()
                }
                sendStylusMotion(v, ev, sAct, includeHistory = (sAct == Protocol.STYLUS_ACTION_MOVE))
            }
            return true
        }

        // 3-finger quick tap toggles floating HUD pill when input is active
        if (actionMasked == MotionEvent.ACTION_DOWN) {
            maxFingersInGesture = 1
            threeFingerDownMs = 0L
        } else if (actionMasked == MotionEvent.ACTION_POINTER_DOWN) {
            maxFingersInGesture = maxOf(maxFingersInGesture, ev.pointerCount)
            if (ev.pointerCount == 3) {
                threeFingerDownMs = SystemClock.uptimeMillis()
            }
        } else if (actionMasked == MotionEvent.ACTION_UP && maxFingersInGesture == 3 && threeFingerDownMs > 0L) {
            val dt = SystemClock.uptimeMillis() - threeFingerDownMs
            threeFingerDownMs = 0L
            maxFingersInGesture = 0
            if (dt < 450L) {
                floatingPill.visibility =
                    if (floatingPill.visibility == View.VISIBLE) View.GONE else View.VISIBLE
            }
        }

        if (inputMode == Protocol.INPUT_STYLUS_ONLY) {
            return true
        }

        // Palm rejection when stylus is active in Stylus+Touch mode
        if (inputMode == Protocol.INPUT_STYLUS_AND_TOUCH) {
            val sincePen = SystemClock.uptimeMillis() - lastStylusEventMs
            if (stylusHoveringOrDown || sincePen < 150L) {
                if (hadActiveFingers) {
                    sendCancelAllTouches()
                }
                return true
            }
        }

        val vw = v.width.coerceAtLeast(1).toFloat()
        val vh = v.height.coerceAtLeast(1).toFloat()
        val count = minOf(ev.pointerCount, 10)
        val contacts = ArrayList<Protocol.TouchContactData>(count)
        for (i in 0 until count) {
            val tool = ev.getToolType(i)
            if (tool == MotionEvent.TOOL_TYPE_STYLUS || tool == MotionEvent.TOOL_TYPE_ERASER) continue
            val act = when (actionMasked) {
                MotionEvent.ACTION_DOWN -> Protocol.TOUCH_ACTION_DOWN
                MotionEvent.ACTION_POINTER_DOWN ->
                    if (i == actionIndex) Protocol.TOUCH_ACTION_DOWN else Protocol.TOUCH_ACTION_MOVE
                MotionEvent.ACTION_UP -> Protocol.TOUCH_ACTION_UP
                MotionEvent.ACTION_POINTER_UP ->
                    if (i == actionIndex) Protocol.TOUCH_ACTION_UP else Protocol.TOUCH_ACTION_MOVE
                MotionEvent.ACTION_CANCEL -> Protocol.TOUCH_ACTION_CANCEL
                else -> Protocol.TOUCH_ACTION_MOVE
            }
            val nx = (ev.getX(i) / vw).coerceIn(0f, 1f)
            val ny = (ev.getY(i) / vh).coerceIn(0f, 1f)
            val p16 = (ev.getPressure(i).coerceIn(0f, 1f) * 65535f).roundToInt()
            val maj = ev.getTouchMajor(i).roundToInt().coerceIn(4, 80)
            contacts.add(
                Protocol.TouchContactData(
                    pointerId = ev.getPointerId(i) and 0xFFFF,
                    action = act,
                    normX = nx,
                    normY = ny,
                    pressure16 = p16,
                    majorPx = maj,
                )
            )
        }
        if (contacts.isNotEmpty()) {
            val hasDownOrMove = contacts.any {
                it.action == Protocol.TOUCH_ACTION_DOWN || it.action == Protocol.TOUCH_ACTION_MOVE
            }
            hadActiveFingers = hasDownOrMove
            val seq = ++touchSeq
            client?.sendTouchFrame(Protocol.encodeTouchFrame(seq, contacts))
        }
        return true
    }

    private fun sendCancelAllTouches() {
        hadActiveFingers = false
        val seq = ++touchSeq
        client?.sendTouchFrame(Protocol.encodeTouchFrame(seq, emptyList()))
    }

    private fun sendStylusMotion(v: View, ev: MotionEvent, action: Byte, includeHistory: Boolean) {
        val vw = v.width.coerceAtLeast(1).toFloat()
        val vh = v.height.coerceAtLeast(1).toFloat()
        val idx = if (ev.actionMasked == MotionEvent.ACTION_POINTER_DOWN || ev.actionMasked == MotionEvent.ACTION_POINTER_UP) {
            ev.actionIndex
        } else {
            0
        }
        val toolType = if (ev.getToolType(idx) == MotionEvent.TOOL_TYPE_ERASER) {
            Protocol.STYLUS_TOOL_ERASER
        } else {
            Protocol.STYLUS_TOOL_STYLUS
        }
        var buttons = 0
        if ((ev.buttonState and MotionEvent.BUTTON_STYLUS_PRIMARY) != 0) {
            buttons = buttons or Protocol.STYLUS_BTN_BARREL1
        }
        if ((ev.buttonState and MotionEvent.BUTTON_STYLUS_SECONDARY) != 0) {
            buttons = buttons or Protocol.STYLUS_BTN_BARREL2
        }
        if (toolType == Protocol.STYLUS_TOOL_ERASER) {
            buttons = buttons or Protocol.STYLUS_BTN_INVERTED_ERASER
        }

        val samples = ArrayList<Protocol.StylusSampleData>(ev.historySize + 1)
        val baseTimeMs = ev.eventTime

        fun addSample(x: Float, y: Float, pressure: Float, tiltRad: Float, orientRad: Float, deltaUs: Int) {
            val tiltDeg = Math.toDegrees(tiltRad.toDouble())
            val tx = (sin(orientRad.toDouble()) * tiltDeg).roundToInt().coerceIn(-90, 90)
            val ty = (-cos(orientRad.toDouble()) * tiltDeg).roundToInt().coerceIn(-90, 90)
            val p16 = (pressure.coerceIn(0f, 1f) * 65535f).roundToInt()
            samples.add(
                Protocol.StylusSampleData(
                    deltaUs = deltaUs.coerceAtLeast(0),
                    normX = (x / vw).coerceIn(0f, 1f),
                    normY = (y / vh).coerceIn(0f, 1f),
                    pressure16 = p16,
                    tiltXDeg = tx,
                    tiltYDeg = ty,
                    buttons = buttons,
                    toolType = toolType,
                    action = action,
                )
            )
        }

        if (includeHistory) {
            for (h in 0 until ev.historySize) {
                val deltaUs = ((ev.getHistoricalEventTime(h) - baseTimeMs).coerceAtLeast(0L) * 1000L).toInt()
                addSample(
                    ev.getHistoricalX(idx, h),
                    ev.getHistoricalY(idx, h),
                    ev.getHistoricalPressure(idx, h),
                    ev.getHistoricalAxisValue(MotionEvent.AXIS_TILT, idx, h),
                    ev.getHistoricalAxisValue(MotionEvent.AXIS_ORIENTATION, idx, h),
                    deltaUs,
                )
            }
        }
        addSample(
            ev.getX(idx),
            ev.getY(idx),
            ev.getPressure(idx),
            ev.getAxisValue(MotionEvent.AXIS_TILT, idx),
            ev.getAxisValue(MotionEvent.AXIS_ORIENTATION, idx),
            0,
        )

        val seq = ++stylusSeq
        client?.sendStylusBatch(Protocol.encodeStylusBatch(seq, samples))
    }

    private fun applyRemoteToggle(tog: Protocol.FeatureToggle) {
        when (tog.target) {
            Protocol.TOGGLE_DISPLAY_LAYOUT -> {
                layoutMode = tog.valueU8.toByte()
                applySurfacePadding()
            }
            Protocol.TOGGLE_REFRESH_RATE -> if (tog.valueU16 > 0) {
                targetHz = tog.valueU16
                applyDisplayWindowSettings()
            }
            Protocol.TOGGLE_HDR_LUMINANCE -> {
                hdrMode = tog.hdr.hdrMode
                peakNits = tog.hdr.maxLuminanceNits.coerceIn(300, 1600)
                maxFallNits = tog.hdr.maxFallNits.coerceIn(200, 900)
                sdrWhiteNits = tog.hdr.sdrWhiteNits.coerceIn(80, 400)
                peakSeek.progress = peakNits - 300
                fallSeek.progress = maxFallNits - 200
                sdrSeek.progress = sdrWhiteNits - 80
                peakValText.text = "$peakNits nit"
                fallValText.text = "$maxFallNits nit"
                sdrValText.text = "$sdrWhiteNits nit"
                applyDisplayWindowSettings()
            }
            Protocol.TOGGLE_AUDIO_MODE -> audioMode = tog.valueU8.toByte()
            Protocol.TOGGLE_AUDIO_FORMAT -> audioFormat = tog.valueU8.toByte()
            Protocol.TOGGLE_INPUT_MODE -> {
                inputMode = tog.valueU8.toByte()
                updatePillStyle()
            }
            Protocol.TOGGLE_GAME_GUARD -> {
                syncingUi = true
                try {
                    gameGuardEnabled = tog.valueU8 != 0
                    gameGuardSwitch.isChecked = gameGuardEnabled
                } finally {
                    syncingUi = false
                }
            }
        }
        savePrefs()
        syncAllButtons()
    }

    private fun syncAllButtons() {
        highlight(layoutBtns, layoutMode.toInt())
        val hzIdx = hzValues.indexOf(targetHz).let { if (it >= 0) it else hzValues.indexOf(120).coerceAtLeast(0) }
        highlight(hzBtns, hzIdx)
        highlight(hdrBtns, hdrMode)
        highlight(audioBtns, audioMode.toInt())
        highlight(audioFmtBtns, audioFormat.toInt())
        highlight(inputBtns, inputMode.toInt())
    }

    private fun highlight(btns: List<Button>, selectedIdx: Int) {
        btns.forEachIndexed { idx, b ->
            val active = idx == selectedIdx
            b.background = roundRect(
                if (active) Color.parseColor("#2563EB") else Color.parseColor("#21262D"),
                10f,
                if (active) Color.parseColor("#60A5FA") else Color.parseColor("#30363D"),
            )
            b.setTextColor(if (active) Color.WHITE else Color.parseColor("#C9D1D9"))
        }
    }

    private fun applyDisplayWindowSettings() {
        val lp = window.attributes
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        display?.let { disp ->
            StreamClient.pickRefreshMode(disp, targetHz)?.let { lp.preferredDisplayModeId = it.modeId }
        }
        // CRITICAL OVEREXPOSURE FIX:
        // Only enable COLOR_MODE_HDR & headroom > 1.0 when the ACTUAL incoming video stream is 10-bit HDR!
        // Never apply HDR headroom to an 8-bit SDR stream.
        val useHdr = isConnected && activeStreamHdrMode != Protocol.HDR_MODE_SDR
        window.colorMode = if (useHdr) ActivityInfo.COLOR_MODE_HDR else ActivityInfo.COLOR_MODE_DEFAULT
        try {
            val ratio = if (useHdr) {
                (peakNits.toFloat() / sdrWhiteNits.coerceAtLeast(200).toFloat()).coerceIn(1.0f, 6.0f)
            } else {
                1.0f
            }
            val m = lp.javaClass.getMethod("setDesiredHdrHeadroom", Float::class.javaPrimitiveType)
            m.invoke(lp, ratio)
        } catch (_: Exception) {
        }
        window.attributes = lp
        if (surfaceReady) {
            try {
                surfaceView.holder.surface.setFrameRate(targetHz.toFloat(), Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            } catch (_: Exception) {
            }
        }
    }

    private fun applySurfacePadding() {
        val topPad = if (layoutMode == Protocol.LAYOUT_NOTCH_SAFE) safeInsetTopPx else 0
        val lp = surfaceView.layoutParams as FrameLayout.LayoutParams
        if (lp.topMargin != topPad) {
            lp.topMargin = topPad
            surfaceView.layoutParams = lp
        }
    }

    private fun enterImmersiveMode() {
        window.setDecorFitsSystemWindows(false)
        window.insetsController?.let { c ->
            c.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
            c.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }

    private fun readClientCaps(): StreamClient.ClientCaps {
        val bounds = windowManager.currentWindowMetrics.bounds
        val metrics = resources.displayMetrics
        val disp = display
        val maxHz = if (disp != null) {
            StreamClient.pickMaxRefreshHz(disp)
        } else 120
        val hdrMask = if (disp != null) StreamClient.buildHdrMask(disp) else 0
        val cutout = windowManager.currentWindowMetrics.windowInsets.displayCutout
        val topInset = cutout?.safeInsetTop ?: safeInsetTopPx
        return StreamClient.ClientCaps(
            width = bounds.width(),
            height = bounds.height(),
            safeTop = topInset,
            safeBottom = cutout?.safeInsetBottom ?: 0,
            safeLeft = cutout?.safeInsetLeft ?: 0,
            safeRight = cutout?.safeInsetRight ?: 0,
            dpiX = metrics.xdpi.toInt(),
            dpiY = metrics.ydpi.toInt(),
            maxRefreshHz = maxHz,
            hdrMask = hdrMask,
            peakNits = peakNits,
            maxFallNits = maxFallNits,
        )
    }

    private fun loadPrefs() {
        layoutMode = prefs.getInt("layoutMode", Protocol.LAYOUT_FULL_BLEED.toInt()).toByte()
        targetHz = prefs.getInt("targetHz", 120)
        hdrMode = prefs.getInt("hdrMode", Protocol.HDR_MODE_SDR)
        peakNits = prefs.getInt("peakNits", 1000).coerceIn(300, 1600)
        maxFallNits = prefs.getInt("maxFallNits", 600).coerceIn(200, 900)
        sdrWhiteNits = prefs.getInt("sdrWhiteNits", 200).coerceIn(80, 400)
        audioMode = prefs.getInt("audioMode", Protocol.AUDIO_OFF.toInt()).toByte()
        audioFormat = prefs.getInt("audioFormat", Protocol.AUDIO_FMT_OPUS.toInt()).toByte()
        inputMode = prefs.getInt("inputMode", Protocol.INPUT_OFF.toInt()).toByte()
        gameGuardEnabled = prefs.getBoolean("gameGuard", true)
    }

    private fun savePrefs() {
        prefs.edit()
            .putInt("layoutMode", layoutMode.toInt())
            .putInt("targetHz", targetHz)
            .putInt("hdrMode", hdrMode)
            .putInt("peakNits", peakNits)
            .putInt("maxFallNits", maxFallNits)
            .putInt("sdrWhiteNits", sdrWhiteNits)
            .putInt("audioMode", audioMode.toInt())
            .putInt("audioFormat", audioFormat.toInt())
            .putInt("inputMode", inputMode.toInt())
            .putBoolean("gameGuard", gameGuardEnabled)
            .apply()
    }

    // UI Helpers
    private fun card(): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        background = roundRect(Color.parseColor("#161B22"), 16f, Color.parseColor("#30363D"))
        setPadding(dp(16), dp(14), dp(16), dp(14))
    }

    private fun sectionTitle(text: String): TextView = TextView(this).apply {
        this.text = text
        textSize = 14f
        typeface = Typeface.DEFAULT_BOLD
        setTextColor(Color.WHITE)
        setPadding(0, 0, 0, dp(10))
    }

    private fun hRow(topMarginDp: Int = 0): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        if (topMarginDp > 0) setPadding(0, dp(topMarginDp), 0, 0)
    }

    private fun chipBtn(label: String, onClick: () -> Unit): Button = Button(this).apply {
        text = label
        textSize = 12f
        isAllCaps = false
        setPadding(dp(8), dp(6), dp(8), dp(6))
        minHeight = dp(38)
        setOnClickListener { onClick() }
    }

    private fun primaryBtn(label: String, onClick: () -> Unit): Button = Button(this).apply {
        text = label
        textSize = 14f
        isAllCaps = false
        setTextColor(Color.WHITE)
        background = roundRect(Color.parseColor("#2563EB"), 12f, Color.parseColor("#60A5FA"))
        minHeight = dp(46)
        setOnClickListener { onClick() }
    }

    private fun secondaryBtn(label: String, onClick: () -> Unit): Button = Button(this).apply {
        text = label
        textSize = 13f
        isAllCaps = false
        setTextColor(Color.parseColor("#E6EDF3"))
        background = roundRect(Color.parseColor("#21262D"), 12f, Color.parseColor("#30363D"))
        minHeight = dp(42)
        setOnClickListener { onClick() }
    }

    private fun sliderRow(
        label: String,
        minVal: Int,
        maxVal: Int,
        current: Int,
        onCommit: (Int) -> Unit,
    ): Triple<LinearLayout, SeekBar, TextView> {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(8), 0, 0)
        }
        val lbl = TextView(this).apply {
            text = label
            textSize = 12f
            setTextColor(Color.parseColor("#C9D1D9"))
            layoutParams = LinearLayout.LayoutParams(dp(92), LinearLayout.LayoutParams.WRAP_CONTENT)
        }
        val valText = TextView(this).apply {
            text = "$current nit"
            textSize = 12f
            gravity = Gravity.END
            setTextColor(Color.parseColor("#60A5FA"))
            layoutParams = LinearLayout.LayoutParams(dp(64), LinearLayout.LayoutParams.WRAP_CONTENT)
        }
        val seek = SeekBar(this).apply {
            max = maxVal - minVal
            progress = (current - minVal).coerceIn(0, max)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(sb: SeekBar?, p: Int, fromUser: Boolean) {
                    valText.text = "${minVal + p} nit"
                }
                override fun onStartTrackingTouch(sb: SeekBar?) {}
                override fun onStopTrackingTouch(sb: SeekBar?) {
                    onCommit(minVal + (sb?.progress ?: 0))
                }
            })
        }
        row.addView(lbl)
        row.addView(seek)
        row.addView(valText)
        return Triple(row, seek, valText)
    }

    private fun roundRect(fill: Int, radiusDp: Float, stroke: Int): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(radiusDp.toInt()).toFloat()
        setColor(fill)
        setStroke(dp(1), stroke)
    }

    private fun chipLp(): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            rightMargin = dp(6)
        }

    private fun lpMarginBottom(mbDp: Int): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT).apply {
            bottomMargin = dp(mbDp)
        }

    private fun matchParent(): FrameLayout.LayoutParams =
        FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT)

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()

    private fun triggerAutoConnect(forceRestart: Boolean) {
        if (!surfaceReady) {
            pendingAutoConnect = true
            return
        }
        pendingAutoConnect = false
        autoConnectRetriesLeft = 4
        val c = client ?: return
        if (forceRestart && c.isRunning()) {
            c.stop()
            uiHandler.postDelayed({
                if (surfaceReady && !isConnected) {
                    c.start()
                    connectBtn.text = "断开连接"
                }
            }, 150)
        } else if (!c.isRunning()) {
            c.start()
            connectBtn.text = "断开连接"
        }
    }

    private fun refreshUpdateButton() {
        if (!::updateBtn.isInitialized) return
        val f = File(getExternalFilesDir(null), "update.apk")
        val installedTime = try {
            packageManager.getPackageInfo(packageName, 0).lastUpdateTime
        } catch (_: Exception) {
            0L
        }
        val hasNewer = f.exists() && f.length() > 100_000L && f.lastModified() > installedTime
        if (hasNewer) {
            val mb = f.length() / (1024.0 * 1024.0)
            updateBtn.text = String.format("安装已推送更新 (%.1f MB)", mb)
            updateBtn.background = roundRect(Color.parseColor("#059669"), 12f, Color.parseColor("#34D399"))
            updateBtn.setTextColor(Color.WHITE)
        } else {
            updateBtn.text = "检查本地更新"
            updateBtn.background = roundRect(Color.parseColor("#21262D"), 12f, Color.parseColor("#30363D"))
            updateBtn.setTextColor(Color.parseColor("#E6EDF3"))
        }
    }

    private fun installPushedUpdate() {
        val f = File(getExternalFilesDir(null), "update.apk")
        if (!f.exists() || f.length() <= 100_000L) {
            statusBadge.text = "未检测到更新包，请先在电脑端点击「安装/推送 APK」"
            return
        }
        if (!packageManager.canRequestPackageInstalls()) {
            statusBadge.text = "首次应用内更新请先允许『安装未知应用』，返回后再点一次更新"
            val permIntent = Intent(
                Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:$packageName"),
            )
            startActivity(permIntent)
            return
        }
        val installIntent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(ApkUpdateProvider.UPDATE_URI, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        try {
            startActivity(installIntent)
        } catch (e: Exception) {
            statusBadge.text = "调起更新安装器失败: ${e.message ?: e.javaClass.simpleName}"
        }
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        setIntent(intent)
        if (intent?.getBooleanExtra("check_update", false) == true) {
            controlOverlay.visibility = View.VISIBLE
            floatingPill.visibility = View.GONE
            refreshUpdateButton()
            installPushedUpdate()
        } else if (intent?.getBooleanExtra("auto_connect", false) == true) {
            triggerAutoConnect(forceRestart = true)
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        surfaceReady = true
        applyDisplayWindowSettings()
        if (pendingAutoConnect) {
            triggerAutoConnect(forceRestart = false)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        surfaceReady = true
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceReady = false
        client?.stop()
        connectBtn.text = "连接电脑"
    }

    override fun onResume() {
        super.onResume()
        enterImmersiveMode()
        refreshUpdateButton()
    }

    override fun onDestroy() {
        client?.stop()
        super.onDestroy()
    }
}
