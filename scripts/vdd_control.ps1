# PadDisplay Virtual Display Driver (MttVDD) Control Script (PowerShell 5.1)
# Safely configures and toggles the already-installed signed user-mode MttVDD driver
# (ROOT\DISPLAY\0002) without installing any unsigned kernel driver or changing Secure Boot.
# IMPORTANT: Preserves exact single-line XML formatting and keeps SDR10bit/HDRPlus FALSE
# on IddCx0102 builds to prevent WUDFHost.exe Event 10111/10120 crashes.

param(
    [ValidateSet("status", "enable", "disable", "configure")]
    [string]$Action = "status",
    [int]$Width = 3200,
    [int]$Height = 2136,
    [int]$Fps = 120,
    [switch]$EnableHdr
)

$ErrorActionPreference = "Continue"

function Get-VddDevice {
    $all = Get-PnpDevice -Class Display -ErrorAction SilentlyContinue
    $dev = $all | Where-Object {
        $_.FriendlyName -eq "Virtual Display Driver" -or $_.FriendlyName -match "MttVDD"
    } | Select-Object -First 1
    if (-not $dev) {
        $dev = $all | Where-Object { $_.InstanceId -eq "ROOT\DISPLAY\0002" } | Select-Object -First 1
    }
    return $dev
}

function Get-VddDir {
    $regPath = "HKLM:\SOFTWARE\MikeTheTech\VirtualDisplayDriver"
    if (Test-Path $regPath) {
        $props = Get-ItemProperty -Path $regPath -ErrorAction SilentlyContinue
        if ($props -and $props.VDDPATH) {
            return $props.VDDPATH
        }
    }
    return "C:\VirtualDisplayDriver"
}

function Test-IddCx110Supported {
    param([string]$VddDir)
    $candidates = @(
        (Join-Path $VddDir "MttVDD.inf"),
        "C:\Windows\INF\oem46.inf"
    )
    foreach ($inf in $candidates) {
        if (Test-Path $inf) {
            $txt = Get-Content -Path $inf -Raw -ErrorAction SilentlyContinue
            if ($txt -and $txt -match "IddCx0110") {
                return $true
            }
        }
    }
    return $false
}

function Write-CleanVddXml {
    param(
        [string]$XmlPath,
        [string]$VddDir,
        [int]$ReqW,
        [int]$ReqH,
        [int]$ReqFps,
        [bool]$RequestHdr
    )
    $bakPath = "$XmlPath.bak"
    if (-not (Test-Path $bakPath) -and (Test-Path $XmlPath)) {
        Copy-Item -Path $XmlPath -Destination $bakPath -Force
        Write-Output "Backed up original config to $bakPath"
    }

    # Parse existing resolutions from backup (cleanest source) or current file.
    $srcPath = if (Test-Path $bakPath) { $bakPath } else { $XmlPath }
    $resKeys = New-Object System.Collections.Generic.HashSet[string]
    $resList = New-Object System.Collections.Generic.List[object]

    function Add-Res($w, $h, $r) {
        $k = "${w}x${h}@${r}"
        if ($resKeys.Add($k)) {
            $resList.Add(@{ W = [int]$w; H = [int]$h; R = [int]$r })
        }
    }

    if (Test-Path $srcPath) {
        $raw = Get-Content -Path $srcPath -Raw -Encoding UTF8 -ErrorAction SilentlyContinue
        if ($raw) {
            foreach ($m in [regex]::Matches($raw, '<width>\s*(\d+)\s*</width>\s*<height>\s*(\d+)\s*</height>\s*<refresh_rate>\s*(\d+)\s*</refresh_rate>')) {
                Add-Res $m.Groups[1].Value $m.Groups[2].Value $m.Groups[3].Value
            }
        }
    }

    # Append Xiaomi Pad 7 Ultra native modes (Full-Bleed, Notch-Safe, Portrait).
    $targets = @(
        @{ W = 3200; H = 2136 },
        @{ W = 3200; H = 2092 },
        @{ W = 2136; H = 3200 }
    )
    if ($ReqW -gt 0 -and $ReqH -gt 0) {
        $targets += @{ W = $ReqW; H = $ReqH }
        $targets += @{ W = $ReqH; H = $ReqW }
    }
    $rates = @(120, 90, 60)
    if ($ReqFps -gt 0 -and ($rates -notcontains $ReqFps)) {
        $rates += $ReqFps
    }
    foreach ($t in $targets) {
        foreach ($r in $rates) {
            Add-Res $t.W $t.H $r
        }
    }

    $supports110 = Test-IddCx110Supported -VddDir $VddDir
    # Official XML note: SDR10bit and HDRPlus conflict if BOTH are true!
    # Keep SDR10bit=false always, and only toggle HDRPlus=true when explicitly requested.
    $hdrStr = if ($RequestHdr) { "true" } else { "false" }

    # Detect v26.x+ nested schema (<colour>/<cursor>/<logging>) vs legacy v25.x flat <options> schema.
    $existingRaw = if (Test-Path $XmlPath) { Get-Content -Path $XmlPath -Raw -Encoding UTF8 -ErrorAction SilentlyContinue } else { "" }
    $useV26Schema = ($existingRaw -and ($existingRaw -match "<colour>"))

    $sb = New-Object System.Text.StringBuilder
    [void]$sb.AppendLine('<?xml version="1.0" encoding="utf-8"?>')
    [void]$sb.AppendLine('<vdd_settings>')
    [void]$sb.AppendLine('  <monitors><count>1</count></monitors>')
    [void]$sb.AppendLine('  <gpu><friendlyname>default</friendlyname></gpu>')
    [void]$sb.AppendLine('  <global><g_refresh_rate>60</g_refresh_rate><g_refresh_rate>90</g_refresh_rate><g_refresh_rate>120</g_refresh_rate><g_refresh_rate>144</g_refresh_rate></global>')
    [void]$sb.AppendLine('  <resolutions>')
    foreach ($item in $resList) {
        [void]$sb.AppendLine(("    <resolution><width>{0}</width><height>{1}</height><refresh_rate>{2}</refresh_rate></resolution>" -f $item.W, $item.H, $item.R))
    }
    [void]$sb.AppendLine('  </resolutions>')
    if ($useV26Schema) {
        [void]$sb.AppendLine('  <logging><SendLogsThroughPipe>true</SendLogsThroughPipe><logging>false</logging><debuglogging>false</debuglogging></logging>')
        [void]$sb.AppendLine(("  <colour><SDR10bit>false</SDR10bit><HDRPlus>{0}</HDRPlus><ColourFormat>RGB</ColourFormat></colour>" -f $hdrStr))
        [void]$sb.AppendLine('  <cursor><HardwareCursor>true</HardwareCursor><CursorMaxX>128</CursorMaxX><CursorMaxY>128</CursorMaxY><AlphaCursorSupport>true</AlphaCursorSupport></cursor>')
    } else {
        [void]$sb.AppendLine('  <options>')
        [void]$sb.AppendLine('    <CustomEdid>false</CustomEdid><PreventSpoof>false</PreventSpoof><EdidCeaOverride>false</EdidCeaOverride>')
        [void]$sb.AppendLine(("    <HardwareCursor>true</HardwareCursor><SDR10bit>false</SDR10bit><HDRPlus>{0}</HDRPlus>" -f $hdrStr))
        [void]$sb.AppendLine('    <logging>false</logging><debuglogging>false</debuglogging>')
        [void]$sb.AppendLine('  </options>')
    }
    [void]$sb.AppendLine('</vdd_settings>')

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($XmlPath, $sb.ToString(), $utf8NoBom)
    Write-Output ("Wrote clean XML to {0} (IddCx0110={1}, SDR10bit=false, HDRPlus={2}, modes={3})" -f $XmlPath, $supports110, $hdrStr, $resList.Count)
}

