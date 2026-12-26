<#
.SYNOPSIS
Make the folder "camera-suite" that goes into a release of the host.
.DESCRIPTION
Takes the DLL of a finished build and everything else from the commit it was built from, and writes:
  camera-suite\ReplayEditor.dll, ReplayEditor\lang\*, ReplayEditor\licenses\*   what runs
  camera-suite\suite.txt           version, commit, and the fingerprint of the host API the DLL was built with; the
                                   host loads the suite only if its own header has the same one
  camera-suite\LICENSE, NOTICE.md, THIRD_PARTY_NOTICES.md, README.md
  camera-suite\source\ReplayEditor-<commit>.zip    the source of exactly this DLL (GNU GPL 3, section 6a)
FFmpeg is not in it: the launcher fetches it from its publisher (scripts\get-ffmpeg.ps1 of the host).
.PARAMETER BuildDir
A build folder (its mods\ReplayEditor.dll is taken) of tools\build.cmd at -Commit.
.PARAMETER HostHeader
include\xiaohu_mod_api_v4.h of the host the suite is for. A header whose code differs from ours stops the staging.
.PARAMETER ScanList
As in package.ps1: names that must not ship, one literal per line, "case:" in front for exact capitals.
.EXAMPLE
tools\stage-suite.ps1 -BuildDir E:\build -Commit (git rev-parse HEAD) -HostHeader E:\host\include\xiaohu_mod_api_v4.h -Destination E:\stage\camera-suite
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{40}$')][string]$Commit,
    [Parameter(Mandatory)][string]$HostHeader,
    [Parameter(Mandatory)][string]$Destination,
    [string]$ScanList = '',
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$DllSha256
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot

# FNV-1a (32 bits) of a header's code, without comments and white space: the host's camera_suite.rs reckons the same.
function Get-HeaderFingerprint([string]$Text) {
    $code = [regex]::Replace($Text, '(?s)/\*.*?(?:\*/|\z)|//[^\n]*', '')
    [uint64]$h = 2166136261
    foreach ($b in [Text.Encoding]::UTF8.GetBytes($code)) {
        if ($b -gt 32) { $h = (($h -bxor $b) * [uint64]16777619) -band [uint64]4294967295 }
    }
    return $h.ToString('x8')
}

if (Test-Path -LiteralPath $Destination) { throw "There is something at $Destination already." }
$dll = Join-Path $BuildDir 'mods\ReplayEditor.dll'
if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) { throw "No $dll" }
$dllHash = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash
if ($DllSha256 -and $dllHash -ne $DllSha256) { throw "The DLL is not the one named: $dllHash" }

$tmp = Join-Path ([IO.Path]::GetTempPath()) ('stage-suite-' + [guid]::NewGuid().ToString('N'))
$stage = Join-Path $tmp 'camera-suite'
$src = Join-Path $tmp 'source'
try {
    [void][IO.Directory]::CreateDirectory((Join-Path $stage 'source'))
    $zip = Join-Path $stage "source\ReplayEditor-$($Commit.Substring(0, 12)).zip"
    git -C $repo archive --format=zip "--output=$zip" $Commit
    if ($LASTEXITCODE) { throw 'git archive failed' }
    Expand-Archive -LiteralPath $zip -DestinationPath $src

    # A DLL made from other files than the commit's would ship without its source.
    $newer = @(git -C $repo diff --name-only $Commit -- src include third_party editor CMakeLists.txt)
    if ($LASTEXITCODE) { throw 'git diff failed' }
    if ($newer.Count) { Write-Warning "This checkout differs from $($Commit.Substring(0, 12)) in: $($newer -join ', '). The DLL must have been built from the commit." }

    $ours = Get-HeaderFingerprint ([IO.File]::ReadAllText((Join-Path $src 'include\xiaohu_mod_api_v4.h')))
    $host4 = Get-HeaderFingerprint ([IO.File]::ReadAllText($HostHeader))
    if ($ours -cne $host4) { throw "include\xiaohu_mod_api_v4.h differs from the host's in its code ($ours, host $host4): make them the same and build both again." }

    $res = Join-Path $stage 'ReplayEditor'
    [void][IO.Directory]::CreateDirectory((Join-Path $res 'licenses'))
    [IO.File]::Copy($dll, (Join-Path $stage 'ReplayEditor.dll'))
    Copy-Item -LiteralPath (Join-Path $src 'editor\lang') -Destination $res -Recurse
    foreach ($f in 'LICENSE', 'NOTICE.md', 'THIRD_PARTY_NOTICES.md') {
        Copy-Item -LiteralPath (Join-Path $src $f) -Destination $stage
        Copy-Item -LiteralPath (Join-Path $src $f) -Destination (Join-Path $res 'licenses')
    }
    foreach ($f in 'licenses\FreeCamera.md', 'third_party\imgui\LICENSE.txt') { Copy-Item -LiteralPath (Join-Path $src $f) -Destination (Join-Path $res 'licenses') }

    $version = if ((Get-Content -LiteralPath (Join-Path $src 'CMakeLists.txt') -Raw) -match 'project\(ReplayEditor VERSION ([0-9.]+)') { $Matches[1] } else { throw 'no version in CMakeLists.txt' }
    $utf8 = New-Object Text.UTF8Encoding($false)
    [IO.File]::WriteAllText((Join-Path $stage 'suite.txt'), (@(
                "version=$version"
                "commit=$Commit"
                "api=$ours"
                "dll_bytes=$((Get-Item -LiteralPath $dll).Length)"
                "dll_sha256=$($dllHash.ToLowerInvariant())"
            ) -join "`r`n") + "`r`n", $utf8)
    $readme = [IO.File]::ReadAllText((Join-Path $src 'tools\SUITE-README.md'), $utf8)
    [IO.File]::WriteAllText((Join-Path $stage 'README.md'), $readme.Replace('{version}', $version).Replace('{source}', "source\ReplayEditor-$($Commit.Substring(0, 12)).zip").Replace('{commit}', $Commit), $utf8)

    if ($ScanList) {
        $terms = @(Get-Content -LiteralPath $ScanList -Encoding UTF8 | ForEach-Object { $_.Trim() } | Where-Object { $_ })
        $latin = [Text.Encoding]::GetEncoding(28591)
        $found = @(foreach ($dir in $src, $stage) {
                foreach ($f in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
                    if ($f.FullName -eq $zip) { continue }
                    $text = $f.FullName.Substring($dir.Length + 1) + "`n" + $latin.GetString([IO.File]::ReadAllBytes($f.FullName))
                    if ($f.Extension -eq '.dll') { $text += "`n" + $text.Replace([string][char]0, '') }
                    foreach ($t in $terms) {
                        $exact = $t.StartsWith('case:')
                        $word = if ($exact) { $t.Substring(5) } else { $t }
                        if ($text.IndexOf($word, $(if ($exact) { [StringComparison]::Ordinal } else { [StringComparison]::OrdinalIgnoreCase })) -ge 0) { "$(Split-Path $dir -Leaf)\$($f.FullName.Substring($dir.Length + 1)) [$word]"; break }
                    }
                }
            })
        if ($found.Count) { throw "names that must not ship: $($found -join ', ')" }
    }
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent ([IO.Path]::GetFullPath($Destination))))
    Copy-Item -LiteralPath $stage -Destination $Destination -Recurse
    Write-Output "camera-suite $version ($($Commit.Substring(0, 12)), api $ours): $Destination"
} finally {
    Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
