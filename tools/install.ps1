# Run with the game closed. PackageDir is the staged mods directory.
[CmdletBinding(DefaultParameterSetName='Install')]
param(
    [Parameter(Mandatory, ParameterSetName='Install')][string]$PackageDir,
    [Parameter(Mandatory, ParameterSetName='Remove')][switch]$Uninstall,
    [string]$ModsDir = (Join-Path $env:LOCALAPPDATA 'victory\mods')
)
$ErrorActionPreference = 'Stop'
$mods = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ModsDir)
$receipt = Join-Path $mods 'ReplayEditor.install.json'
# Limit writable paths even if the receipt has been edited.
function Confirm-Entry($entry) {
    if ($entry.path -cnotmatch '\A(?:ReplayEditor\.dll|ReplayEditor/ffmpeg/(?:ffmpeg\.exe|[A-Za-z0-9_+-][A-Za-z0-9_.+-]*\.[dD][lL][lL]|licenses/[A-Za-z0-9_+-][A-Za-z0-9_.+-]*\.txt)|ReplayEditor/lang/[A-Za-z0-9_-]+\.lang|ReplayEditor/licenses/(?:LICENSE(?:\.txt)?|NOTICE\.md|THIRD_PARTY_NOTICES\.md|FreeCamera\.md))\z' -or
        $entry.sha256 -notmatch '\A[0-9a-f]{64}\z') { throw 'Invalid Replay Editor receipt.' }
}
function Get-Digest($path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }

if ($Uninstall) {
    if (![IO.File]::Exists($receipt)) { throw "No installer receipt in $mods." }
    $entries = ConvertFrom-Json -InputObject ([IO.File]::ReadAllText($receipt))
    foreach ($entry in $entries) {
        Confirm-Entry $entry
        $path = Join-Path $mods $entry.path
        if ([IO.File]::Exists($path) -and (Get-Digest $path) -ne $entry.sha256) {
            throw "Installed file has changed. Move it aside before uninstalling: $path"
        }
    }
    foreach ($entry in $entries) { [IO.File]::Delete((Join-Path $mods $entry.path)) }
    [IO.File]::Delete($receipt)
    Write-Output "Uninstalled Replay Editor from $mods."
    return
}

$package = (Get-Item -LiteralPath $PackageDir).FullName
$files = @('ReplayEditor.dll')
$lang = Join-Path $package 'ReplayEditor/lang'
if (Test-Path -LiteralPath $lang) {
    $files += @(Get-ChildItem -LiteralPath $lang -File -Filter '*.lang' | ForEach-Object { "ReplayEditor/lang/$($_.Name)" })
}
$licenses = Join-Path $package 'ReplayEditor/licenses'
if (Test-Path -LiteralPath $licenses) {
    $files += @(Get-ChildItem -LiteralPath $licenses -File | ForEach-Object { "ReplayEditor/licenses/$($_.Name)" })
}
$encoder = Join-Path $package 'ReplayEditor/ffmpeg'
if (Test-Path -LiteralPath $encoder) {
    $files += 'ReplayEditor/ffmpeg/ffmpeg.exe'
    $files += @(Get-ChildItem -LiteralPath $encoder -File -Filter '*.dll' | ForEach-Object { "ReplayEditor/ffmpeg/$($_.Name)" })
    $encoderLicenses = Join-Path $encoder 'licenses'
    if (Test-Path -LiteralPath $encoderLicenses) {
        $files += @(Get-ChildItem -LiteralPath $encoderLicenses -File -Filter '*.txt' | ForEach-Object { "ReplayEditor/ffmpeg/licenses/$($_.Name)" })
    }
}
if (Test-Path -LiteralPath $receipt) { throw 'Uninstall the previous package before installing.' }
$entries = @(foreach ($relative in $files) {
    $entry = [ordered]@{path=$relative; sha256=(Get-Digest (Join-Path $package $relative))}
    Confirm-Entry $entry
    if (Test-Path -LiteralPath (Join-Path $mods $relative)) { throw "Destination already exists: $relative" }
    $entry
})
$created = [Collections.Generic.List[string]]::new()
try {
    foreach ($entry in $entries) {
        $path = Join-Path $mods $entry.path
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        [IO.File]::Copy((Join-Path $package $entry.path), $path, $false)
        $created.Add($path)
        if ((Get-Digest $path) -ne $entry.sha256) { throw "Package changed while installing: $path" }
    }
    $stream = [IO.File]::Open($receipt, 'CreateNew', 'Write', 'None')
    $created.Add($receipt)
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $entries))
        $stream.Write($bytes, 0, $bytes.Length)
    } finally { $stream.Dispose() }
} catch {
    foreach ($path in $created) { [IO.File]::Delete($path) }
    throw
}
Write-Output "Installed Replay Editor in $mods. Enable XIAOHU_MOD_HOST_API=1 for the next offline launch."
