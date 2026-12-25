# PadDisplay Virtual Display Driver (v25.7.23 SignPath Signed) Clean Installer
# Copies the verified official VirtualDisplayDriver v25.7.23 (bit-for-bit identical SignPath-signed MttVDD.dll)
# into C:\VirtualDisplayDriver so PadDisplay is completely independent of Heybox (XhhCtrlSuperScreen),
# writes clean Xiaomi Pad 7 Ultra resolutions (3200x2136 / 3200x2092 / 2136x3200 @ 120/90/60 Hz),
# ensures SDR10bit and HDRPlus are NEVER enabled simultaneously, and restarts ROOT\DISPLAY\0002.
#
# Run as Administrator:
#   powershell -ExecutionPolicy Bypass -File .\scripts\install_vdd.ps1 [-EnableHdr]

param(
    [switch]$EnableHdr,
    [switch]$EnableLogging
)

$ErrorActionPreference = "Stop"

# Verify elevation
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Error "Please run this script as Administrator."
    exit 1
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$srcDir = Join-Path $repoRoot "third_party\vdd\driver_only\VirtualDisplayDriver"
$dstDir = "C:\VirtualDisplayDriver"

if (-not (Test-Path (Join-Path $srcDir "MttVDD.inf"))) {
    Write-Error "Signed MttVDD driver files not found at $srcDir. Please download VirtualDisplayDriver-x64.Driver.Only.zip from https://github.com/VirtualDrivers/Virtual-Display-Driver/releases and extract MttVDD.* there (or use the official installer to create Root\MttVDD first)."
    exit 1
}

New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
foreach ($f in @("mttvdd.cat", "MttVDD.dll", "MttVDD.inf")) {
    Copy-Item -Path (Join-Path $srcDir $f) -Destination (Join-Path $dstDir $f) -Force
}

# Write clean XML with official formatting and mutually exclusive SDR10bit / HDRPlus.
$sdr10 = "false"
$hdrPlus = if ($EnableHdr) { "true" } else { "false" }
$logStr = if ($EnableLogging) { "true" } else { "false" }

$xml = @"
<?xml version='1.0' encoding='utf-8'?>
<vdd_settings>
    <monitors>
        <count>1</count>
    </monitors>
    <gpu>
        <friendlyname>default</friendlyname>
    </gpu>
    <global>
        <g_refresh_rate>60</g_refresh_rate>
        <g_refresh_rate>90</g_refresh_rate>
        <g_refresh_rate>120</g_refresh_rate>
        <g_refresh_rate>144</g_refresh_rate>
    </global>
    <resolutions>
        <resolution><width>1920</width><height>1080</height><refresh_rate>60</refresh_rate></resolution>
        <resolution><width>2560</width><height>1440</height><refresh_rate>60</refresh_rate></resolution>
        <resolution><width>3200</width><height>2136</height><refresh_rate>120</refresh_rate></resolution>
        <resolution><width>3200</width><height>2092</height><refresh_rate>120</refresh_rate></resolution>
        <resolution><width>2136</width><height>3200</height><refresh_rate>120</refresh_rate></resolution>
    </resolutions>
    <options>
        <CustomEdid>false</CustomEdid>
        <PreventSpoof>false</PreventSpoof>
        <EdidCeaOverride>false</EdidCeaOverride>
        <HardwareCursor>true</HardwareCursor>
        <SDR10bit>$sdr10</SDR10bit>
        <HDRPlus>$hdrPlus</HDRPlus>
        <logging>$logStr</logging>
        <debuglogging>false</debuglogging>
    </options>
</vdd_settings>
"@

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $dstDir "vdd_settings.xml"), $xml, $utf8NoBom)

# Point MttVDD registry path cleanly to C:\VirtualDisplayDriver (independent of XhhCtrlSuperScreen).
$regPath = "HKLM:\SOFTWARE\MikeTheTech\VirtualDisplayDriver"
if (-not (Test-Path $regPath)) {
    New-Item -Path $regPath -Force | Out-Null
}
Set-ItemProperty -Path $regPath -Name "VDDPATH" -Value $dstDir -Type String
Write-Output "Configured $regPath\VDDPATH -> $dstDir (SDR10bit=$sdr10, HDRPlus=$hdrPlus, logging=$logStr)"

# Add/refresh signed INF in DriverStore and restart device node.
& pnputil /add-driver (Join-Path $dstDir "MttVDD.inf") /install
$dev = Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | Where-Object {
    $_.InstanceId -eq "ROOT\DISPLAY\0002" -or $_.FriendlyName -eq "Virtual Display Driver"
} | Select-Object -First 1

if ($dev) {
    Write-Output "Restarting $($dev.InstanceId)..."
    & pnputil /enable-device "$($dev.InstanceId)"
    & pnputil /restart-device "$($dev.InstanceId)"
} else {
    Write-Output "WARNING: ROOT\DISPLAY\0002 device node not found."
}

Start-Sleep -Milliseconds 2500
& DisplaySwitch.exe /extend
Start-Sleep -Milliseconds 1500
Write-Output "=== POST-INSTALL CHECK ==="
Get-PnpDevice -Class Display | Select-Object Status, Problem, FriendlyName, InstanceId | Format-Table -AutoSize
Write-Output "Done! You can also run vdu_host.exe --list to confirm the virtual monitor."
