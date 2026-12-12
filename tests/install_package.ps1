# Run against a CMake stage configured with REPLAY_FFMPEG_DIR.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageDir,
    [Parameter(Mandatory)][string]$ScratchDir
)
$ErrorActionPreference = 'Stop'
$destination = Join-Path $ScratchDir ([guid]::NewGuid().ToString())
$installer = Join-Path $PSScriptRoot '../tools/install.ps1'
$required = @('ReplayEditor.dll', 'ReplayEditor/ffmpeg/ffmpeg.exe')
$required += @('LICENSE','NOTICE.md','THIRD_PARTY_NOTICES.md','FreeCamera.md','LICENSE.txt') |
    ForEach-Object { "ReplayEditor/licenses/$_" }
foreach ($file in $required) {
    if (!(Test-Path -LiteralPath (Join-Path $PackageDir $file) -PathType Leaf)) {
        throw "Missing staged file $file"
    }
}
& $installer -PackageDir $PackageDir -ModsDir $destination
$root = (Resolve-Path -LiteralPath $PackageDir).Path
foreach ($file in Get-ChildItem -LiteralPath $root -File -Recurse) {
    $relative = $file.FullName.Substring($root.Length + 1)
    $installed = Join-Path $destination $relative
    if ((Get-FileHash -LiteralPath $installed).Hash -ne (Get-FileHash -LiteralPath $file.FullName).Hash) {
        throw "Install mismatch for $relative"
    }
}
Push-Location $destination
try {
    & '.\ReplayEditor\ffmpeg\ffmpeg.exe' -version | Select-Object -First 1 | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Installed encoder failed to start' }
} finally { Pop-Location }
& $installer -Uninstall -ModsDir $destination
if (Get-ChildItem -LiteralPath $destination -Recurse -File) { throw 'Uninstall left package files behind' }
