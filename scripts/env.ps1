# PadDisplay Local Toolchain Environment (PowerShell 5.1)
# Explicitly clears proxy variables so all downloads/builds stay on China domestic mirrors.

$proxyVars = @("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "http_proxy", "https_proxy", "all_proxy")
foreach ($v in $proxyVars) {
    Remove-Item -Path ("Env:{0}" -f $v) -ErrorAction SilentlyContinue
}

$env:JAVA_HOME = "D:\tool\jdk-17"
$env:ANDROID_HOME = "D:\tool\android-sdk"
$env:ANDROID_SDK_ROOT = "D:\tool\android-sdk"

$prependPaths = @(
    "D:\tool\jdk-17\bin",
    "D:\tool\android-sdk\platform-tools",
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

Write-Output "PadDisplay env configured: proxy cleared, JAVA_HOME=$env:JAVA_HOME, ANDROID_SDK_ROOT=$env:ANDROID_SDK_ROOT"
