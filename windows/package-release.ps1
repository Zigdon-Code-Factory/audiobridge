param(
    [string]$Version = '0.4.0',
    [string]$BuildDirectory = (Join-Path $PSScriptRoot 'build/call-models/Release'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'build/release-artifacts/v0.4.0'),
    [string]$VisualStudioDirectory = '',
    [string]$DependencyDirectory = (Join-Path $PSScriptRoot 'build/_deps')
)
$ErrorActionPreference = 'Stop'
$repository = Split-Path $PSScriptRoot -Parent
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$desktopVersion = (Get-Item -LiteralPath (Join-Path $build 'audiobridge-server.exe')).VersionInfo.ProductVersion
$androidMetadata = Get-Content -LiteralPath (Join-Path $repository 'flutter_app/build/app/outputs/apk/release/output-metadata.json') -Raw | ConvertFrom-Json
if ($desktopVersion -ne $Version -or $androidMetadata.elements[0].versionName -ne $Version) {
    throw 'Build versions do not match the requested release. Rebuild both platforms first.'
}
$output = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw 'Use a fresh output directory to avoid mixing release artifacts.' }
$stage = Join-Path $output 'windows'
New-Item -ItemType Directory -Path $stage -Force | Out-Null
$runtimeFiles = @('audiobridge-server.exe', 'audiobridge-updater.exe', 'onnxruntime.dll',
    'onnxruntime_providers_shared.dll', 'DirectML.dll',
    'voice-models/deepfilternet3_streaming.onnx', 'voice-models/fastenhancer_l.onnx',
    'voice-models/fastenhancer_zoom_ft_v5.onnx', 'voice-models/fastenhancer_zoom_ft_v5_dml.onnx',
    'voice-models/garble_v6_distilled_streaming.onnx',
    'voice-models/dpdfnet8_48khz_hr.onnx', 'voice-models/silero_vad.onnx')
if (Test-Path -LiteralPath (Join-Path $build 'voice-models/inworld_realtime_fp16.onnx')) {
    $runtimeFiles += 'voice-models/inworld_realtime_fp16.onnx'
}
foreach ($relative in $runtimeFiles) {
    $destination = Join-Path $stage $relative
    New-Item -ItemType Directory -Path (Split-Path $destination) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $build $relative) -Destination $destination
}
$licenses = Join-Path $stage 'licenses'
New-Item -ItemType Directory -Path $licenses -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $build 'licenses/onnxruntime') -Destination $licenses -Recurse
if (Test-Path -LiteralPath (Join-Path $build 'licenses/directml')) {
    Copy-Item -LiteralPath (Join-Path $build 'licenses/directml') -Destination $licenses -Recurse
}
Copy-Item -LiteralPath (Join-Path $build 'voice-models/licenses') -Destination (Join-Path $licenses 'voice-models') -Recurse
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'models/openal-tiny-notice.txt') -Destination (Join-Path $licenses 'voice-models')
$dependencies = @{
    opus = 'opus-src/COPYING'
    mbedtls = 'mbedtls-src/LICENSE'
    webview = 'webview-src/LICENSE'
    vigemclient = 'vigemclient-src/LICENSE'
}
foreach ($name in $dependencies.Keys) {
    $destination = Join-Path $licenses $name
    New-Item -ItemType Directory -Path $destination -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $DependencyDirectory $dependencies[$name]) -Destination (Join-Path $destination 'LICENSE')
}
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$visualStudio = $VisualStudioDirectory
if (!$visualStudio) { $visualStudio = & $vswhere -latest -products '*' -property installationPath }
if (!$visualStudio) { throw 'Specify -VisualStudioDirectory when Build Tools is not registered with vswhere.' }
$redistRoot = Join-Path $visualStudio 'VC/Redist/MSVC'
$redist = Get-ChildItem -LiteralPath $redistRoot -Directory | Where-Object Name -Match '^\d+\.\d+' | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
foreach ($name in @('msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) {
    Copy-Item -LiteralPath (Join-Path $redist.FullName "x64/Microsoft.VC143.CRT/$name") -Destination (Join-Path $stage $name)
}
Copy-Item -LiteralPath (Join-Path $repository 'RELEASE_NOTES.md') -Destination (Join-Path $stage 'README.md')
Copy-Item -LiteralPath (Join-Path $repository 'UPDATING.md') -Destination $stage
foreach ($name in @('VOICE_EFFECTS.md', 'DEVICE_PERMISSIONS.md')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $stage
}
$archive = Join-Path $output 'AudioBridge-Server-Windows-x64.zip'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open($archive, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in Get-ChildItem -LiteralPath $stage -File -Recurse) {
        $relative = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $file.FullName, $relative, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
} finally { $zip.Dispose() }
$apk = Join-Path $output 'AudioBridge-Client-Android.apk'
$legacyApk = Join-Path $output 'AudioBridge-Android.apk'
Copy-Item -LiteralPath (Join-Path $repository 'flutter_app/build/app/outputs/flutter-apk/app-release.apk') -Destination $apk
# Keep a legacy-named copy so Android 0.3.0 in-app updaters can upgrade seamlessly to 0.3.1+.
Copy-Item -LiteralPath $apk -Destination $legacyApk
$checksums = foreach ($file in @($archive, $apk, $legacyApk)) {
    $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $([IO.Path]::GetFileName($file))"
}
[IO.File]::WriteAllLines((Join-Path $output 'SHA256SUMS.txt'), $checksums, [Text.Encoding]::ASCII)
$allArchive = Join-Path $output "AudioBridge-$Version-All.zip"
$allZip = [IO.Compression.ZipFile]::Open($allArchive, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in @($archive, $apk, (Join-Path $output 'SHA256SUMS.txt'))) {
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($allZip, $file, [IO.Path]::GetFileName($file), [IO.Compression.CompressionLevel]::NoCompression) | Out-Null
    }
    [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($allZip, (Join-Path $repository 'RELEASE_NOTES.md'), 'README.md', [IO.Compression.CompressionLevel]::Optimal) | Out-Null
} finally { $allZip.Dispose() }
$allHash = (Get-FileHash -LiteralPath $allArchive -Algorithm SHA256).Hash.ToLowerInvariant()
[IO.File]::AppendAllText((Join-Path $output 'SHA256SUMS.txt'), "$allHash  $([IO.Path]::GetFileName($allArchive))" + [Environment]::NewLine, [Text.Encoding]::ASCII)
Write-Output "AudioBridge $Version release artifacts: $output"
