# Virtual Display Ultra Frontend Launcher (PowerShell 5.1)
# NOTE: Exit conflicting ADB-based screen apps before running ADB install/connect.

param(
    [switch]$InstallApk,
    [switch]$CliMode,
    [int]$Output = -1,
    [ValidateSet("hevc", "h264")]
    [string]$Codec = "hevc",
    [int]$Bitrate = 100,
    [int]$Fps = 120,
    [ValidateSet("full", "notch-safe")]
    [string]$Layout = "full",
    [switch]$NoAdb
)

$ErrorActionPreference = "Continue"
$repoRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot "env.ps1")

function Find-AdbExe {
    param([string]$Root)
    $candidates = @(
        (Join-Path $Root "adb.exe"),
        (Join-Path $Root "platform-tools\adb.exe")
    )
    if ($env:ANDROID_HOME) { $candidates += (Join-Path $env:ANDROID_HOME "platform-tools\adb.exe") }
    if ($env:ANDROID_SDK_ROOT) { $candidates += (Join-Path $env:ANDROID_SDK_ROOT "platform-tools\adb.exe") }
    $candidates += "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
    foreach ($c in $candidates) {
        if ($c -and (Test-Path $c)) { return $c }
    }
    $cmd = Get-Command adb -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

$adbExe = Find-AdbExe -Root $repoRoot
$guiExe = if (Test-Path (Join-Path $repoRoot "pc\build\Release\VirtualDisplayUltra.exe")) {
    Join-Path $repoRoot "pc\build\Release\VirtualDisplayUltra.exe"
} else {
    Join-Path $repoRoot "pc\build\VirtualDisplayUltra.exe"
}
$cliExe = if (Test-Path (Join-Path $repoRoot "pc\build\Release\vdu_host.exe")) {
    Join-Path $repoRoot "pc\build\Release\vdu_host.exe"
} else {
    Join-Path $repoRoot "pc\build\vdu_host.exe"
}
$apkRelease = Join-Path $repoRoot "android\app\build\outputs\apk\release\app-release.apk"
$apkDebug = Join-Path $repoRoot "android\app\build\outputs\apk\debug\app-debug.apk"
$apkPath = if (Test-Path $apkRelease) { $apkRelease } else { $apkDebug }

if ($InstallApk) {
    if (-not $adbExe -or -not (Test-Path $adbExe)) {
        Write-Error "ADB not found. Place adb.exe in repo root, add to PATH, or set ANDROID_HOME."
        exit 1
    }
    if (-not (Test-Path $apkPath)) {
        Write-Error "Android APK not found: $apkPath"
        exit 1
    }
    Write-Output "Attempting adb install to connected Android device..."
    $installOut = & $adbExe install -r $apkPath 2>&1 | Out-String
    Write-Output $installOut
    if ($LASTEXITCODE -eq 0 -and $installOut -match "Success") {
        Write-Output "APK installed successfully! Launching Virtual Display Ultra..."
        & $adbExe shell am start -n "com.paddisplay.client/.MainActivity"
    } elseif ($installOut -match "INSTALL_FAILED_USER_RESTRICTED") {
        Write-Output "------------------------------------------------------------"
        Write-Output "检测到澎湃 OS 拦截了 USB 直接安装 (INSTALL_FAILED_USER_RESTRICTED)。"
        Write-Output "正在自动推送更新包至平板 App 内部与 Download 目录..."
        & $adbExe shell "mkdir -p /sdcard/Android/data/com.paddisplay.client/files" | Out-Null
        & $adbExe push $apkPath "/sdcard/Android/data/com.paddisplay.client/files/update.apk"
        & $adbExe push $apkPath "/sdcard/Download/VirtualDisplayUltra.apk"
        & $adbExe shell "input keyevent KEYCODE_WAKEUP" | Out-Null
        & $adbExe shell am start -n "com.paddisplay.client/.MainActivity" --ez check_update true | Out-Null
        Write-Output ""
        Write-Output "更新包已推送并唤起平板 App：直接在 Virtual Display Ultra 内点击『安装已推送更新』即可！"
        Write-Output "（如当前平板还是老版本 App，先从「文件管理 -> Download」最后手动装一次 VirtualDisplayUltra.apk。）"
        Write-Output "------------------------------------------------------------"
    } else {
        Write-Error "APK install failed (exit code $LASTEXITCODE)."
        exit $LASTEXITCODE
    }
}

if (-not $CliMode) {
    if (-not (Test-Path $guiExe)) {
        Write-Error "GUI binary not found: $guiExe"
        exit 1
    }
    Write-Output "Launching Windows Frontend: $guiExe"
    Start-Process -FilePath $guiExe
    exit 0
}

if (-not (Test-Path $cliExe)) {
    Write-Error "CLI binary not found: $cliExe"
    exit 1
}

$hostArgs = @("--codec", $Codec, "--bitrate", "$Bitrate", "--fps", "$Fps", "--layout", $Layout)
if ($Output -ge 0) { $hostArgs += @("--output", "$Output") }
if ($NoAdb) { $hostArgs += "--no-adb" }
& $cliExe @hostArgs
exit $LASTEXITCODE
