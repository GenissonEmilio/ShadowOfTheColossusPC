param(
    [Parameter(Mandatory)][string] $Sdk,
    [Parameter(Mandatory)][string] $Jdk,
    [Parameter(Mandatory)][string] $OutputDirectory,
    [string] $NdkVersion = '28.2.13676358',
    [string] $CMakeVersion = '3.31.6',
    [string] $BuildToolsVersion = '35.0.0',
    [string] $Platform = 'android-36'
)

$ErrorActionPreference = 'Stop'

function Invoke-Tool([string] $Program, [string[]] $Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Program exited with $LASTEXITCODE"
    }
}

$cmake = "$Sdk/cmake/$CMakeVersion/bin/cmake.exe"
$ninja = "$Sdk/cmake/$CMakeVersion/bin/ninja.exe"
$toolchain = "$Sdk/ndk/$NdkVersion/build/cmake/android.toolchain.cmake"
$tools = "$Sdk/build-tools/$BuildToolsVersion"
$output = (New-Item -ItemType Directory -Path $OutputDirectory -Force).FullName

Invoke-Tool $cmake @(
    '-S', $PSScriptRoot, '-B', $output, '-G', 'Ninja',
    "-DCMAKE_MAKE_PROGRAM=$ninja", "-DCMAKE_TOOLCHAIN_FILE=$toolchain",
    '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-28',
    '-DANDROID_STL=c++_static', '-DCMAKE_BUILD_TYPE=Release'
)
Invoke-Tool $cmake @('--build', $output, '--target', 'sotc_android_vulkan_wsi')

$stage = "$output/stage"
New-Item -ItemType Directory -Path "$stage/lib/arm64-v8a" -Force | Out-Null
Copy-Item -LiteralPath "$output/libsotc_android_vulkan_wsi.so" -Destination "$stage/lib/arm64-v8a"
$unsigned = "$output/unsigned.apk"
$aligned = "$output/aligned.apk"
$apk = "$output/sotc-android-vulkan-wsi.apk"
Invoke-Tool "$tools/aapt2.exe" @(
    'link', '-I', "$Sdk/platforms/$Platform/android.jar",
    '--manifest', "$PSScriptRoot/AndroidManifest.xml", '-o', $unsigned
)
Invoke-Tool "$Jdk/bin/jar.exe" @('uf', $unsigned, '-C', $stage, 'lib')
Invoke-Tool "$tools/zipalign.exe" @('-f', '-P', '16', '4', $unsigned, $aligned)

$keystore = "$output/smoke-signing.p12"
if (!(Test-Path -LiteralPath $keystore)) {
    Invoke-Tool "$Jdk/bin/keytool.exe" @(
        '-genkeypair', '-keystore', $keystore, '-storepass', 'android', '-keypass', 'android',
        '-alias', 'smoke', '-keyalg', 'RSA', '-validity', '3650', '-dname', 'CN=SOTC Vulkan WSI Smoke'
    )
}
$signer = "$tools/lib/apksigner.jar"
Invoke-Tool "$Jdk/bin/java.exe" @(
    '-jar', $signer, 'sign', '--ks', $keystore, '--ks-pass', 'pass:android',
    '--key-pass', 'pass:android', '--out', $apk, $aligned
)
Invoke-Tool "$Jdk/bin/java.exe" @('-jar', $signer, 'verify', $apk)
Write-Output $apk
