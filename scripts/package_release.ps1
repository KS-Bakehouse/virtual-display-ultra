# Virtual Display Ultra Release Packager (PowerShell 5.1)
param(
    [string]$Version = "v0.5.0"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$distDir = Join-Path $root "dist"
$stageDir = Join-Path $distDir "VirtualDisplayUltra-$Version"
$zipPath = Join-Path $distDir "VirtualDisplayUltra-$Version-win64-android.zip"

$guiExe = if (Test-Path (Join-Path $root "pc\build\Release\VirtualDisplayUltra.exe")) {
    Join-Path $root "pc\build\Release\VirtualDisplayUltra.exe"
} else {
    Join-Path $root "pc\build\VirtualDisplayUltra.exe"
}
$cliExe = if (Test-Path (Join-Path $root "pc\build\Release\vdu_host.exe")) {
    Join-Path $root "pc\build\Release\vdu_host.exe"
} else {
    Join-Path $root "pc\build\vdu_host.exe"
}
$apkRelease = Join-Path $root "android\app\build\outputs\apk\release\app-release.apk"
$apkDebug = Join-Path $root "android\app\build\outputs\apk\debug\app-debug.apk"
$apkFile = if (Test-Path $apkRelease) { $apkRelease } else { $apkDebug }

foreach ($f in @($guiExe, $cliExe, $apkFile)) {
    if (-not (Test-Path $f)) {
        throw "Missing build artifact: $f"
    }
}

if (Test-Path $stageDir) { Remove-Item -Recurse -Force $stageDir }
if (Test-Path $zipPath) { Remove-Item -Force $zipPath }
New-Item -ItemType Directory -Force -Path (Join-Path $stageDir "scripts") | Out-Null

Copy-Item $guiExe (Join-Path $stageDir "VirtualDisplayUltra.exe")
Copy-Item $cliExe (Join-Path $stageDir "vdu_host.exe")
Copy-Item $apkFile (Join-Path $stageDir "VirtualDisplayUltra-$Version.apk")
Copy-Item (Join-Path $root "scripts\install_vdd.ps1") (Join-Path $stageDir "scripts\install_vdd.ps1")
Copy-Item (Join-Path $root "scripts\vdd_control.ps1") (Join-Path $stageDir "scripts\vdd_control.ps1")
Copy-Item (Join-Path $root "README.md") (Join-Path $stageDir "README.md")
Copy-Item (Join-Path $root "LICENSE") (Join-Path $stageDir "LICENSE")

Compress-Archive -Path "$stageDir\*" -DestinationPath $zipPath -CompressionLevel Optimal
Remove-Item -Recurse -Force $stageDir

$sizeMb = [Math]::Round((Get-Item $zipPath).Length / 1MB, 2)
Write-Output "Packaged: $zipPath ($sizeMb MB)"
