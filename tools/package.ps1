<#
.SYNOPSIS
Stage a local Replay Editor release from a build with a known source commit.
.PARAMETER Commit
Full Git commit recorded by the builder. Supply the DLL hash from that same build
record. Hash verification detects substitutions, but cannot establish provenance.
.PARAMETER ScanList
UTF-8 file of forbidden strings and personal names, one literal per line.
Prefix case-sensitive literals with "case:". Keep the private list outside Git.
.PARAMETER DryRun
Allow a layout rehearsal without a build-time hash. Mark the output as a rehearsal.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._-]*[a-zA-Z0-9]$|^[a-zA-Z0-9]$')][string]$Version,
    [Parameter(Mandatory)][ValidatePattern('^[a-fA-F0-9]{40}$')][string]$Commit,
    [Parameter(Mandatory)][string]$ScanList,
    [ValidatePattern('^[a-fA-F0-9]{64}$')][string]$DllSha256,
    [ValidatePattern('^[a-fA-F0-9]{40}$')][string]$DocsCommit,
    [string]$OutputRoot = (Join-Path (Split-Path $PSScriptRoot) 'release'),
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
if (!$DryRun -and !$DllSha256) { throw 'Supply the build-time DLL SHA-256 or select -DryRun.' }
$terms = @(Get-Content -LiteralPath $ScanList -Encoding UTF8 | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if (!$terms.Count -or $terms -ccontains 'case:') { throw 'Invalid scan list.' }
$repo = Split-Path $PSScriptRoot
$name = "ReplayEditor-$Version"
if ($DryRun) { $name += '-dry-run' }
$root = [IO.Directory]::CreateDirectory($OutputRoot).FullName
$output = Join-Path $root $name
if (Test-Path -LiteralPath $output) { throw "Package exists at $output" }
$temp = [IO.Directory]::CreateDirectory((Join-Path $root ([guid]::NewGuid().ToString()))).FullName
try {
    $stage = Join-Path $temp 'package'
    $src = Join-Path $temp 'source'
    $mods = [IO.Directory]::CreateDirectory((Join-Path $stage 'mods')).FullName
    $dll = Join-Path $mods 'ReplayEditor.dll'
    Copy-Item -LiteralPath (Join-Path $BuildDir 'mods/ReplayEditor.dll') -Destination $dll
    if ($DllSha256 -and (Get-FileHash $dll).Hash -ne $DllSha256) { throw 'Build hash mismatch.' }

    $archive = Join-Path $stage "source-$Commit.zip"
    git -C $repo archive --format=zip "--output=$archive" $Commit
    if ($LASTEXITCODE) { throw 'Source archive failed.' }
    Expand-Archive -LiteralPath $archive -DestinationPath $src
    foreach ($file in 'NOTICE.md','LICENSE','THIRD_PARTY_NOTICES.md','licenses') {
        Copy-Item -LiteralPath (Join-Path $src $file) -Destination $stage -Recurse
    }
    $resources = [IO.Directory]::CreateDirectory((Join-Path $mods 'ReplayEditor')).FullName
    Copy-Item -LiteralPath (Join-Path $src 'editor/lang') -Destination $resources -Recurse
    $readme = @(
        "# Replay Editor $Version", '',
        'Close the game. Copy the contents of mods into the mods folder beside the Xiaohu executable.',
        'Enable Load mods in a host with the replay mod API. Set XIAOHU_MOD_HOST_API=1 before launching.',
        'Use in local single-player. F2 opens the editor. F4 starts or stops manual recording.',
        'Shift+F4 saves recent history. F11 toggles the live free camera. K plays or pauses in the editor.',
        'Ctrl+E requests export. Supply a compatible FFmpeg executable separately for encoding.',
        '', 'Picture playback uses the captured viewpoint. Scene replay from new angles is planned.',
        'Installed-game recording, playback and export still need end-to-end verification.',
        '', "Source revision: $Commit"
    )
    if ($DryRun) { $readme += 'Local layout rehearsal. Binary-to-source provenance is unverified.' }
    Set-Content -LiteralPath (Join-Path $stage 'README.md') -Value $readme -Encoding UTF8

    if ($DocsCommit) {
        $docsArchive = Join-Path $temp 'release-docs.zip'
        git -C $repo archive --format=zip "--output=$docsArchive" $DocsCommit -- README.md CHANGELOG.md KNOWN-LIMITS.md docs/PARITY.md
        if ($LASTEXITCODE) { throw 'Release documentation archive failed.' }
        Move-Item -LiteralPath (Join-Path $stage 'README.md') -Destination (Join-Path $stage 'INSTALL.md')
        Add-Content -LiteralPath (Join-Path $stage 'INSTALL.md') -Value "Release documentation revision: $DocsCommit" -Encoding UTF8
        Expand-Archive -LiteralPath $docsArchive -DestinationPath $stage
    }

    # Inspect expanded archive contents as well as installed files and paths.
    $findings = @()
    $latin = [Text.Encoding]::GetEncoding(28591)
    foreach ($dir in $src,$stage) {
        foreach ($file in Get-ChildItem -LiteralPath $dir -Recurse -File -Force) {
            $relative = $file.FullName.Substring($dir.Length + 1)
            $content = $relative
            if ($file.FullName -ne $archive) {
                $bytes = [IO.File]::ReadAllBytes($file.FullName)
                $content += "`n" + [Text.Encoding]::UTF8.GetString($bytes)
                if ($file.Extension -eq '.dll') {
                    $content += "`n" + $latin.GetString($bytes).Replace([string][char]0,'')
                }
            }
            foreach ($term in $terms) {
                $literal = $term
                $comparison = [StringComparison]::OrdinalIgnoreCase
                if ($term.StartsWith('case:')) {
                    $literal = $term.Substring(5)
                    $comparison = [StringComparison]::Ordinal
                }
                if ($content.IndexOf($literal,$comparison) -ge 0) {
                    $findings += "$(Split-Path $dir -Leaf)/$relative"
                    break
                }
            }
        }
    }
    if ($findings.Count) {
        Write-Warning ("Scan matches in {0} files: {1}" -f $findings.Count, ($findings -join ', '))
        if (!$DryRun) { throw 'Review scan matches before staging a release.' }
    }
    $manifest = foreach ($file in Get-ChildItem $stage -Recurse -File | Sort-Object FullName) {
        $relative = $file.FullName.Substring($stage.Length + 1).Replace('\','/')
        '{0}  {1}' -f (Get-FileHash -LiteralPath $file.FullName).Hash.ToLowerInvariant(), $relative
    }
    [IO.File]::WriteAllLines((Join-Path $stage 'SHA256SUMS'), [string[]]$manifest)
    [IO.Directory]::Move($stage, $output)
    Write-Output $output
} finally {
    if ((Split-Path $temp) -eq $root.TrimEnd('\','/') -and (Split-Path $temp -Leaf) -match '^[a-f0-9-]{36}$') {
        Remove-Item -LiteralPath $temp -Recurse -Force
    }
}