$dev = Get-VddDevice
$vddDir = Get-VddDir
$xmlPath = Join-Path $vddDir "vdd_settings.xml"
$has3200 = $false
$supports110 = Test-IddCx110Supported -VddDir $vddDir
if (Test-Path $xmlPath) {
    $raw = Get-Content -Path $xmlPath -Raw -ErrorAction SilentlyContinue
    if ($raw -and $raw -match "<width>3200</width>") {
        $has3200 = $true
    }
}

if ($Action -eq "status") {
    $devStatus = if ($dev) { $dev.Status } else { "NOT_FOUND" }
    $devId = if ($dev) { $dev.InstanceId } else { "NONE" }
    $devProb = if ($dev) { $dev.Problem } else { "NONE" }
    $screens = @(Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorID -ErrorAction SilentlyContinue).Count
    Write-Output "VDD_STATUS=$devStatus"
    Write-Output "VDD_PROBLEM=$devProb"
    Write-Output "VDD_INSTANCE=$devId"
    Write-Output "VDD_XML=$xmlPath"
    Write-Output "VDD_IDDCX110=$supports110"
    Write-Output "VDD_HAS_3200X2136=$has3200"
    Write-Output "MONITOR_COUNT=$screens"
    exit 0
}

if (-not $dev) {
    Write-Output "ERROR: Virtual Display Driver (MttVDD) device not found on this PC."
    exit 2
}

$instanceId = $dev.InstanceId

if ($Action -eq "configure") {
    Write-CleanVddXml -XmlPath $xmlPath -VddDir $vddDir -ReqW $Width -ReqH $Height -ReqFps $Fps -RequestHdr ([bool]$EnableHdr)
    exit 0
}

if ($Action -eq "enable") {
    $tStart = (Get-Date).AddSeconds(-2)
    Write-CleanVddXml -XmlPath $xmlPath -VddDir $vddDir -ReqW $Width -ReqH $Height -ReqFps $Fps -RequestHdr ([bool]$EnableHdr)

    if ($dev.Status -eq "OK") {
        Write-Output "Restarting $instanceId to reload clean vdd_settings.xml..."
        & pnputil /restart-device "$instanceId"
    } else {
        Write-Output "Enabling $instanceId..."
        & pnputil /enable-device "$instanceId"
    }

    Start-Sleep -Milliseconds 2500
    & DisplaySwitch.exe /extend
    Start-Sleep -Milliseconds 1500

    $after = Get-VddDevice
    $crashes = @(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-DriverFrameworks-UserMode'; StartTime=$tStart} -ErrorAction SilentlyContinue | Where-Object { $_.Id -eq 10111 -or $_.Id -eq 10120 })
    if ($crashes.Count -gt 0) {
        Write-Output ("WARN: WUDFHost reported {0} crash event(s) during Virtual Display Driver startup!" -f $crashes.Count)
    }
    if ($after -and $after.Status -ne "OK") {
        Write-Output ("WARN: Device status is {0} ({1}). If XhhCtrl (Heybox) is running, please exit Heybox and retry." -f $after.Status, $after.Problem)
        exit 3
    }
    Write-Output "OK: Virtual Display Driver enabled and desktop extended."
    exit 0
}

if ($Action -eq "disable") {
    Write-Output "Disabling $instanceId..."
    & pnputil /disable-device "$instanceId"
    Start-Sleep -Milliseconds 800
    $after = Get-VddDevice
    Write-Output ("VDD_STATUS_AFTER={0}" -f $(if ($after) { $after.Status } else { "NOT_FOUND" }))
    exit 0
}
