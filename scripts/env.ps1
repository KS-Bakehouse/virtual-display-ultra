# Virtual Display Ultra Local Toolchain Environment (PowerShell 5.1)
# Auto-detects installed JDK / Android SDK / CMake / Ninja without hardcoded machine paths.

if (-not $env:JAVA_HOME) {
    $javaCandidates = @(
        "C:\Program Files\Eclipse Adoptium\jdk-17*",
        "C:\Program Files\Java\jdk-17*",
        "D:\tool\jdk-17"
    )
    foreach ($pat in $javaCandidates) {
        $hit = Get-Item -Path $pat -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { $env:JAVA_HOME = $hit.FullName; break }
    }
}

if (-not $env:ANDROID_HOME) {
    $sdkCandidates = @(
        $env:ANDROID_SDK_ROOT,
        "$env:LOCALAPPDATA\Android\Sdk",
        "D:\tool\android-sdk"
    ) | Where-Object { $_ }
    foreach ($cand in $sdkCandidates) {
        if (Test-Path $cand) {
            $env:ANDROID_HOME = $cand
            $env:ANDROID_SDK_ROOT = $cand
            break
        }
    }
}

$prependPaths = @()
if ($env:JAVA_HOME) { $prependPaths += (Join-Path $env:JAVA_HOME "bin") }
if ($env:ANDROID_HOME) { $prependPaths += (Join-Path $env:ANDROID_HOME "platform-tools") }
$prependPaths += @(
    "D:\tool\vs-buildtools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin",
    "D:\tool\vs-buildtools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
)

$existing = $env:PATH
foreach ($p in $prependPaths) {
    if ((Test-Path $p) -and ($existing -notlike "*$p*")) {
        $existing = "{0};{1}" -f $p, $existing
    }
}
$env:PATH = $existing

Write-Output "VirtualDisplayUltra env configured: JAVA_HOME=$env:JAVA_HOME, ANDROID_SDK_ROOT=$env:ANDROID_SDK_ROOT"
