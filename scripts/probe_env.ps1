# PadDisplay Read-Only Environment & Device Probe (PowerShell 5.1)
# Usage:
#   Local PC probe only (default, does not touch ADB):
#     powershell -ExecutionPolicy Bypass -File .\scripts\probe_env.ps1
#   Include read-only Android tablet ADB probe:
#     powershell -ExecutionPolicy Bypass -File .\scripts\probe_env.ps1 -ProbeDevice

param(
    [switch]$ProbeDevice
)

$ErrorActionPreference = "Continue"

Write-Output "=== [1] OS & GPU ==="
$os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
if ($os) {
    Write-Output ("OS: {0} | Version: {1} | Build: {2}" -f $os.Caption, $os.Version, $os.BuildNumber)
}
$gpus = Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue
foreach ($g in $gpus) {
    Write-Output ("GPU: {0} | Driver: {1}" -f $g.Name, $g.DriverVersion)
}

Write-Output ""
Write-Output "=== [2] ANTI-CHEAT SECURITY POSTURE (READ-ONLY) ==="
try {
    $sb = Confirm-SecureBootUEFI -ErrorAction Stop
    Write-Output ("SecureBoot: {0}" -f $sb)
} catch {
    Write-Output ("SecureBoot: Unavailable ({0})" -f $_.Exception.Message)
}
$bcd = bcdedit /enum "{current}" 2>$null
if ($bcd) {
    $tsLine = $bcd | Select-String -Pattern "testsigning" | Select-Object -First 1
    if ($tsLine) {
        Write-Output ("bcdedit: {0}" -f $tsLine.Line.Trim())
    } else {
        Write-Output "bcdedit: testsigning not explicitly set (default OFF)"
    }
} else {
    Write-Output "bcdedit: Requires elevation to query (no changes made)"
}

Write-Output ""
Write-Output "=== [3] VIRTUAL DISPLAY DRIVERS ==="
$vdds = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.FriendlyName -match "Virtual Display|SuperDisplay|GameViewer|SudoVDA|Parsec Virtual"
}
if ($vdds) {
    foreach ($d in $vdds) {
        Write-Output ("[{0}] {1} ({2}) | {3}" -f $d.Status, $d.FriendlyName, $d.Problem, $d.InstanceId)
    }
} else {
    Write-Output "No virtual display devices detected."
}

Write-Output ""
Write-Output "=== [4] DEV TOOLCHAIN ==="
$tools = @("cl", "cmake", "ninja", "clang", "rustc", "cargo", "javac", "gradle", "adb", "git", "python")
foreach ($t in $tools) {
    $cmd = Get-Command $t -ErrorAction SilentlyContinue
    if ($cmd) {
        Write-Output ("{0,-8}: {1}" -f $t, $cmd.Source)
    } else {
        Write-Output ("{0,-8}: NOT_FOUND" -f $t)
    }
}

$checkDirs = @(
    (Join-Path $env:LOCALAPPDATA "Android\Sdk"),
    "C:\Program Files\Microsoft Visual Studio",
    "C:\Program Files (x86)\Microsoft Visual Studio\Installer"
)
if ($env:ANDROID_HOME) { $checkDirs = @($env:ANDROID_HOME) + $checkDirs }
if ($env:JAVA_HOME) { $checkDirs = @($env:JAVA_HOME) + $checkDirs }
foreach ($dir in $checkDirs) {
    if (Test-Path $dir) {
        Write-Output ("DIR EXISTS: {0}" -f $dir)
    } else {
        Write-Output ("DIR MISSING: {0}" -f $dir)
    }
}

if (-not $ProbeDevice) {
    Write-Output ""
    Write-Output "=== [5] ANDROID DEVICE PROBE ==="
    Write-Output "Skipped (pass -ProbeDevice to query connected Android device via read-only ADB)."
    exit 0
}

Write-Output ""
Write-Output "=== [5] ANDROID DEVICE PROBE (READ-ONLY ADB) ==="
$repoRoot = Split-Path -Parent $PSScriptRoot
$adbPath = $null
$adbCandidates = @(
    (Join-Path $repoRoot "adb.exe"),
    (Join-Path $repoRoot "platform-tools\adb.exe"),
    (Join-Path $env:LOCALAPPDATA "Android\Sdk\platform-tools\adb.exe")
)
if ($env:ANDROID_HOME) { $adbCandidates = @((Join-Path $env:ANDROID_HOME "platform-tools\adb.exe")) + $adbCandidates }
if ($env:ANDROID_SDK_ROOT) { $adbCandidates = @((Join-Path $env:ANDROID_SDK_ROOT "platform-tools\adb.exe")) + $adbCandidates }
foreach ($c in $adbCandidates) {
    if ($c -and (Test-Path $c)) { $adbPath = $c; break }
}
if (-not $adbPath) {
    $adbCmd = Get-Command "adb" -ErrorAction SilentlyContinue
    if ($adbCmd) { $adbPath = $adbCmd.Source }
}

if (-not $adbPath) {
    Write-Output "ADB not found. Place adb.exe beside repo root, add to PATH, or set ANDROID_HOME."
    exit 1
}

Write-Output ("Using ADB: {0}" -f $adbPath)
$devicesOut = & $adbPath devices -l
$devicesOut | ForEach-Object { Write-Output $_ }

$hasDevice = $false
foreach ($line in $devicesOut) {
    if ($line -match "\s+device\s+") {
        $hasDevice = $true
        break
    }
}
if (-not $hasDevice) {
    Write-Output "No authorized Android device detected."
    exit 0
}

Write-Output ""
Write-Output "--- Device Identity ---"
Write-Output ("Model   : {0}" -f (& $adbPath shell getprop ro.product.model))
Write-Output ("Device  : {0}" -f (& $adbPath shell getprop ro.product.device))
Write-Output ("Android : {0} (SDK {1})" -f (& $adbPath shell getprop ro.build.version.release), (& $adbPath shell getprop ro.build.version.sdk))
Write-Output ("HyperOS : {0}" -f (& $adbPath shell getprop ro.mi.os.version.name))

Write-Output ""
Write-Output "--- Resolution & Density ---"
& $adbPath shell wm size
& $adbPath shell wm density

Write-Output ""
Write-Output "--- Display Modes, HDR Capabilities & Cutout ---"
$dispDump = & $adbPath shell dumpsys display
$dispDump | Select-String -Pattern "mBaseDisplayInfo|hdrCapabilities|supportedHdrTypes|DisplayCutout|safeInsets|desiredMaxLuminance|frameRate" | Select-Object -First 40 | ForEach-Object { Write-Output $_.Line.Trim() }

Write-Output ""
Write-Output "--- Hardware Video Decoders (HEVC / AV1) ---"
$codecDump = & $adbPath shell dumpsys media.player
if (-not $codecDump) {
    $codecDump = & $adbPath shell dumpsys media.codec
}
$codecDump | Select-String -Pattern "hevc|av01|av1|video/hevc|video/av01|low-latency|Main10" | Select-Object -First 50 | ForEach-Object { Write-Output $_.Line.Trim() }

Write-Output ""
Write-Output "--- USB Link Speed Hint ---"
& $adbPath shell "cat /sys/class/udc/*/current_speed 2>/dev/null || echo unknown"
exit 0
