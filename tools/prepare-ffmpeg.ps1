# Run in a dedicated PowerShell process from any directory.
[CmdletBinding()]
param([switch]$Plan)
$ErrorActionPreference = 'Stop'
$root = if ($env:REPLAY_VCPKG_ROOT) { $env:REPLAY_VCPKG_ROOT } else { Join-Path $PSScriptRoot '..\build\vcpkg' }
$build = if ($env:REPLAY_THIRDPARTY_BUILD) { $env:REPLAY_THIRDPARTY_BUILD } else { Join-Path $PSScriptRoot '..\build\thirdparty' }
$manifest = Join-Path $PSScriptRoot '..\dependencies\ffmpeg'
$baseline = (Get-Content "$manifest\vcpkg.json" -Raw | ConvertFrom-Json).'builtin-baseline'

function Run([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$program exited with $LASTEXITCODE" }
}

$env:TEMP = "$build\tmp"
$env:TMP = $env:TEMP
$env:VCPKG_DEFAULT_BINARY_CACHE = "$build\binary-cache"
$env:VCPKG_DOWNLOADS = "$build\downloads"
$env:X_VCPKG_REGISTRIES_CACHE = "$build\registries"
$env:LOCALAPPDATA = "$build\local-app-data"
$env:APPDATA = "$build\app-data"
$env:VCPKG_DISABLE_METRICS = '1'
$env:VCPKG_ROOT = $root
foreach ($dir in @($env:TEMP, $env:VCPKG_DEFAULT_BINARY_CACHE, $env:VCPKG_DOWNLOADS,
                    $env:X_VCPKG_REGISTRIES_CACHE, $env:LOCALAPPDATA, $env:APPDATA)) {
    New-Item -ItemType Directory -Force $dir | Out-Null
}
if (!(Test-Path $root)) {
    Run git @('init', $root)
    Run git @('-C', $root, 'fetch', '--depth=1', 'https://github.com/microsoft/vcpkg.git', $baseline)
    Run git @('-C', $root, 'checkout', '--detach', 'FETCH_HEAD')
}
$head = & git -C $root rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $head -ne $baseline) { throw "Expected vcpkg $baseline at $root" }
Run git @('-C', $root, 'diff', '--exit-code', 'HEAD', '--')
Run "$root\bootstrap-vcpkg.bat" @('-disableMetrics')
$arguments = @('install', "--x-manifest-root=$manifest", '--triplet=x64-windows',
    '--host-triplet=x64-windows', "--x-install-root=$build\installed",
    "--x-buildtrees-root=$build\buildtrees", "--x-packages-root=$build\packages")
if ($Plan) { $arguments += '--dry-run' }
Run "$root\vcpkg.exe" $arguments
if ($Plan) { return }

$installed = "$build\installed\x64-windows"
$exe = "$installed\tools\ffmpeg\ffmpeg.exe"
$encoders = & $exe -hide_banner -encoders
if ($LASTEXITCODE -ne 0) { throw "Cannot run $exe with its installed DLLs" }
foreach ($name in @('libx264','libx265','libsvtav1','ffv1','prores_ks','dnxhd','png',
                    'h264_nvenc','hevc_nvenc','av1_nvenc','h264_amf','hevc_amf','av1_amf',
                    'h264_qsv','hevc_qsv','av1_qsv')) {
    if (!($encoders -match "^\s*V\S*\s+$name\s")) { throw "Missing encoder $name" }
}
# A fresh evidence directory prevents stale notices surviving a profile change.
$record = Join-Path "$build\records" ([guid]::NewGuid().ToString())
New-Item -ItemType Directory -Path $record -Force | Out-Null
$lists = Get-ChildItem "$build\installed\vcpkg\info" -Filter '*_x64-windows.list'
if (!$lists) { throw 'Missing installed package inventory' }
foreach ($list in $lists) {
    $name = $list.Name.Split('_')[0]
    $port = Get-Item "$installed\share\$name"
    $copyright = Join-Path $port.FullName 'copyright'
    if (!(Test-Path $copyright -PathType Leaf)) { throw "Missing notice for $($port.Name)" }
    Copy-Item $copyright (Join-Path $record "$($port.Name)-copyright.txt")
    $sbom = Join-Path $port.FullName 'vcpkg.spdx.json'
    if (Test-Path $sbom) { Copy-Item $sbom (Join-Path $record "$($port.Name).spdx.json") }
}
Copy-Item "$build\installed\vcpkg\status","$manifest\vcpkg.json" $record
$encoders | Set-Content "$record\encoders.txt"
& $exe -version | Set-Content "$record\version.txt"
if ($LASTEXITCODE -ne 0) { throw 'Could not record FFmpeg configuration' }
Write-Output "Encoder: $exe"
Write-Output "Release evidence: $record"
